#include "vnet.hpp"
#include "net_log.hpp"
#include "os_compat.hpp"

#include <cerrno>
#include <cstring>
#include <sys/time.h>

extern "C" {
#include "lwip/init.h"
#include "lwip/ip4_addr.h"
#include "lwip/netif.h"
#include "lwip/pbuf.h"
#include "lwip/sockets.h"
#include "lwip/tcpip.h"
}

namespace vnet {
    namespace {
        osc::Mutex g_start_mutex;
        bool       g_started = false;

        struct netif g_netif;

        uint32_t g_address = 0;
        uint32_t g_netmask = 0;

        OutputFn g_output = nullptr;
        void    *g_output_context = nullptr;

        constexpr size_t MaxPacket = 2048;

        constexpr int MaxVfd = MEMP_NUM_NETCONN + LWIP_SOCKET_OFFSET;
        osc::Mutex g_connecting_mutex;
        bool       g_connecting[MaxVfd] = {};

        void SetConnecting(int vfd, bool value) {
            if (vfd >= 0 && vfd < MaxVfd) {
                osc::ScopedLock lock(g_connecting_mutex);
                g_connecting[vfd] = value;
            }
        }

        bool TakeConnecting(int vfd) {
            if (vfd < 0 || vfd >= MaxVfd) {
                return false;
            }
            osc::ScopedLock lock(g_connecting_mutex);
            const bool was = g_connecting[vfd];
            g_connecting[vfd] = false;
            return was;
        }

        err_t RelayOutput(struct netif *, struct pbuf *p, const ip4_addr_t *) {
            if (g_output == nullptr || p->tot_len > MaxPacket) {
                return ERR_OK;
            }
            u8_t packet[MaxPacket];
            const u16_t length = pbuf_copy_partial(p, packet, p->tot_len, 0);
            g_output(packet, length, g_output_context);
            return ERR_OK;
        }

        err_t RelayNetifInit(struct netif *netif) {
            netif->name[0] = 'r';
            netif->name[1] = 'l';
            netif->output  = RelayOutput;
            netif->mtu     = 1500;
            netif->flags   = NETIF_FLAG_BROADCAST;
            return ERR_OK;
        }

        void TcpipInitDone(void *arg) {
            sys_sem_signal(static_cast<sys_sem_t *>(arg));
        }

        ip4_addr_t ToLwip(uint32_t host_ip) {
            ip4_addr_t addr;
            ip4_addr_set_u32(&addr, lwip_htonl(host_ip));
            return addr;
        }

        int TranslateErrno(int platform_errno) {
            switch (platform_errno) {
                case 0:                 return 0;
                case EINTR:             return abi::EIntr;
                case EIO:               return abi::EIo;
                case EBADF:             return abi::EBadf;
#if EWOULDBLOCK != EAGAIN
                case EWOULDBLOCK:
#endif
                case EAGAIN:            return abi::EAgain;
                case ENOMEM:            return abi::ENoMem;
                case EFAULT:            return abi::EFault;
                case EINVAL:            return abi::EInval;
                case EMFILE:            return abi::EMFile;
                case ENFILE:            return abi::EMFile;
                case EPIPE:             return abi::EPipe;
                case ENOTSOCK:          return abi::ENotSock;
                case EDESTADDRREQ:      return abi::EDestAddrReq;
                case EMSGSIZE:          return abi::EMsgSize;
                case ENOPROTOOPT:       return abi::ENoProtoOpt;
                case EPROTONOSUPPORT:   return abi::EProtoNoSupport;
                case EOPNOTSUPP:        return abi::EOpNotSupp;
                case EAFNOSUPPORT:      return abi::EAfNoSupport;
                case EADDRINUSE:        return abi::EAddrInUse;
                case EADDRNOTAVAIL:     return abi::EAddrNotAvail;
                case ENETUNREACH:       return abi::ENetUnreach;
                case ECONNABORTED:      return abi::EConnAborted;
                case ECONNRESET:        return abi::EConnReset;
                case ENOBUFS:           return abi::ENoBufs;
                case EISCONN:           return abi::EIsConn;
                case ENOTCONN:          return abi::ENotConn;
                case ETIMEDOUT:         return abi::ETimedOut;
                case ECONNREFUSED:      return abi::EConnRefused;
                case EHOSTUNREACH:      return abi::EHostUnreach;
                case EALREADY:          return abi::EAlready;
                case EINPROGRESS:       return abi::EInProgress;
                default:                return abi::EIo;
            }
        }

        int Fail() {
            return -TranslateErrno(errno);
        }

