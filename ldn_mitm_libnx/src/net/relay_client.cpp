#include "relay_client.hpp"
#include "net_log.hpp"
#include "os_compat.hpp"
#include "vnet.hpp"

#include <arpa/inet.h>
#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

namespace relay {
    namespace {
        constexpr uint8_t TypeKeepalive = 0x00;
        constexpr uint8_t TypeIpv4      = 0x01;
        constexpr uint8_t TypePing      = 0x02;
        constexpr uint8_t TypeIpv4Frag  = 0x03;
        constexpr uint8_t TypeInfo      = 0x10;
        constexpr uint8_t TypeMask      = 0x7F;

        constexpr uint64_t KeepaliveIntervalMs = 10'000;
        constexpr uint64_t PingIntervalMs      = 2'000;
        constexpr uint64_t AnswerTimeoutMs     = 10'000;
        constexpr uint64_t ReconnectAfterMs    = 30'000;
        constexpr uint64_t RetryDelayMs        = 5'000;
        constexpr int      PollIntervalMs      = 200;

        constexpr size_t MaxFrame = 2048;

        constexpr size_t FragSlots    = 8;
        constexpr size_t FragMaxParts = 8;
        constexpr size_t FragMaxSize  = 2048;
        constexpr uint64_t FragTimeoutMs = 2'000;

        struct FragSlot {
            bool     used = false;
            uint32_t src = 0;
            uint16_t id = 0;
            uint8_t  received = 0;
            uint8_t  total = 0;
            uint16_t length = 0;
            uint64_t started = 0;
            uint8_t  data[FragMaxSize];
        };

        uint16_t Read16(const uint8_t *p) { return static_cast<uint16_t>((p[0] << 8) | p[1]); }
        uint32_t Read32(const uint8_t *p) {
            return (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16) |
                   (static_cast<uint32_t>(p[2]) << 8) | p[3];
        }

        class Client {
            public:
                void Start(const char *server);
                void Stop();
                void SetServer(const char *server);
                Status GetStatus();

                static void Output(const uint8_t *packet, size_t length, void *context);

            private:
                static void ThreadMain(void *arg);
                void Run();
                bool Resolve(uint32_t *ip, uint16_t *port);
                bool OpenSocket(uint32_t ip, uint16_t port);
                void CloseSocket();
                void SendFrame(const uint8_t *data, size_t length);
                void SendFragments(const uint8_t *packet, size_t length, size_t pmtu);
                void SendSimple(uint8_t type);
                void SendPing(uint64_t now);
                void HandleFrame(const uint8_t *frame, size_t length, uint64_t now);
                void HandleFragment(const uint8_t *body, size_t length, uint64_t now);
                void SetState(State state);

                osc::Thread m_thread;
                osc::Mutex  m_mutex;
                osc::CondVar m_wake;
                bool        m_running = false;
                bool        m_stop = false;
                bool        m_server_changed = false;
                char        m_server[128] = {};
                Status      m_status{};

                osc::Mutex  m_send_mutex;
                int         m_fd = -1;

                uint32_t    m_ping_counter = 0;
                uint64_t    m_ping_sent_at[16] = {};

                FragSlot    m_frags[FragSlots];
        };

        std::atomic<uint16_t> g_pmtu{DefaultPmtu};
        std::atomic<uint16_t> g_frag_id{0};
        std::atomic<uint16_t> g_link_mtu{0};

        Client   g_client;
        osc::Mutex g_ref_mutex;
        int      g_refcount = 0;

        void Client::Start(const char *server) {
            osc::ScopedLock lock(m_mutex);
            if (m_running) {
                return;
            }
            std::snprintf(m_server, sizeof(m_server), "%s", server != nullptr ? server : "");
            m_stop = false;
            m_server_changed = false;
            m_status = Status{};
            m_status.state = State::Resolving;
            if (!m_thread.Start(ThreadMain, this, 0x4000, osc::PriorityNetwork)) {
                NetLog("relay: could not start thread");
                m_status.state = State::Error;
                return;
            }
            m_running = true;
        }

