#include <switch.h>

#include <cstdio>
#include <cstring>
#include <new>

extern "C" {
#include <switch/services/bsd.h>
}

#include "bsd_mitm.hpp"
#include "relay_config.hpp"
#include "debug.hpp"
#include "ipc_server.hpp"
#include "lan_discovery.hpp"
#include "ldn_services.hpp"
#include "mitm_query_service.hpp"
#include "sm_mitm.h"
#include "nifm_mitm.hpp"

namespace {
constexpr size_t PageSize = 0x1000;

constexpr size_t AlignUpPage(size_t value) {
    return (value + PageSize - 1) & ~(PageSize - 1);
}

constexpr ::SocketInitConfig LibnxSocketInitConfig = {
    /*.bsdsockets_version = 1,*/

    .tcp_tx_buf_size = 0x800,
    .tcp_rx_buf_size = 0x1000,
    .tcp_tx_buf_max_size = 0x2000,
    .tcp_rx_buf_max_size = 0x2000,

    .udp_tx_buf_size = 0x2000,
    .udp_rx_buf_size = 0x2000,

    .sb_efficiency = 4,

    .num_bsd_sessions = 3,
    .bsd_service_type = BsdServiceType_User,
};

constexpr size_t SocketTransferMemorySize() {
    const u32 tx_max = LibnxSocketInitConfig.tcp_tx_buf_max_size != 0 ? LibnxSocketInitConfig.tcp_tx_buf_max_size
                                                                     : LibnxSocketInitConfig.tcp_tx_buf_size;
    const u32 rx_max = LibnxSocketInitConfig.tcp_rx_buf_max_size != 0 ? LibnxSocketInitConfig.tcp_rx_buf_max_size
                                                                     : LibnxSocketInitConfig.tcp_rx_buf_size;
    const u32 sum = tx_max + rx_max + LibnxSocketInitConfig.udp_tx_buf_size + LibnxSocketInitConfig.udp_rx_buf_size;
    return LibnxSocketInitConfig.sb_efficiency * AlignUpPage(sum);
}

alignas(PageSize) u8 g_socket_tmem_buffer[SocketTransferMemorySize()];

constexpr ::BsdInitConfig LibnxBsdInitConfig = {
    .version             = 1,

    .tmem_buffer         = g_socket_tmem_buffer,
    .tmem_buffer_size    = sizeof(g_socket_tmem_buffer),

    .tcp_tx_buf_size     = LibnxSocketInitConfig.tcp_tx_buf_size,
    .tcp_rx_buf_size     = LibnxSocketInitConfig.tcp_rx_buf_size,
    .tcp_tx_buf_max_size = LibnxSocketInitConfig.tcp_tx_buf_max_size,
    .tcp_rx_buf_max_size = LibnxSocketInitConfig.tcp_rx_buf_max_size,

    .udp_tx_buf_size     = LibnxSocketInitConfig.udp_tx_buf_size,
    .udp_rx_buf_size     = LibnxSocketInitConfig.udp_rx_buf_size,

    .sb_efficiency       = LibnxSocketInitConfig.sb_efficiency,
};

constexpr size_t InnerHeapSize = 0x100000;
alignas(PageSize) char g_inner_heap[InnerHeapSize];

}

extern "C" {
u32 __nx_applet_type = AppletType_None;

u32 __nx_fs_num_sessions = 1;

void __libnx_initheap(void) {
    extern char *fake_heap_start;
    extern char *fake_heap_end;

    fake_heap_start = g_inner_heap;
    fake_heap_end   = g_inner_heap + sizeof(g_inner_heap);
}

void __appInit(void) {
    Result rc = smInitialize();
    if (R_FAILED(rc)) {
        diagAbortWithResult(MAKERESULT(Module_Libnx, LibnxError_InitFail_SM));
    }

    rc = setsysInitialize();
    if (R_SUCCEEDED(rc)) {
        SetSysFirmwareVersion fw;
        rc = setsysGetFirmwareVersion(&fw);
        if (R_SUCCEEDED(rc)) {
            hosversionSet(MAKEHOSVERSION(fw.major, fw.minor, fw.micro));
        }
        setsysExit();
    }

    rc = fsInitialize();
    if (R_FAILED(rc)) {
        diagAbortWithResult(MAKERESULT(Module_Libnx, LibnxError_InitFail_FS));
    }
    fsdevMountSdmc();

    rc = bsdInitialize(&LibnxBsdInitConfig, LibnxSocketInitConfig.num_bsd_sessions, LibnxSocketInitConfig.bsd_service_type);
    if (R_FAILED(rc)) {
        diagAbortWithResult(rc);
    }
    rc = socketInitialize(&LibnxSocketInitConfig);
    if (R_FAILED(rc)) {
        diagAbortWithResult(rc);
    }
}

void __appExit(void) {
    socketExit();
    bsdExit();
    fsdevUnmountAll();
    fsExit();
    smExit();
}

} // extern "C"

