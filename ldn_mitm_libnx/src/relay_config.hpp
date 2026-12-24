#pragma once

#include <switch.h>

#include "ipc_server.hpp"

namespace relay_config {
    struct RelayStatus {
        u32 state;
        u32 server_ip;
        u16 server_port;
        u8  bsd_mitm;
        u8  reserved;
        s32 latency_ms;
        u32 virtual_ip;
        u32 reserved2;
        u64 packets_sent;
        u64 packets_received;
    };
    static_assert(sizeof(RelayStatus) == 40);

    Result Invoke(ldn_nx::Request &req, ldn_nx::Reply &reply);

    void SetBsdMitmInstalled(bool installed);

}