        int Check(int rc) {
            return rc < 0 ? Fail() : rc;
        }

        void ToSockaddr(const Endpoint &endpoint, struct sockaddr_in *out) {
            std::memset(out, 0, sizeof(*out));
            out->sin_len         = sizeof(*out);
            out->sin_family      = AF_INET;
            out->sin_port        = lwip_htons(endpoint.port);
            out->sin_addr.s_addr = lwip_htonl(endpoint.ip);
        }

        void FromSockaddr(const struct sockaddr_in &in, Endpoint *out) {
            if (out != nullptr) {
                out->ip   = lwip_ntohl(in.sin_addr.s_addr);
                out->port = lwip_ntohs(in.sin_port);
            }
        }

        int TranslateMsgFlags(int flags) {
            int out = 0;
            if (flags & abi::MsgPeek)     { out |= MSG_PEEK; }
            if (flags & abi::MsgDontWait) { out |= MSG_DONTWAIT; }
            if (flags & abi::MsgWaitAll)  { out |= MSG_WAITALL; }
            return out;
        }

        short PollToLwip(int16_t events) {
            short out = 0;
            if (events & (abi::PollIn | abi::PollRdNorm)) { out |= POLLIN; }
            if (events & abi::PollPri)                    { out |= POLLPRI; }
            if (events & abi::PollOut)                    { out |= POLLOUT; }
            return out;
        }

        int16_t PollFromLwip(short events) {
            int16_t out = 0;
            if (events & (POLLIN | POLLRDNORM)) { out |= abi::PollIn | abi::PollRdNorm; }
            if (events & POLLPRI)               { out |= abi::PollPri; }
            if (events & (POLLOUT | POLLWRNORM)){ out |= abi::PollOut; }
            if (events & POLLERR)               { out |= abi::PollErr; }
            if (events & POLLHUP)               { out |= abi::PollHup; }
            if (events & POLLNVAL)              { out |= abi::PollNval; }
            return out;
        }

        bool ReadAbiTimeval(const void *value, size_t length, struct timeval *out) {
            int64_t parts[2];
            if (length < sizeof(parts)) {
                return false;
            }
            std::memcpy(parts, value, sizeof(parts));
            out->tv_sec  = static_cast<decltype(out->tv_sec)>(parts[0]);
            out->tv_usec = static_cast<decltype(out->tv_usec)>(parts[1]);
            return true;
        }

        size_t WriteAbiTimeval(const struct timeval &tv, void *value, size_t length) {
            const int64_t parts[2] = { static_cast<int64_t>(tv.tv_sec), static_cast<int64_t>(tv.tv_usec) };
            const size_t n = length < sizeof(parts) ? length : sizeof(parts);
            std::memcpy(value, parts, n);
            return n;
        }

    }

    void ThreadExit() {
        sys_arch_netconn_sem_free();
    }

    bool Start() {
        osc::ScopedLock lock(g_start_mutex);
        if (g_started) {
            return true;
        }
        osc::SetThreadExitHook(sys_arch_netconn_sem_free);

        sys_sem_t done;
        if (sys_sem_new(&done, 0) != ERR_OK) {
            return false;
        }
        tcpip_init(TcpipInitDone, &done);
        sys_arch_sem_wait(&done, 0);
        sys_sem_free(&done);

        const ip4_addr_t ip   = ToLwip(g_address);
        const ip4_addr_t mask = ToLwip(g_netmask);
        const ip4_addr_t gw   = ToLwip(0);

        LOCK_TCPIP_CORE();
        struct netif *added = netif_add(&g_netif, &ip, &mask, &gw, nullptr, RelayNetifInit, tcpip_input);
        if (added != nullptr) {
            netif_set_default(&g_netif);
            netif_set_up(&g_netif);
            netif_set_link_up(&g_netif);
        }
        UNLOCK_TCPIP_CORE();

        if (added == nullptr) {
            NetLog("vnet: netif_add failed");
            return false;
        }

        g_started = true;
        NetLog("vnet: lwIP %s started", LWIP_VERSION_STRING);
        return true;
    }

    bool Started() {
        osc::ScopedLock lock(g_start_mutex);
        return g_started;
    }

    void SetAddress(uint32_t ip, uint32_t netmask) {
        osc::ScopedLock lock(g_start_mutex);
        g_address = ip;
        g_netmask = netmask;
        if (g_started) {
            const ip4_addr_t lip   = ToLwip(ip);
            const ip4_addr_t lmask = ToLwip(netmask);
            const ip4_addr_t lgw   = ToLwip(0);
            LOCK_TCPIP_CORE();
            netif_set_addr(&g_netif, &lip, &lmask, &lgw);
            UNLOCK_TCPIP_CORE();
        }
    }