namespace {
constexpr const char *LogPath = "sdmc:/ldn_mitm.log";
FILE *g_log_file = nullptr;

void FileLogSink(const char *text, size_t size) {
    if (g_log_file == nullptr) {
        g_log_file = std::fopen(LogPath, "a");
        if (g_log_file == nullptr) {
            return;
        }
    }
    std::fwrite(text, 1, size, g_log_file);
    std::fflush(g_log_file);
}

void FileLogClose() {
    if (g_log_file != nullptr) {
        std::fclose(g_log_file);
        g_log_file = nullptr;
    }
}

constexpr const char *MitmServiceName = "ldn:u";

constexpr s32    ServerThreadPriority = 6 + ams::mitm::ldn::AmsUserThreadPriorityOffset;
constexpr size_t ServerStackSize      = 0x10000;
constexpr size_t QueryStackSize       = 0x8000;
alignas(PageSize) u8 g_server_stack[ServerStackSize];
alignas(PageSize) u8 g_query_stack[QueryStackSize];
Thread g_server_thread;
Thread g_query_thread;

constexpr size_t BsdAcceptStackSize = 0x4000;
alignas(PageSize) u8 g_bsd_accept_stack[BsdAcceptStackSize];
Thread g_bsd_accept_thread;

constexpr size_t NifmStackSize = 0x4000;
alignas(PageSize) u8 g_nifm_stack[NifmStackSize];
Thread g_nifm_thread;

class LdnMitmQuery final : public ldn_nx::MitmQueryService {
    public:
        bool ShouldMitm(const ldn_nx::MitmClientInfo &client) override {
            LogFormat("should_mitm pid: %llu tid: %llx",
                      static_cast<unsigned long long>(client.process_id),
                      static_cast<unsigned long long>(client.program_id));
            return true;
        }
};

class BsdMitmQuery final : public ldn_nx::MitmQueryService {
    public:
        bool ShouldMitm(const ldn_nx::MitmClientInfo &client) override {
            return bsd_mitm::ShouldMitm(client);
        }
};

class NifmMitmQuery final : public ldn_nx::MitmQueryService {
    public:
        bool ShouldMitm(const ldn_nx::MitmClientInfo &client) override {
            return nifm_mitm::ShouldMitm(client);
        }
};

ams::mitm::ldn::ILanDiscovery *CreateLanDiscovery() {
    return new (std::nothrow) ams::mitm::ldn::LANDiscovery();
}

class LdnMitmServer final : public ldn_nx::IpcServer {
    public:
        LdnMitmServer() = default;

    protected:
        ldn_nx::ServerObject *CreateMitmObject(Handle forward_session, const ldn_nx::MitmClientInfo &client) override {
            return new ams::mitm::ldn::ILdnMitMService(forward_session, CreateLanDiscovery, client.program_id);
        }
};

[[noreturn]] void Abort(Result rc) {
    diagAbortWithResult(rc);
    __builtin_unreachable();
}

}

