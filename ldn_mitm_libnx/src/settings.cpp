#include "settings.hpp"
#include "net/net_log.hpp"
#include "net/relay_client.hpp"
#include "os_compat.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sys/stat.h>

namespace settings {
    namespace {
        osc::Mutex g_mutex;
        bool       g_loaded = false;
        bool       g_enabled = false;
        char       g_server[ServerMax] = {};
        uint32_t   g_virtual_ip = 0;
        bool       g_bsd_skip_first = true;
        uint16_t   g_pmtu = relay::DefaultPmtu;
        char       g_path[256] = "sdmc:/config/ldn_mitm/relay.ini";

        uint32_t RandomVirtualIp() {
            while (true) {
                const uint32_t r = osc::Random32();
                const uint32_t c = 1 + (r & 0xFF) % 254;
                const uint32_t d = 2 + ((r >> 8) & 0xFF) % 252;
                const uint32_t ip = VirtualNetwork | (c << 8) | d;
                if (IsUsableVirtualIp(ip)) {
                    return ip;
                }
            }
        }

        bool ParseIp(const char *text, uint32_t *out) {
            unsigned a, b, c, d;
            char tail;
            if (std::sscanf(text, "%u.%u.%u.%u%c", &a, &b, &c, &d, &tail) != 4 || a > 255 || b > 255 || c > 255 || d > 255) {
                return false;
            }
            *out = (a << 24) | (b << 16) | (c << 8) | d;
            return true;
        }

        void Trim(char *s) {
            size_t n = std::strlen(s);
            while (n > 0 && (s[n - 1] == '\r' || s[n - 1] == '\n' || s[n - 1] == ' ' || s[n - 1] == '\t')) {
                s[--n] = '\0';
            }
            size_t start = 0;
            while (s[start] == ' ' || s[start] == '\t') {
                ++start;
            }
            if (start != 0) {
                std::memmove(s, s + start, n - start + 1);
            }
        }

        void MakeParentDirs(const char *path) {
            char dir[sizeof(g_path)];
            std::snprintf(dir, sizeof(dir), "%s", path);
            for (char *p = std::strchr(dir, '/'); p != nullptr; p = std::strchr(p + 1, '/')) {
                if (p == dir || p[-1] == ':') {
                    continue;
                }
                *p = '\0';
                mkdir(dir, 0777);
                *p = '/';
            }
        }

        bool SaveLocked() {
            MakeParentDirs(g_path);
            FILE *f = std::fopen(g_path, "w");
            if (f == nullptr) {
                NetLog("settings: cannot write %s", g_path);
                return false;
            }
            std::fprintf(f, "[relay]\n");
            std::fprintf(f, "enabled=%d\n", g_enabled ? 1 : 0);
            std::fprintf(f, "server=%s\n", g_server);
            std::fprintf(f, "virtual_ip=%u.%u.%u.%u\n", (g_virtual_ip >> 24) & 0xFF, (g_virtual_ip >> 16) & 0xFF,
                         (g_virtual_ip >> 8) & 0xFF, g_virtual_ip & 0xFF);
            std::fprintf(f, "bsd_skip_first_session=%d\n", g_bsd_skip_first ? 1 : 0);
            std::fprintf(f, "pmtu=%u\n", static_cast<unsigned>(g_pmtu));
            std::fclose(f);
            return true;
        }

