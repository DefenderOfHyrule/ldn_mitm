#include "nifm_mitm.hpp"

#include <atomic>
#include <cstring>
#include <new>

#include "debug.hpp"
#include "settings.hpp"

namespace nifm_mitm {
    namespace {
        std::atomic<bool> g_enabled{false};

        void StoreAddress(u8 *out, u32 address) {
            out[0] = static_cast<u8>(address >> 24);
            out[1] = static_cast<u8>(address >> 16);
            out[2] = static_cast<u8>(address >> 8);
            out[3] = static_cast<u8>(address);
        }

        bool ParseForwardedReply(u32 data_size, u32 num_objects, CmifResponse *out, u32 *out_num_objects) {
            void *base = armGetTls();
            const HipcResponse hipc = hipcParseResponse(base);
            const u8 *words_end = reinterpret_cast<const u8 *>(hipc.data_words) + static_cast<size_t>(hipc.num_data_words) * 4;
            const u8 *start = static_cast<const u8 *>(cmifGetAlignedDataStart(hipc.data_words, base));
            const u8 *needed_end = start + sizeof(CmifDomainOutHeader) + sizeof(CmifOutHeader) + data_size + num_objects * sizeof(u32);
            if (needed_end > words_end || needed_end > static_cast<const u8 *>(base) + ldn_nx::TlsMessageBufferSize) {
                return false;
            }
            if (R_FAILED(cmifParseResponse(out, base, true, data_size))) {
                return false;
            }
            if (out_num_objects != nullptr) {
                *out_num_objects = reinterpret_cast<const CmifDomainOutHeader *>(start)->num_out_objects;
            }
            return true;
        }

        void LogKeepingReply(const char *text, u32 value) {
            alignas(16) u8 saved[ldn_nx::TlsMessageBufferSize];
            std::memcpy(saved, armGetTls(), sizeof(saved));
            LogFormat("nifm: %s %u.%u.%u.%u", text, (value >> 24) & 0xFF, (value >> 16) & 0xFF, (value >> 8) & 0xFF,
                      value & 0xFF);
            std::memcpy(armGetTls(), saved, sizeof(saved));
        }

        void LogKeepingReply(const char *text) {
            alignas(16) u8 saved[ldn_nx::TlsMessageBufferSize];
            std::memcpy(saved, armGetTls(), sizeof(saved));
            LogFormat("nifm: %s", text);
            std::memcpy(armGetTls(), saved, sizeof(saved));
        }

        bool IsApplication(u64 program_id) {
            return program_id >= 0x0100000000010000ull && program_id < 0x0200000000000000ull;
        }

    }

    void SetEnabled(bool enabled) {
        g_enabled = enabled;
    }

    bool ShouldMitm(const ldn_nx::MitmClientInfo &client) {
        if (!g_enabled || !IsApplication(client.program_id)) {
            return false;
        }
        settings::Load();
        const bool yes = settings::RelayEnabled();
        LogFormat("nifm: should_mitm %llx pid %llu -> %s", static_cast<unsigned long long>(client.program_id),
                  static_cast<unsigned long long>(client.process_id), yes ? "yes" : "no");
        return yes;
    }

    void PatchIpAddress(u8 *data, u32 address) {
        StoreAddress(data, address);
    }

    void PatchIpConfigInfo(u8 *data, u32 address, u32 netmask, u32 gateway) {
        StoreAddress(data + 1, address);
        StoreAddress(data + 5, netmask);
        StoreAddress(data + 9, gateway);
    }

    Result StaticService::Invoke(ldn_nx::Request &req, ldn_nx::Reply &reply) {
        (void)req;
        (void)reply;
        return ldn_nx::ResultShouldForwardToSession;
    }

    ldn_nx::ServerObject *StaticService::Clone(Handle forward_handle) {
        (void)forward_handle;
        return new (std::nothrow) StaticService();
    }

    void StaticService::OnForwarded(ldn_nx::IpcServer &server, Handle session, const ldn_nx::Request &req) {
        if (req.cmd_id != CmdCreateGeneralServiceOld && req.cmd_id != CmdCreateGeneralService) {
            return;
        }
        if (!req.is_domain) {
            LogKeepingReply("general service created outside a domain: its address is left as is");
            return;
        }
        CmifResponse res{};
        u32 num_objects = 0;
        if (!ParseForwardedReply(0, 1, &res, &num_objects) || num_objects < 1) {
            return;
        }
        const u32 object_id = res.objects[0];
        auto *proxy = new (std::nothrow) GeneralService();
        if (proxy == nullptr) {
            return;
        }
        if (R_FAILED(server.AdoptDomainObject(session, object_id, proxy))) {
            delete proxy;
            return;
        }
        LogKeepingReply("the game's address is now", settings::VirtualIp());
    }

    Result GeneralService::Invoke(ldn_nx::Request &req, ldn_nx::Reply &reply) {
        (void)req;
        (void)reply;
        return ldn_nx::ResultShouldForwardToSession;
    }

    ldn_nx::ServerObject *GeneralService::Clone(Handle forward_handle) {
        (void)forward_handle;
        return new (std::nothrow) GeneralService();
    }

    void GeneralService::OnForwarded(ldn_nx::IpcServer &server, Handle session, const ldn_nx::Request &req) {
        (void)server;
        (void)session;
        CmifResponse res{};
        if (req.cmd_id == CmdGetCurrentIpAddress) {
            if (ParseForwardedReply(4, 0, &res, nullptr)) {
                PatchIpAddress(static_cast<u8 *>(res.data), settings::VirtualIp());
            }
        } else if (req.cmd_id == CmdGetCurrentIpConfigInfo) {
            if (ParseForwardedReply(22, 0, &res, nullptr)) {
                PatchIpConfigInfo(static_cast<u8 *>(res.data), settings::VirtualIp(), settings::VirtualNetmask,
                                  VirtualGateway);
            }
        }
    }

    ldn_nx::ServerObject *Server::CreateMitmObject(Handle forward_session, const ldn_nx::MitmClientInfo &client) {
        (void)forward_session;
        LogFormat("nifm: intercepting %llx (pid %llu)", static_cast<unsigned long long>(client.program_id),
                  static_cast<unsigned long long>(client.process_id));
        return new (std::nothrow) StaticService();
    }

}