int main(int argc, char **argv) {
    (void)argc;
    (void)argv;

    ams::log::SetSink(FileLogSink, FileLogClose);

    LogFormat("main");

    auto *server       = new LdnMitmServer();
    auto *query_server = new ldn_nx::IpcServer();
    auto *query        = new LdnMitmQuery();

    Result rc = ldn_sm_mitm_initialize();
    if (R_FAILED(rc)) {
        Abort(rc);
    }

    Handle port = 0;
    Handle query_session = 0;
    rc = ldn_sm_mitm_install(&port, &query_session, MitmServiceName);
    if (R_FAILED(rc)) {
        Abort(rc);
    }

    server->AttachPort(port, MitmServiceName);
    rc = query_server->AttachSession(query_session, query);
    if (R_FAILED(rc)) {
        Abort(rc);
    }

    LogFormat("registered");

    auto *bsd_server = new bsd_mitm::AcceptServer();
    bool bsd_installed = false;
    {
        Handle bsd_port = 0;
        Handle bsd_query = 0;
        const Result bsd_rc = ldn_sm_mitm_install(&bsd_port, &bsd_query, bsd_mitm::ServiceName);
        if (R_SUCCEEDED(bsd_rc)) {
            if (R_SUCCEEDED(query_server->AttachSession(bsd_query, new BsdMitmQuery()))) {
                bsd_server->AttachPort(bsd_port, bsd_mitm::ServiceName);
                bsd_installed = true;
            } else {
                ldn_sm_mitm_clear_future(bsd_mitm::ServiceName);
                ldn_sm_mitm_uninstall(bsd_mitm::ServiceName);
                svcCloseHandle(bsd_query);
                svcCloseHandle(bsd_port);
                LogFormat("bsd:u mitm: no query slot");
            }
        } else {
            LogFormat("bsd:u mitm not installed: %x", bsd_rc);
        }
    }

    auto *nifm_server = new nifm_mitm::Server();
    bool nifm_installed = false;
    if (bsd_installed) {
        Handle nifm_port = 0;
        Handle nifm_query = 0;
        const Result nifm_rc = ldn_sm_mitm_install(&nifm_port, &nifm_query, nifm_mitm::ServiceName);
        if (R_SUCCEEDED(nifm_rc)) {
            if (R_SUCCEEDED(query_server->AttachSession(nifm_query, new NifmMitmQuery()))) {
                nifm_server->AttachPort(nifm_port, nifm_mitm::ServiceName);
                nifm_installed = true;
            } else {
                ldn_sm_mitm_clear_future(nifm_mitm::ServiceName);
                ldn_sm_mitm_uninstall(nifm_mitm::ServiceName);
                svcCloseHandle(nifm_query);
                svcCloseHandle(nifm_port);
                LogFormat("nifm:u mitm: no query slot");
            }
        } else {
            LogFormat("nifm:u mitm not installed: %x", nifm_rc);
        }
    }

    auto run = [](void *arg) { static_cast<ldn_nx::IpcServer *>(arg)->Run(); };

    rc = threadCreate(&g_query_thread, run, query_server, g_query_stack, sizeof(g_query_stack),
                      ServerThreadPriority,  -2);
    if (R_FAILED(rc)) {
        Abort(rc);
    }
    rc = threadCreate(&g_server_thread, run, server, g_server_stack, sizeof(g_server_stack),
                      ServerThreadPriority, -2);
    if (R_FAILED(rc)) {
        Abort(rc);
    }
    ams::mitm::ldn::ILdnConfigService::SetExtraHandler(relay_config::Invoke);
    relay_config::SetBsdMitmInstalled(bsd_installed);
    if (bsd_installed) {
        ams::mitm::ldn::LANDiscovery::SetRelayGate(bsd_mitm::IsIntercepting);
    }

    if (bsd_installed) {
        rc = threadCreate(&g_bsd_accept_thread, run, bsd_server, g_bsd_accept_stack, sizeof(g_bsd_accept_stack),
                          ServerThreadPriority, -2);
        if (R_FAILED(rc)) {
            Abort(rc);
        }
    }
    if (nifm_installed) {
        rc = threadCreate(&g_nifm_thread, run, nifm_server, g_nifm_stack, sizeof(g_nifm_stack),
                          ServerThreadPriority, -2);
        if (R_FAILED(rc)) {
            Abort(rc);
        }
        nifm_mitm::SetEnabled(true);
    }

    rc = threadStart(&g_query_thread);
    if (R_FAILED(rc)) {
        Abort(rc);
    }

    rc = ldn_sm_mitm_clear_future(MitmServiceName);
    if (R_FAILED(rc)) {
        Abort(rc);
    }
    if (bsd_installed) {
        rc = threadStart(&g_bsd_accept_thread);
        if (R_FAILED(rc)) {
            Abort(rc);
        }
        rc = ldn_sm_mitm_clear_future(bsd_mitm::ServiceName);
        if (R_FAILED(rc)) {
            Abort(rc);
        }
    }
    if (nifm_installed) {
        rc = threadStart(&g_nifm_thread);
        if (R_FAILED(rc)) {
            Abort(rc);
        }
        rc = ldn_sm_mitm_clear_future(nifm_mitm::ServiceName);
        if (R_FAILED(rc)) {
            Abort(rc);
        }
    }
    LogFormat("ready");

    rc = threadStart(&g_server_thread);
    if (R_FAILED(rc)) {
        Abort(rc);
    }

    threadWaitForExit(&g_server_thread);

    Abort(MAKERESULT(Module_Libnx, LibnxError_ShouldNotHappen));
}
