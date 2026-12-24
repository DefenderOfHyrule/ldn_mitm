#pragma once

#include <switch.h>

#include "ipc_server.hpp"

namespace bsd_mitm {
    constexpr const char *ServiceName = "bsd:u";

    bool ShouldMitm(const ldn_nx::MitmClientInfo &client);

    ldn_nx::ServerObject *CreateService(Handle forward_session, const ldn_nx::MitmClientInfo &client);

    class AcceptServer final : public ldn_nx::IpcServer {
        public:
            Result AdoptSession(Handle server_handle, ldn_nx::ServerObject *object, bool is_mitm, Handle forward_handle,
                                u64 client_pid, u16 pointer_buffer_size, u32 domain_root_id = 0) override;
        protected:
            ldn_nx::ServerObject *CreateMitmObject(Handle forward_session, const ldn_nx::MitmClientInfo &client) override;
    };

    Result SpawnSessionThread(Handle server_handle, ldn_nx::ServerObject *object, bool is_mitm, Handle forward_handle,
                              u64 client_pid, u16 pointer_buffer_size, u32 domain_root_id = 0);

    bool IsIntercepting(u64 pid);

    size_t LiveSessionThreads();
    size_t LiveProcesses();
    void ReapSessionThreads();

    void ResetShouldMitmState();

}