    uint32_t Address() {
        osc::ScopedLock lock(g_start_mutex);
        return g_address;
    }

    uint32_t Netmask() {
        osc::ScopedLock lock(g_start_mutex);
        return g_netmask;
    }

    bool IsVirtualDestination(uint32_t ip) {
        if (ip == 0xFFFFFFFFu) {
            return true;
        }
        osc::ScopedLock lock(g_start_mutex);
        return g_netmask != 0 && (ip & g_netmask) == (g_address & g_netmask);
    }

    void SetOutput(OutputFn output, void *context) {
        if (Started()) {
            LOCK_TCPIP_CORE();
            g_output = output;
            g_output_context = context;
            UNLOCK_TCPIP_CORE();
        } else {
            g_output = output;
            g_output_context = context;
        }
    }

    bool Input(const uint8_t *packet, size_t length) {
        if (!Started() || length < 20 || length > 0xFFFF) {
            return false;
        }
        struct pbuf *p = pbuf_alloc(PBUF_RAW, static_cast<u16_t>(length), PBUF_RAM);
        if (p == nullptr) {
            return false;
        }
        pbuf_take(p, packet, static_cast<u16_t>(length));
        if (g_netif.input(p, &g_netif) != ERR_OK) {
            pbuf_free(p);
            return false;
        }
        return true;
    }

    int Socket(int type, int protocol) {
        if (!Start()) {
            return -abi::ENoMem;
        }
        const int base = type & abi::SockTypeMask;
        int lwip_type;
        if (base == abi::SockStream) {
            lwip_type = SOCK_STREAM;
        } else if (base == abi::SockDgram) {
            lwip_type = SOCK_DGRAM;
        } else {
            return -abi::EProtoNoSupport;
        }
        int lwip_protocol = 0;
        if (protocol == abi::IpProtoTcp) {
            lwip_protocol = IPPROTO_TCP;
        } else if (protocol == abi::IpProtoUdp) {
            lwip_protocol = IPPROTO_UDP;
        }
        const int vfd = lwip_socket(AF_INET, lwip_type, lwip_protocol);
        if (vfd < 0) {
            return Fail();
        }
        if (type & abi::SockNonBlock) {
            SetNonBlocking(vfd, true);
        }
        return vfd;
    }

    int Close(int vfd) {
        SetConnecting(vfd, false);
        return Check(lwip_close(vfd));
    }

    int Bind(int vfd, const Endpoint &local) {
        struct sockaddr_in addr;
        ToSockaddr(local, &addr);
        return Check(lwip_bind(vfd, reinterpret_cast<struct sockaddr *>(&addr), sizeof(addr)));
    }

    int Connect(int vfd, const Endpoint &remote) {
        struct sockaddr_in addr;
        ToSockaddr(remote, &addr);
        const int rc = Check(lwip_connect(vfd, reinterpret_cast<struct sockaddr *>(&addr), sizeof(addr)));
        if (rc == -abi::EInProgress) {
            SetConnecting(vfd, true);
        } else if (rc == -abi::EConnReset) {
            return -abi::EConnRefused;
        }
        return rc;
    }

    int Listen(int vfd, int backlog) {
        return Check(lwip_listen(vfd, backlog));
    }

    int Accept(int vfd, Endpoint *peer) {
        struct sockaddr_in addr;
        socklen_t length = sizeof(addr);
        std::memset(&addr, 0, sizeof(addr));
        const int rc = lwip_accept(vfd, reinterpret_cast<struct sockaddr *>(&addr), &length);
        if (rc < 0) {
            return Fail();
        }
        FromSockaddr(addr, peer);
        return rc;
    }

    long SendTo(int vfd, const void *data, size_t length, int flags, const Endpoint *to) {
        ssize_t rc;
        if (to != nullptr) {
            struct sockaddr_in addr;
            ToSockaddr(*to, &addr);
            rc = lwip_sendto(vfd, data, length, TranslateMsgFlags(flags),
                             reinterpret_cast<struct sockaddr *>(&addr), sizeof(addr));
        } else {
            rc = lwip_send(vfd, data, length, TranslateMsgFlags(flags));
        }
        return rc < 0 ? Fail() : static_cast<long>(rc);
    }