        void Client::Stop() {
            {
                osc::ScopedLock lock(m_mutex);
                if (!m_running) {
                    return;
                }
                m_stop = true;
                m_wake.Broadcast();
            }
            m_thread.Join();
            osc::ScopedLock lock(m_mutex);
            m_running = false;
            m_status.state = State::Stopped;
            m_status.latency_ms = -1;
        }

        void Client::SetServer(const char *server) {
            osc::ScopedLock lock(m_mutex);
            std::snprintf(m_server, sizeof(m_server), "%s", server != nullptr ? server : "");
            m_server_changed = true;
            m_wake.Broadcast();
        }

        Status Client::GetStatus() {
            osc::ScopedLock lock(m_mutex);
            return m_status;
        }

        void Client::SetState(State state) {
            osc::ScopedLock lock(m_mutex);
            if (m_status.state != state) {
                NetLog("relay: state %u -> %u", static_cast<unsigned>(m_status.state), static_cast<unsigned>(state));
            }
            m_status.state = state;
            if (state != State::Connected) {
                m_status.latency_ms = -1;
            }
        }

        bool Client::Resolve(uint32_t *ip, uint16_t *port) {
            char server[128];
            {
                osc::ScopedLock lock(m_mutex);
                std::memcpy(server, m_server, sizeof(server));
                m_server_changed = false;
            }

            char host[128];
            if (!ParseServer(server, host, sizeof(host), port)) {
                NetLog("relay: bad server setting '%s'", server);
                return false;
            }

            struct addrinfo hints;
            std::memset(&hints, 0, sizeof(hints));
            hints.ai_family   = AF_INET;
            hints.ai_socktype = SOCK_DGRAM;
            struct addrinfo *result = nullptr;
            const int rc = getaddrinfo(host, nullptr, &hints, &result);
            if (rc != 0 || result == nullptr) {
                NetLog("relay: cannot resolve '%s' (%d)", host, rc);
                return false;
            }
            const auto *addr = reinterpret_cast<const struct sockaddr_in *>(result->ai_addr);
            *ip = ntohl(addr->sin_addr.s_addr);
            freeaddrinfo(result);
            NetLog("relay: %s -> %u.%u.%u.%u:%u", host, (*ip >> 24) & 0xFF, (*ip >> 16) & 0xFF,
                   (*ip >> 8) & 0xFF, *ip & 0xFF, *port);
            return true;
        }

        bool Client::OpenSocket(uint32_t ip, uint16_t port) {
            const int fd = ::socket(AF_INET, SOCK_DGRAM, 0);
            if (fd < 0) {
                NetLog("relay: socket() failed (%d)", errno);
                return false;
            }
            struct sockaddr_in addr;
            std::memset(&addr, 0, sizeof(addr));
            addr.sin_family      = AF_INET;
            addr.sin_port        = htons(port);
            addr.sin_addr.s_addr = htonl(ip);
            if (::connect(fd, reinterpret_cast<struct sockaddr *>(&addr), sizeof(addr)) != 0) {
                NetLog("relay: connect() failed (%d)", errno);
                ::close(fd);
                return false;
            }
            {
                osc::ScopedLock lock(m_send_mutex);
                m_fd = fd;
            }
            {
                osc::ScopedLock lock(m_mutex);
                m_status.server_ip = ip;
                m_status.server_port = port;
            }
            return true;
        }

        void Client::CloseSocket() {
            osc::ScopedLock lock(m_send_mutex);
            if (m_fd >= 0) {
                ::close(m_fd);
                m_fd = -1;
            }
        }

        void Client::SendFrame(const uint8_t *data, size_t length) {
            osc::ScopedLock lock(m_send_mutex);
            if (m_fd < 0) {
                return;
            }
            if (::send(m_fd, data, length, 0) >= 0) {
                osc::ScopedLock status_lock(m_mutex);
                ++m_status.packets_sent;
            }
        }

        void Client::SendSimple(uint8_t type) {
            this->SendFrame(&type, 1);
        }

