#include "relay_config.hpp"

#include "debug.hpp"
#include "net/relay_client.hpp"
#include "settings.hpp"

#include <cstring>

namespace relay_config {
    namespace {
        constexpr u32 Cmd_GetRelayEnabled = 65010;
        constexpr u32 Cmd_SetRelayEnabled = 65011;
        constexpr u32 Cmd_GetRelayServer  = 65012;
        constexpr u32 Cmd_SetRelayServer  = 65013;
        constexpr u32 Cmd_GetRelayStatus  = 65014;
        constexpr u32 Cmd_GetVirtualIp    = 65015;
        constexpr u32 Cmd_SetVirtualIp    = 65016;
        constexpr u32 Cmd_GetPmtu         = 65017;
        constexpr u32 Cmd_SetPmtu         = 65018;

        constexpr Result ResultInvalidArgument = MAKERESULT(0xFD, 50);

        bool g_bsd_mitm = false;

    }

    void SetBsdMitmInstalled(bool installed) {
        g_bsd_mitm = installed;
    }

    Result Invoke(ldn_nx::Request &req, ldn_nx::Reply &reply) {
        switch (req.cmd_id) {
            case Cmd_GetRelayEnabled: {
                auto *out = reply.Out<u32>();
                if (out == nullptr) {
                    return 1;
                }
                *out = settings::RelayEnabled() ? 1 : 0;
                return 0;
            }
            case Cmd_SetRelayEnabled: {
                if (!req.InSizeOk(sizeof(u32))) {
                    return ResultInvalidArgument;
                }
                settings::SetRelayEnabled(*req.In<u32>() != 0);
                LogFormat("relay mode %s", *req.In<u32>() != 0 ? "on" : "off");
                return 0;
            }
            case Cmd_GetRelayServer: {
                size_t capacity = 0;
                u8 *out = req.OutBuffer(0, &capacity);
                if (out == nullptr || capacity == 0) {
                    return ResultInvalidArgument;
                }
                char server[settings::ServerMax];
                settings::GetServer(server, sizeof(server));
                const size_t n = std::strlen(server) + 1;
                std::memcpy(out, server, n <= capacity ? n : capacity);
                out[capacity - 1] = '\0';
                return 0;
            }
            case Cmd_SetRelayServer: {
                size_t size = 0;
                const u8 *in = req.InBuffer(0, &size);
                if (in == nullptr || size == 0) {
                    return ResultInvalidArgument;
                }
                char server[settings::ServerMax];
                const size_t n = size < sizeof(server) - 1 ? size : sizeof(server) - 1;
                std::memcpy(server, in, n);
                server[n] = '\0';
                if (!settings::SetServer(server)) {
                    return ResultInvalidArgument;
                }
                LogFormat("relay server %s", server);
                return 0;
            }
            case Cmd_GetRelayStatus: {
                auto *out = reply.Out<RelayStatus>();
                if (out == nullptr) {
                    return 1;
                }
                const relay::Status st = relay::GetStatus();
                std::memset(out, 0, sizeof(*out));
                out->state = static_cast<u32>(st.state);
                out->server_ip = st.server_ip;
                out->server_port = st.server_port;
                out->bsd_mitm = g_bsd_mitm ? 1 : 0;
                out->latency_ms = st.latency_ms;
                out->virtual_ip = settings::VirtualIp();
                out->packets_sent = st.packets_sent;
                out->packets_received = st.packets_received;
                return 0;
            }
            case Cmd_GetVirtualIp: {
                auto *out = reply.Out<u32>();
                if (out == nullptr) {
                    return 1;
                }
                *out = settings::VirtualIp();
                return 0;
            }
            case Cmd_SetVirtualIp: {
                if (!req.InSizeOk(sizeof(u32))) {
                    return ResultInvalidArgument;
                }
                return settings::SetVirtualIp(*req.In<u32>()) ? 0 : ResultInvalidArgument;
            }
            case Cmd_GetPmtu: {
                auto *out = reply.Out<u32>();
                if (out == nullptr) {
                    return 1;
                }
                *out = settings::Pmtu();
                return 0;
            }
            case Cmd_SetPmtu: {
                if (!req.InSizeOk(sizeof(u32))) {
                    return ResultInvalidArgument;
                }
                const u32 pmtu = *req.In<u32>();
                if (pmtu > 0xFFFF || !settings::SetPmtu(static_cast<uint16_t>(pmtu))) {
                    return ResultInvalidArgument;
                }
                LogFormat("relay pmtu %u", static_cast<unsigned>(pmtu));
                return 0;
            }
            default:
                return ldn_nx::ResultUnknownCommandId;
        }
    }

}