    long RecvFrom(int vfd, void *data, size_t length, int flags, Endpoint *from) {
        struct sockaddr_in addr;
        socklen_t addr_length = sizeof(addr);
        std::memset(&addr, 0, sizeof(addr));
        const ssize_t rc = lwip_recvfrom(vfd, data, length, TranslateMsgFlags(flags),
                                         reinterpret_cast<struct sockaddr *>(&addr), &addr_length);
        if (rc < 0) {
            return Fail();
        }
        FromSockaddr(addr, from);
        return static_cast<long>(rc);
    }

    int Shutdown(int vfd, int how) {
        return Check(lwip_shutdown(vfd, how));
    }

    int SetNonBlocking(int vfd, bool enable) {
        const int flags = lwip_fcntl(vfd, F_GETFL, 0);
        if (flags < 0) {
            return Fail();
        }
        LOCK_TCPIP_CORE();
        const int rc = lwip_fcntl(vfd, F_SETFL, enable ? (flags | O_NONBLOCK) : (flags & ~O_NONBLOCK));
        const int saved_errno = errno;
        UNLOCK_TCPIP_CORE();
        errno = saved_errno;
        return rc < 0 ? Fail() : 0;
    }

    int SetSockOpt(int vfd, int level, int name, const void *value, size_t length) {
        int ivalue = 0;
        if (value != nullptr && length >= sizeof(int)) {
            std::memcpy(&ivalue, value, sizeof(int));
        }

        if (level == abi::SolSocket) {
            switch (name) {
                case abi::SoReuseAddr:
                case abi::SoReusePort:
                    return Check(lwip_setsockopt(vfd, SOL_SOCKET, SO_REUSEADDR, &ivalue, sizeof(ivalue)));
                case abi::SoBroadcast: {
                    const int rc = Check(lwip_setsockopt(vfd, SOL_SOCKET, SO_BROADCAST, &ivalue, sizeof(ivalue)));
                    return rc == -abi::ENoProtoOpt ? 0 : rc;
                }
                case abi::SoKeepAlive: {
                    const int rc = Check(lwip_setsockopt(vfd, SOL_SOCKET, SO_KEEPALIVE, &ivalue, sizeof(ivalue)));
                    return rc == -abi::ENoProtoOpt ? 0 : rc;
                }
                case abi::SoRcvBuf:
                    return Check(lwip_setsockopt(vfd, SOL_SOCKET, SO_RCVBUF, &ivalue, sizeof(ivalue)));
                case abi::SoRcvTimeo:
                case abi::SoSndTimeo: {
                    struct timeval tv;
                    if (!ReadAbiTimeval(value, length, &tv)) {
                        return -abi::EInval;
                    }
                    return Check(lwip_setsockopt(vfd, SOL_SOCKET, name == abi::SoRcvTimeo ? SO_RCVTIMEO : SO_SNDTIMEO,
                                                 &tv, sizeof(tv)));
                }
                default:
                    return 0;
            }
        }
        if (level == abi::IpProtoTcp) {
            switch (name) {
                case abi::TcpNoDelay:
                    return Check(lwip_setsockopt(vfd, IPPROTO_TCP, TCP_NODELAY, &ivalue, sizeof(ivalue)));
                case abi::TcpKeepIdle:
                    return Check(lwip_setsockopt(vfd, IPPROTO_TCP, TCP_KEEPIDLE, &ivalue, sizeof(ivalue)));
                case abi::TcpKeepIntvl:
                    return Check(lwip_setsockopt(vfd, IPPROTO_TCP, TCP_KEEPINTVL, &ivalue, sizeof(ivalue)));
                case abi::TcpKeepCnt:
                    return Check(lwip_setsockopt(vfd, IPPROTO_TCP, TCP_KEEPCNT, &ivalue, sizeof(ivalue)));
                default:
                    return 0;
            }
        }
        if (level == abi::IpProtoIp) {
            switch (name) {
                case abi::IpTos:
                    return Check(lwip_setsockopt(vfd, IPPROTO_IP, IP_TOS, &ivalue, sizeof(ivalue)));
                case abi::IpTtl:
                    return Check(lwip_setsockopt(vfd, IPPROTO_IP, IP_TTL, &ivalue, sizeof(ivalue)));
                default:
                    return 0;
            }
        }
        return 0;
    }