        void Client::SendPing(uint64_t now) {
            uint32_t counter;
            {
                osc::ScopedLock lock(m_mutex);
                counter = ++m_ping_counter;
                m_ping_sent_at[counter % 16] = now;
            }
            const uint8_t frame[5] = {
                TypePing,
                static_cast<uint8_t>(counter >> 24), static_cast<uint8_t>(counter >> 16),
                static_cast<uint8_t>(counter >> 8),  static_cast<uint8_t>(counter),
            };
            this->SendFrame(frame, sizeof(frame));
        }

        void Client::Output(const uint8_t *packet, size_t length, void *context) {
            auto *self = static_cast<Client *>(context);
            if (length == 0 || length + 1 > MaxFrame) {
                return;
            }
            const size_t pmtu = EffectivePmtu();
            if (pmtu != 0 && length > pmtu && length >= 20) {
                self->SendFragments(packet, length, pmtu);
                return;
            }
            uint8_t frame[MaxFrame];
            frame[0] = TypeIpv4;
            std::memcpy(frame + 1, packet, length);
            self->SendFrame(frame, length + 1);
        }

        void Client::SendFragments(const uint8_t *packet, size_t length, size_t pmtu) {
            const size_t total = (length + pmtu - 1) / pmtu;
            if (total > FragMaxParts) {
                return;
            }
            const uint16_t id = g_frag_id.fetch_add(1, std::memory_order_relaxed);
            uint8_t frame[MaxFrame];
            frame[0] = TypeIpv4Frag;
            std::memcpy(frame + 1, packet + 12, 4);
            std::memcpy(frame + 5, packet + 16, 4);
            frame[9]  = static_cast<uint8_t>(id >> 8);
            frame[10] = static_cast<uint8_t>(id);
            frame[12] = static_cast<uint8_t>(total);
            frame[15] = static_cast<uint8_t>(pmtu >> 8);
            frame[16] = static_cast<uint8_t>(pmtu);
            for (size_t part = 0, pos = 0; pos < length; ++part, pos += pmtu) {
                const size_t part_length = (length - pos < pmtu) ? length - pos : pmtu;
                frame[11] = static_cast<uint8_t>(part);
                frame[13] = static_cast<uint8_t>(part_length >> 8);
                frame[14] = static_cast<uint8_t>(part_length);
                std::memcpy(frame + 17, packet + pos, part_length);
                this->SendFrame(frame, 17 + part_length);
            }
        }

        void Client::HandleFragment(const uint8_t *body, size_t length, uint64_t now) {
            if (length < 16) {
                return;
            }
            const uint32_t src   = Read32(body + 0);
            const uint16_t id    = Read16(body + 8);
            const uint8_t  part  = body[10];
            const uint8_t  total = body[11];
            const uint16_t len   = Read16(body + 12);
            const uint16_t pmtu  = Read16(body + 14);
            const uint8_t *data  = body + 16;

            if (total == 0 || total > FragMaxParts || part >= total || len > length - 16 ||
                static_cast<size_t>(pmtu) * part + len > FragMaxSize) {
                return;
            }

            FragSlot *slot = nullptr;
            FragSlot *oldest = &m_frags[0];
            for (auto &f : m_frags) {
                if (f.used && now - f.started > FragTimeoutMs) {
                    f.used = false;
                }
                if (f.used && f.src == src && f.id == id) {
                    slot = &f;
                    break;
                }
                if (f.started < oldest->started) {
                    oldest = &f;
                }
            }
            if (slot == nullptr) {
                for (auto &f : m_frags) {
                    if (!f.used) {
                        slot = &f;
                        break;
                    }
                }
                if (slot == nullptr) {
                    slot = oldest;
                }
                slot->used = true;
                slot->src = src;
                slot->id = id;
                slot->received = 0;
                slot->total = total;
                slot->length = 0;
                slot->started = now;
            }

            std::memcpy(slot->data + static_cast<size_t>(pmtu) * part, data, len);
            slot->received |= static_cast<uint8_t>(1u << part);
            if (part == total - 1) {
                slot->length = static_cast<uint16_t>(static_cast<size_t>(pmtu) * part + len);
            }
            const uint8_t complete = static_cast<uint8_t>((1u << total) - 1u);
            if (slot->received == complete && slot->length != 0) {
                slot->used = false;
                vnet::Input(slot->data, slot->length);
            }
        }