        void LoadLocked() {
            g_enabled = false;
            g_server[0] = '\0';
            g_virtual_ip = 0;
            g_bsd_skip_first = true;
            g_pmtu = relay::DefaultPmtu;

            FILE *f = std::fopen(g_path, "r");
            if (f != nullptr) {
                char line[256];
                while (std::fgets(line, sizeof(line), f) != nullptr) {
                    Trim(line);
                    if (line[0] == '\0' || line[0] == '#' || line[0] == ';' || line[0] == '[') {
                        continue;
                    }
                    char *eq = std::strchr(line, '=');
                    if (eq == nullptr) {
                        continue;
                    }
                    *eq = '\0';
                    char *key = line;
                    char *value = eq + 1;
                    Trim(key);
                    Trim(value);
                    if (std::strcmp(key, "enabled") == 0) {
                        g_enabled = std::atoi(value) != 0;
                    } else if (std::strcmp(key, "server") == 0) {
                        char host[ServerMax];
                        uint16_t port;
                        if (value[0] == '\0' || relay::ParseServer(value, host, sizeof(host), &port)) {
                            std::snprintf(g_server, sizeof(g_server), "%s", value);
                        }
                    } else if (std::strcmp(key, "bsd_skip_first_session") == 0) {
                        g_bsd_skip_first = std::atoi(value) != 0;
                    } else if (std::strcmp(key, "pmtu") == 0) {
                        const long pmtu = std::strtol(value, nullptr, 10);
                        relay::SetPmtu(static_cast<uint16_t>(pmtu < 0 ? 0 : (pmtu > 65535 ? 65535 : pmtu)));
                        g_pmtu = relay::GetPmtu();
                    } else if (std::strcmp(key, "virtual_ip") == 0) {
                        uint32_t ip;
                        if (ParseIp(value, &ip) && IsUsableVirtualIp(ip)) {
                            g_virtual_ip = ip;
                        }
                    }
                }
                std::fclose(f);
            }

            const bool need_save = f == nullptr || g_virtual_ip == 0;
            if (g_virtual_ip == 0) {
                g_virtual_ip = RandomVirtualIp();
            }
            if (need_save) {
                SaveLocked();
            }
            g_loaded = true;
        }

        void EnsureLoadedLocked() {
            if (!g_loaded) {
                LoadLocked();
            }
        }

    }

    void Load() {
        osc::ScopedLock lock(g_mutex);
        LoadLocked();
    }

    void SetPath(const char *path) {
        osc::ScopedLock lock(g_mutex);
        std::snprintf(g_path, sizeof(g_path), "%s", path);
        g_loaded = false;
    }

    bool RelayEnabled() {
        osc::ScopedLock lock(g_mutex);
        EnsureLoadedLocked();
        return g_enabled && g_server[0] != '\0';
    }

    void SetRelayEnabled(bool enabled) {
        osc::ScopedLock lock(g_mutex);
        EnsureLoadedLocked();
        g_enabled = enabled;
        SaveLocked();
    }

    void GetServer(char *out, size_t size) {
        osc::ScopedLock lock(g_mutex);
        EnsureLoadedLocked();
        std::snprintf(out, size, "%s", g_server);
    }

    bool SetServer(const char *server) {
        char host[ServerMax];
        uint16_t port;
        if (server == nullptr || !relay::ParseServer(server, host, sizeof(host), &port)) {
            return false;
        }
        {
            osc::ScopedLock lock(g_mutex);
            EnsureLoadedLocked();
            std::snprintf(g_server, sizeof(g_server), "%s", server);
            Trim(g_server);
            relay::SetPmtu(g_pmtu);
            SaveLocked();
        }
        relay::SetServer(server);
        return true;
    }

    uint16_t Pmtu() {
        osc::ScopedLock lock(g_mutex);
        EnsureLoadedLocked();
        return g_pmtu;
    }

    bool SetPmtu(uint16_t pmtu) {
        if (pmtu != 0 && (pmtu < relay::MinPmtu || pmtu > relay::MaxPmtu)) {
            return false;
        }
        osc::ScopedLock lock(g_mutex);
        EnsureLoadedLocked();
        g_pmtu = pmtu;
        relay::SetPmtu(pmtu);
        SaveLocked();
        return true;
    }

    bool BsdSkipFirstSession() {
        osc::ScopedLock lock(g_mutex);
        EnsureLoadedLocked();
        return g_bsd_skip_first;
    }

    uint32_t VirtualIp() {
        osc::ScopedLock lock(g_mutex);
        EnsureLoadedLocked();
        return g_virtual_ip;
    }

    bool IsUsableVirtualIp(uint32_t ip) {
        if ((ip & VirtualNetmask) != VirtualNetwork) {
            return false;
        }
        const uint32_t host = ip & ~VirtualNetmask;
        const uint32_t low = ip & 0xFF;
        return host != 0 && host != (~VirtualNetmask) &&
               low != 0 && low != 255 &&
               ip != (VirtualNetwork | 0x2500) &&
               ip != (VirtualNetwork | 0x2501);
    }

    bool SetVirtualIp(uint32_t ip) {
        if (!IsUsableVirtualIp(ip)) {
            return false;
        }
        osc::ScopedLock lock(g_mutex);
        EnsureLoadedLocked();
        g_virtual_ip = ip;
        SaveLocked();
        return true;
    }

}