    int GetSockOpt(int vfd, int level, int name, void *value, size_t *length) {
        if (value == nullptr || length == nullptr) {
            return -abi::EFault;
        }
        auto put_int = [&](int v) {
            const size_t n = *length < sizeof(int) ? *length : sizeof(int);
            std::memcpy(value, &v, n);
            *length = n;
            return 0;
        };
        auto get_int = [&](int lwip_level, int lwip_name) {
            int v = 0;
            socklen_t l = sizeof(v);
            if (lwip_getsockopt(vfd, lwip_level, lwip_name, &v, &l) < 0) {
                return Fail();
            }
            return put_int(v);
        };

        if (level == abi::SolSocket) {
            switch (name) {
                case abi::SoError: {
                    int v = 0;
                    socklen_t l = sizeof(v);
                    if (lwip_getsockopt(vfd, SOL_SOCKET, SO_ERROR, &v, &l) < 0) {
                        return Fail();
                    }
                    int translated = TranslateErrno(v);
                    if (translated == abi::EConnReset && TakeConnecting(vfd)) {
                        translated = abi::EConnRefused;
                    } else if (translated == 0) {
                        Endpoint peer;
                        if (GetPeerName(vfd, &peer) == 0) {
                            SetConnecting(vfd, false);
                        }
                    }
                    return put_int(translated);
                }
                case abi::SoType: {
                    int v = 0;
                    socklen_t l = sizeof(v);
                    if (lwip_getsockopt(vfd, SOL_SOCKET, SO_TYPE, &v, &l) < 0) {
                        return Fail();
                    }
                    return put_int(v == SOCK_STREAM ? abi::SockStream : abi::SockDgram);
                }
                case abi::SoReuseAddr:
                case abi::SoReusePort: return get_int(SOL_SOCKET, SO_REUSEADDR);
                case abi::SoBroadcast: return get_int(SOL_SOCKET, SO_BROADCAST);
                case abi::SoKeepAlive: return get_int(SOL_SOCKET, SO_KEEPALIVE);
                case abi::SoRcvBuf:    return get_int(SOL_SOCKET, SO_RCVBUF);
                case abi::SoSndBuf:    return put_int(0x8000);
                case abi::SoRcvTimeo:
                case abi::SoSndTimeo: {
                    struct timeval tv;
                    socklen_t l = sizeof(tv);
                    if (lwip_getsockopt(vfd, SOL_SOCKET, name == abi::SoRcvTimeo ? SO_RCVTIMEO : SO_SNDTIMEO, &tv, &l) < 0) {
                        return Fail();
                    }
                    *length = WriteAbiTimeval(tv, value, *length);
                    return 0;
                }
                default:
                    return -abi::ENoProtoOpt;
            }
        }
        if (level == abi::IpProtoTcp && name == abi::TcpNoDelay) {
            return get_int(IPPROTO_TCP, TCP_NODELAY);
        }
        return -abi::ENoProtoOpt;
    }

    int GetSockName(int vfd, Endpoint *local) {
        struct sockaddr_in addr;
        socklen_t length = sizeof(addr);
        std::memset(&addr, 0, sizeof(addr));
        if (lwip_getsockname(vfd, reinterpret_cast<struct sockaddr *>(&addr), &length) < 0) {
            return Fail();
        }
        FromSockaddr(addr, local);
        return 0;
    }

    int GetPeerName(int vfd, Endpoint *remote) {
        struct sockaddr_in addr;
        socklen_t length = sizeof(addr);
        std::memset(&addr, 0, sizeof(addr));
        if (lwip_getpeername(vfd, reinterpret_cast<struct sockaddr *>(&addr), &length) < 0) {
            return Fail();
        }
        FromSockaddr(addr, remote);
        return 0;
    }

    int BytesAvailable(int vfd) {
        int available = 0;
        if (lwip_ioctl(vfd, FIONREAD, &available) < 0) {
            return Fail();
        }
        return available;
    }

    int Poll(PollFd *fds, size_t count, int timeout_ms) {
        constexpr size_t MaxPoll = 64;
        if (count > MaxPoll) {
            return -abi::EInval;
        }
        if (count == 0) {
            if (timeout_ms > 0) {
                osc::SleepMs(timeout_ms);
            }
            return 0;
        }
        struct pollfd pfds[MaxPoll];
        for (size_t i = 0; i < count; ++i) {
            pfds[i].fd      = fds[i].vfd;
            pfds[i].events  = PollToLwip(fds[i].events);
            pfds[i].revents = 0;
        }
        const int rc = lwip_poll(pfds, static_cast<nfds_t>(count), timeout_ms);
        if (rc < 0) {
            return Fail();
        }
        for (size_t i = 0; i < count; ++i) {
            fds[i].revents = PollFromLwip(pfds[i].revents);
        }
        return rc;
    }

}