        void Client::HandleFrame(const uint8_t *frame, size_t length, uint64_t now) {
            if (length == 0) {
                return;
            }
            const uint8_t type = frame[0] & TypeMask;
            const uint8_t *body = frame + 1;
            const size_t body_length = length - 1;

            switch (type) {
                case TypeIpv4:
                    if (body_length >= 20) {
                        vnet::Input(body, body_length);
                    }
                    break;
                case TypeIpv4Frag:
                    this->HandleFragment(body, body_length, now);
                    break;
                case TypePing:
                    if (body_length >= 4) {
                        const uint32_t counter = Read32(body);
                        osc::ScopedLock lock(m_mutex);
                        const uint64_t sent = m_ping_sent_at[counter % 16];
                        if (sent != 0 && counter + 16 > m_ping_counter && now >= sent) {
                            m_status.latency_ms = static_cast<int32_t>(now - sent);
                        }
                    }
                    break;
                case TypeInfo:
                    NetLog("relay: server says: %.*s", static_cast<int>(body_length > 200 ? 200 : body_length),
                           reinterpret_cast<const char *>(body));
                    break;
                default:
                    break;
            }
        }

        void Client::ThreadMain(void *arg) {
            static_cast<Client *>(arg)->Run();
        }

        void Client::Run() {
            NetLog("relay: started");
            vnet::SetOutput(&Client::Output, this);

            uint8_t frame[MaxFrame];
            while (true) {
                {
                    osc::ScopedLock lock(m_mutex);
                    if (m_stop) {
                        break;
                    }
                }

                this->SetState(State::Resolving);
                uint32_t ip = 0;
                uint16_t port = 0;
                if (!this->Resolve(&ip, &port) || !this->OpenSocket(ip, port)) {
                    this->SetState(State::Error);
                    const uint64_t until = osc::NowMs() + RetryDelayMs;
                    osc::ScopedLock lock(m_mutex);
                    while (!m_stop && !m_server_changed) {
                        const uint64_t now = osc::NowMs();
                        if (now >= until) {
                            break;
                        }
                        m_wake.WaitFor(m_mutex, (until - now) * 1'000'000ull);
                    }
                    continue;
                }

                this->SetState(State::Connecting);
                uint64_t now = osc::NowMs();
                uint64_t last_keepalive = now;
                uint64_t last_ping = 0;
                uint64_t last_answer = 0;
                const uint64_t opened = now;
                this->SendSimple(TypeKeepalive);

                while (true) {
                    {
                        osc::ScopedLock lock(m_mutex);
                        if (m_stop || m_server_changed) {
                            break;
                        }
                    }

                    now = osc::NowMs();
                    if (now - last_keepalive >= KeepaliveIntervalMs) {
                        this->SendSimple(TypeKeepalive);
                        last_keepalive = now;
                    }
                    if (now - last_ping >= PingIntervalMs) {
                        this->SendPing(now);
                        last_ping = now;
                    }

                    const uint64_t silent_since = last_answer != 0 ? last_answer : opened;
                    if (now - silent_since > ReconnectAfterMs) {
                        NetLog("relay: no answer for %llu ms, reconnecting",
                               static_cast<unsigned long long>(now - silent_since));
                        break;
                    }
                    if (last_answer != 0 && now - last_answer > AnswerTimeoutMs) {
                        this->SetState(State::Connecting);
                    }

                    int fd;
                    {
                        osc::ScopedLock lock(m_send_mutex);
                        fd = m_fd;
                    }
                    struct pollfd pfd = { fd, POLLIN, 0 };
                    const int ready = ::poll(&pfd, 1, PollIntervalMs);
                    if (ready <= 0 || !(pfd.revents & POLLIN)) {
                        continue;
                    }

                    while (true) {
                        const ssize_t n = ::recv(fd, frame, sizeof(frame), MSG_DONTWAIT);
                        if (n <= 0) {
                            break;
                        }
                        now = osc::NowMs();
                        last_answer = now;
                        {
                            osc::ScopedLock lock(m_mutex);
                            ++m_status.packets_received;
                        }
                        this->SetState(State::Connected);
                        this->HandleFrame(frame, static_cast<size_t>(n), now);
                    }
                }

                this->CloseSocket();
            }

            vnet::SetOutput(nullptr, nullptr);
            this->CloseSocket();
            NetLog("relay: stopped");
        }

    }

