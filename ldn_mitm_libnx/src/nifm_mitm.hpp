#pragma once

#include <switch.h>

#include "ipc_server.hpp"

namespace nifm_mitm {
    constexpr const char *ServiceName = "nifm:u";

    constexpr u32 CmdCreateGeneralServiceOld = 4;
    constexpr u32 CmdCreateGeneralService    = 5;
    constexpr u32 CmdGetCurrentIpAddress     = 12;
    constexpr u32 CmdGetCurrentIpConfigInfo  = 15;

    constexpr u32 VirtualGateway = 0x0A0D2501u;

    void SetEnabled(bool enabled);

    bool ShouldMitm(const ldn_nx::MitmClientInfo &client);

    void PatchIpAddress(u8 *data, u32 address);

    void PatchIpConfigInfo(u8 *data, u32 address, u32 netmask, u32 gateway);

    class StaticService final : public ldn_nx::ServerObject {
        public:
            Result Invoke(ldn_nx::Request &req, ldn_nx::Reply &reply) override;
            ldn_nx::ServerObject *Clone(Handle forward_handle) override;
            void OnForwarded(ldn_nx::IpcServer &server, Handle session, const ldn_nx::Request &req) override;
    };

    class GeneralService final : public ldn_nx::ServerObject {
        public:
            Result Invoke(ldn_nx::Request &req, ldn_nx::Reply &reply) override;
            ldn_nx::ServerObject *Clone(Handle forward_handle) override;
            bool IsForwardingProxy() const override { return true; }
            void OnForwarded(ldn_nx::IpcServer &server, Handle session, const ldn_nx::Request &req) override;
    };

    class Server final : public ldn_nx::IpcServer {
        protected:
            ldn_nx::ServerObject *CreateMitmObject(Handle forward_session, const ldn_nx::MitmClientInfo &client) override;
    };

}