    bool ParseServer(const char *text, char *host, size_t host_size, uint16_t *port) {
        if (text == nullptr || host == nullptr || host_size == 0 || port == nullptr) {
            return false;
        }
        while (*text == ' ' || *text == '\t') {
            ++text;
        }
        const char *colon = std::strrchr(text, ':');
        size_t host_length = colon != nullptr ? static_cast<size_t>(colon - text) : std::strlen(text);
        while (host_length > 0 && (text[host_length - 1] == ' ' || text[host_length - 1] == '\t' ||
                                   text[host_length - 1] == '\r' || text[host_length - 1] == '\n')) {
            --host_length;
        }
        if (host_length == 0 || host_length >= host_size) {
            return false;
        }
        for (size_t i = 0; i < host_length; ++i) {
            const char c = text[i];
            const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                            c == '.' || c == '-' || c == '_';
            if (!ok) {
                return false;
            }
        }
        std::memcpy(host, text, host_length);
        host[host_length] = '\0';

        *port = DefaultPort;
        if (colon != nullptr) {
            char *end = nullptr;
            const unsigned long value = std::strtoul(colon + 1, &end, 10);
            while (end != nullptr && (*end == ' ' || *end == '\r' || *end == '\n' || *end == '\t')) {
                ++end;
            }
            if (end == colon + 1 || end == nullptr || *end != '\0' || value == 0 || value > 65535) {
                return false;
            }
            *port = static_cast<uint16_t>(value);
        }
        return true;
    }

    void Acquire(const char *server) {
        osc::ScopedLock lock(g_ref_mutex);
        if (g_refcount++ == 0) {
            g_client.Start(server);
        }
    }

    void Release() {
        osc::ScopedLock lock(g_ref_mutex);
        if (g_refcount > 0 && --g_refcount == 0) {
            g_client.Stop();
        }
    }

    void SetServer(const char *server) {
        g_client.SetServer(server);
    }

    void SetPmtu(uint16_t pmtu) {
        if (pmtu != 0) {
            pmtu = pmtu < MinPmtu ? MinPmtu : (pmtu > MaxPmtu ? MaxPmtu : pmtu);
        }
        g_pmtu.store(pmtu, std::memory_order_relaxed);
    }

    uint16_t GetPmtu() {
        return g_pmtu.load(std::memory_order_relaxed);
    }

    void SetLinkMtu(uint16_t mtu) {
        g_link_mtu.store(mtu, std::memory_order_relaxed);
    }

    uint16_t EffectivePmtu() {
        uint16_t pmtu = g_pmtu.load(std::memory_order_relaxed);
        const uint16_t link = g_link_mtu.load(std::memory_order_relaxed);
        constexpr uint16_t Overhead = 28 + 1 + 16;
        if (pmtu != 0 && link >= MinPmtu + Overhead && pmtu > link - Overhead) {
            pmtu = static_cast<uint16_t>(link - Overhead);
        }
        return pmtu;
    }

    Status GetStatus() {
        return g_client.GetStatus();
    }

    bool WaitConnected(int timeout_ms) {
        const uint64_t end = osc::NowMs() + static_cast<uint64_t>(timeout_ms < 0 ? 0 : timeout_ms);
        while (true) {
            const State state = GetStatus().state;
            if (state == State::Connected) {
                return true;
            }
            if (state == State::Stopped || osc::NowMs() >= end) {
                return false;
            }
            osc::SleepMs(20);
        }
    }

}
