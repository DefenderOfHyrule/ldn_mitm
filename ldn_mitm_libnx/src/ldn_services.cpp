#include "ldn_services.hpp"

#include <cstring>
#include <new>

#include "debug.hpp"
#include "nifm_manager.hpp"

#ifndef GITDESCVER
#define GITDESCVER "unknown"
#endif

namespace ams::mitm::ldn {
namespace {
constexpr u32 Cmd_Communication_GetState                   = 0;
constexpr u32 Cmd_Communication_GetNetworkInfo             = 1;
constexpr u32 Cmd_Communication_GetIpv4Address             = 2;
constexpr u32 Cmd_Communication_GetDisconnectReason        = 3;
constexpr u32 Cmd_Communication_GetSecurityParameter       = 4;
constexpr u32 Cmd_Communication_GetNetworkConfig           = 5;
constexpr u32 Cmd_Communication_AttachStateChangeEvent     = 100;
constexpr u32 Cmd_Communication_GetNetworkInfoLatestUpdate = 101;
constexpr u32 Cmd_Communication_Scan                       = 102;
constexpr u32 Cmd_Communication_ScanPrivate                = 103;
constexpr u32 Cmd_Communication_SetWirelessRestriction     = 104;
constexpr u32 Cmd_Communication_SetProtocol                = 106;
constexpr u32 Cmd_Communication_OpenAccessPoint            = 200;
constexpr u32 Cmd_Communication_CloseAccessPoint           = 201;
constexpr u32 Cmd_Communication_CreateNetwork              = 202;
constexpr u32 Cmd_Communication_CreateNetworkPrivate       = 203;
constexpr u32 Cmd_Communication_DestroyNetwork             = 204;
constexpr u32 Cmd_Communication_Reject                     = 205;
constexpr u32 Cmd_Communication_SetAdvertiseData           = 206;
constexpr u32 Cmd_Communication_SetStationAcceptPolicy     = 207;
constexpr u32 Cmd_Communication_AddAcceptFilterEntry       = 208;
constexpr u32 Cmd_Communication_ClearAcceptFilter          = 209;
constexpr u32 Cmd_Communication_OpenStation                = 300;
constexpr u32 Cmd_Communication_CloseStation               = 301;
constexpr u32 Cmd_Communication_Connect                    = 302;
constexpr u32 Cmd_Communication_ConnectPrivate             = 303;
constexpr u32 Cmd_Communication_Disconnect                 = 304;
constexpr u32 Cmd_Communication_Initialize                 = 400;
constexpr u32 Cmd_Communication_Finalize                   = 401;
constexpr u32 Cmd_Communication_InitializeSystem2          = 402;

constexpr u32 Cmd_Mitm_CreateUserLocalCommunicationService = 0;
constexpr u32 Cmd_Mitm_CreateClientProcessMonitor          = 1;
constexpr u32 Cmd_Mitm_CreateLdnMitmConfigService          = 65000;

constexpr u32 Cmd_Config_GetVersion                        = 65001;
constexpr u32 Cmd_Config_GetLogging                        = 65002;
constexpr u32 Cmd_Config_SetLogging                        = 65003;
constexpr u32 Cmd_Config_GetEnabled                        = 65004;
constexpr u32 Cmd_Config_SetEnabled                        = 65005;

constexpr u32 Cmd_ClientProcessMonitor_RegisterClient      = 0;

constexpr u32 ByteSwap32(u32 value) {
    return ((value & 0x000000FFu) << 24) |
           ((value & 0x0000FF00u) << 8)  |
           ((value & 0x00FF0000u) >> 8)  |
           ((value & 0xFF000000u) >> 24);
}

u64 ReadClientProcessId(const ldn_nx::Request &req) {
    if (!req.InSizeOk(sizeof(u64))) {
        return 0;
    }
    return *req.In<u64>();
}

}

ICommunicationService::ICommunicationService(ILanDiscovery *lan) : m_lanOwner(lan), m_lan(*lan) {
    std::memset(&this->stateEvent, 0, sizeof(this->stateEvent));
    LogFormat("ICommunicationService");
}

ICommunicationService::~ICommunicationService() {
    LogFormat("~ICommunicationService");
    if (this->stateEventCreated) {
        eventClose(&this->stateEvent);
        this->stateEventCreated = false;
    }
    (void)this->m_lan.finalize();
}

Result ICommunicationService::InitializeService() {
    if (!this->stateEventCreated) {
        if (R_FAILED(eventCreate(&this->stateEvent, true))) {
            return 1;
        }
        this->stateEventCreated = true;
    }

    return this->m_lan.initialize([this]() { this->OnEventFired(); });
}

Result ICommunicationService::FinalizeService() {
    Result rc = this->m_lan.finalize();
    if (this->stateEventCreated) {
        eventClose(&this->stateEvent);
        this->stateEventCreated = false;
    }
    return rc;
}

Result ICommunicationService::SetProtocol(u32 protocol) {
    LogFormat("SetProtocol called, protocol=%u", protocol);

    // Normalize protocol according to Nintendo documentation
    // SDK passes 1 when input protocol is 0 or 1
    // Value 3 is passed directly if specified
    if (protocol == 0 || protocol == 1) {
        this->m_protocol = 1;  // NX protocol
    } else if (protocol == 3) {
        this->m_protocol = 3;  // S2 protocol (Switch 2)
    } else {
        LogFormat("SetProtocol: Invalid protocol %u, defaulting to 1", protocol);
        this->m_protocol = 1;
    }

    LogFormat("SetProtocol: Protocol set to %u", this->m_protocol);
    return 0;
}

void ICommunicationService::OnEventFired() {
    if (this->stateEventCreated) {
        LogFormat("onEventFired signal_event");
        eventFire(&this->stateEvent);
    }
}

Result ICommunicationService::Invoke(ldn_nx::Request &req, ldn_nx::Reply &reply) {
    switch (req.cmd_id) {
        case Cmd_Communication_Initialize: {
            LogFormat("ICommunicationService::Initialize pid: %llu", static_cast<unsigned long long>(ReadClientProcessId(req)));
            this->m_lan.setClientProcessId(ReadClientProcessId(req));
            return this->InitializeService();
        }
        case Cmd_Communication_InitializeSystem2: {
            if (!req.InSizeOk(sizeof(u64) * 2)) {
                return 1;
            }
            const u64 unk = req.In<u64>()[0];
            LogFormat("ICommunicationService::InitializeSystem2 unk: %llu", static_cast<unsigned long long>(unk));
            this->errorState = unk;
            return this->InitializeService();
        }
        case Cmd_Communication_Finalize:
            return this->FinalizeService();

        case Cmd_Communication_OpenAccessPoint:
            return this->m_lan.openAccessPoint();
        case Cmd_Communication_CloseAccessPoint:
            return this->m_lan.closeAccessPoint();
        case Cmd_Communication_DestroyNetwork:
            return this->m_lan.destroyNetwork();
        case Cmd_Communication_OpenStation:
            return this->m_lan.openStation();
        case Cmd_Communication_CloseStation:
            return this->m_lan.closeStation();
        case Cmd_Communication_Disconnect:
            return this->m_lan.disconnect();

        case Cmd_Communication_CreateNetwork: {
            if (!req.InSizeOk(sizeof(CreateNetworkConfig))) {
                return 1;
            }
            const auto *config = req.In<CreateNetworkConfig>();
            return this->m_lan.createNetwork(&config->securityConfig, &config->userConfig, &config->networkConfig);
        }

        case Cmd_Communication_SetAdvertiseData: {
            size_t size = 0;
            const u8 *data = req.InAutoSelect(&size);
            if (data == nullptr) {
                return 1;
            }
            return this->m_lan.setAdvertiseData(data, static_cast<u16>(size));
        }

        case Cmd_Communication_GetState: {
            auto *state = reply.Out<u32>();
            if (state == nullptr) {
                return 1;
            }
            *state = static_cast<u32>(this->m_lan.getState());

            if (this->errorState != 0 && this->m_lan.getDisconnectReason() != DisconnectReason::None) {
                return MAKERESULT(0x10, static_cast<u32>(this->m_lan.getDisconnectReason()));
            }
            return 0;
        }

        case Cmd_Communication_GetIpv4Address: {
            u32 virtualAddress = 0, virtualMask = 0;
            if (this->m_lan.getVirtualIpv4(&virtualAddress, &virtualMask)) {
                auto *outAddress = reply.Out<u32>();
                auto *outMask = reply.Out<u32>();
                if (outAddress == nullptr || outMask == nullptr) {
                    return 1;
                }
                *outAddress = virtualAddress;
                *outMask = virtualMask;
                LogFormat("get_ipv4_address (relay) %x %x", *outAddress, *outMask);
                return 0;
            }

            ScopedNifmSession session;
            Result rc = session.GetResult();
            if (R_FAILED(rc)) {
                LogFormat("GetIpv4Address failed to acquire nifm session: %x", rc);
                return rc;
            }

            u32 address = 0, netmask = 0, gateway = 0, primaryDns = 0, secondaryDns = 0;
            rc = nifmGetCurrentIpConfigInfo(&address, &netmask, &gateway, &primaryDns, &secondaryDns);

            auto *outAddress = reply.Out<u32>();
            auto *outMask = reply.Out<u32>();
            if (outAddress == nullptr || outMask == nullptr) {
                return 1;
            }
            *outAddress = ByteSwap32(address);
            *outMask = ByteSwap32(netmask);
            LogFormat("get_ipv4_address %x %x", *outAddress, *outMask);
            return rc;
        }

        case Cmd_Communication_GetNetworkInfo: {
            auto *out = reinterpret_cast<NetworkInfo *>(req.AllocOutPointer(sizeof(NetworkInfo)));
            if (out == nullptr) {
                return ldn_nx::ResultServerOutOfResource;
            }
            LogFormat("get_network_info %p state: %d", out, static_cast<u32>(this->m_lan.getState()));
            const Result rc = this->m_lan.getNetworkInfo(out);
            if (R_SUCCEEDED(rc)) {
                reply.AddOutPointer(out, sizeof(NetworkInfo));
            }
            return rc;
        }

        case Cmd_Communication_GetDisconnectReason: {
            auto *reason = reply.Out<u32>();
            if (reason == nullptr) {
                return 1;
            }
            *reason = static_cast<u32>(this->m_lan.getDisconnectReason());
            LogFormat("GetDisconnectReason state: %d reason: %u", static_cast<u32>(this->m_lan.getState()), *reason);
            return 0;
        }

        case Cmd_Communication_GetNetworkInfoLatestUpdate: {
            auto *info = reinterpret_cast<NetworkInfo *>(req.AllocOutPointer(sizeof(NetworkInfo)));
            if (info == nullptr) {
                return ldn_nx::ResultServerOutOfResource;
            }
            size_t updatesCapacity = 0;
            u8 *updates = req.OutPointer(0,  0, &updatesCapacity);
            size_t count = updatesCapacity / sizeof(NodeLatestUpdate);
            if (count > static_cast<size_t>(NodeCountMax)) {
                count = static_cast<size_t>(NodeCountMax);
            }
            LogFormat("get_network_info_latest buffer %p updates %p count %d", info, updates, static_cast<int>(count));

            const Result rc = this->m_lan.getNetworkInfo(info, reinterpret_cast<NodeLatestUpdate *>(updates), static_cast<int>(count));
            if (R_SUCCEEDED(rc)) {
                reply.AddOutPointer(info, sizeof(NetworkInfo));
                reply.AddOutPointer(updates, count * sizeof(NodeLatestUpdate));
            }
            return rc;
        }

        case Cmd_Communication_GetSecurityParameter: {
            auto *out = reply.Out<SecurityParameter>();
            if (out == nullptr) {
                return 1;
            }
            NetworkInfo info{};
            const Result rc = this->m_lan.getNetworkInfo(&info);
            if (R_SUCCEEDED(rc)) {
                NetworkInfo2SecurityParameter(&info, out);
            }
            return rc;
        }

        case Cmd_Communication_GetNetworkConfig: {
            auto *out = reply.Out<NetworkConfig>();
            if (out == nullptr) {
                return 1;
            }
            NetworkInfo info{};
            const Result rc = this->m_lan.getNetworkInfo(&info);
            if (R_SUCCEEDED(rc)) {
                NetworkInfo2NetworkConfig(&info, out);
            }
            return rc;
        }

        case Cmd_Communication_AttachStateChangeEvent: {
            if (!this->stateEventCreated) {
                return 1;
            }
            reply.AddCopyHandle(this->stateEvent.revent);
            return 0;
        }

        case Cmd_Communication_Scan: {
            constexpr size_t FilterOffset = (sizeof(u16) + alignof(ScanFilter) - 1) & ~(alignof(ScanFilter) - 1);
            if (!req.InSizeOk(FilterOffset + sizeof(ScanFilter))) {
                return 1;
            }
            auto *count = reply.Out<u32>();
            if (count == nullptr) {
                return 1;
            }

            const u8 *payload = req.in_data;
            const u16 channel = *reinterpret_cast<const u16 *>(payload);
            (void)channel;
            const auto *filter = reinterpret_cast<const ScanFilter *>(payload + FilterOffset);

            size_t capacity = 0;
            bool isPointer = false;
            u8 *buffer = req.OutAutoSelect(FilterOffset + sizeof(ScanFilter), &capacity, &isPointer);
            u16 scanned = static_cast<u16>(capacity / sizeof(NetworkInfo));

            const Result rc = this->m_lan.scan(reinterpret_cast<NetworkInfo *>(buffer), &scanned, *filter);
            *count = scanned;

            if (R_SUCCEEDED(rc)) {
                if (buffer != nullptr && isPointer) {
                    reply.AddOutPointer(buffer, static_cast<size_t>(scanned) * sizeof(NetworkInfo));
                } else {
                    reply.AddOutPointer(nullptr, 0);
                }
            }
            LogFormat("scan %d %d", scanned, rc);
            return rc;
        }

        case Cmd_Communication_Connect: {
            if (!req.InSizeOk(sizeof(ConnectNetworkData))) {
                return 1;
            }
            size_t size = 0;
            const u8 *buffer = req.InPointer(0, &size);
            if (buffer == nullptr || size < sizeof(NetworkInfo)) {
                buffer = req.InBuffer(0, &size);
            }
            const auto *data = (buffer != nullptr && size >= sizeof(NetworkInfo))
                ? reinterpret_cast<const NetworkInfo *>(buffer)
                : nullptr;
            if (data == nullptr) {
                return 1;
            }
            const auto *param = req.In<ConnectNetworkData>();
            LogFormat("ICommunicationService::connect");
            LogHex(data, sizeof(NetworkInfo));
            LogHex(param, sizeof(*param));
            return this->m_lan.connect(data, const_cast<UserConfig *>(&param->userConfig), static_cast<u16>(param->localCommunicationVersion));
        }

        case Cmd_Communication_SetProtocol: {
            if (!req.InSizeOk(sizeof(u32))) {
                return 1;
            }
            return this->SetProtocol(*req.In<u32>());
        }

        case Cmd_Communication_ScanPrivate:
        case Cmd_Communication_SetWirelessRestriction:
        case Cmd_Communication_CreateNetworkPrivate:
        case Cmd_Communication_Reject:
        case Cmd_Communication_SetStationAcceptPolicy:
        case Cmd_Communication_AddAcceptFilterEntry:
        case Cmd_Communication_ClearAcceptFilter:
        case Cmd_Communication_ConnectPrivate:
            return 0;

        default:
            return ldn_nx::ResultUnknownCommandId;
    }
}

Result IClientProcessMonitor::Invoke(ldn_nx::Request &req, ldn_nx::Reply &reply) {
    (void)reply;
    switch (req.cmd_id) {
        case Cmd_ClientProcessMonitor_RegisterClient:
            LogFormat("IClientProcessMonitor::RegisterClient pid: %llu",
                      static_cast<unsigned long long>(ReadClientProcessId(req)));
            return 0;
        default:
            return ldn_nx::ResultUnknownCommandId;
    }
}

bool ILdnConfigService::s_enabled = true;
ILdnConfigService::ExtraHandler ILdnConfigService::s_extra = nullptr;

void ILdnConfigService::SetExtraHandler(ExtraHandler handler) {
    s_extra = handler;
}

bool ILdnConfigService::IsEnabled() {
    return s_enabled;
}

void ILdnConfigService::SetEnabled(bool enabled) {
    s_enabled = enabled;
}

Result ILdnConfigService::Invoke(ldn_nx::Request &req, ldn_nx::Reply &reply) {
    switch (req.cmd_id) {
        case Cmd_Config_GetVersion: {
            auto *version = reply.Out<LdnMitmVersion>();
            if (version == nullptr) {
                return 1;
            }
            std::memset(version->raw, 0, sizeof(version->raw));
            std::strncpy(version->raw, GITDESCVER, sizeof(version->raw) - 1);
            return 0;
        }
        case Cmd_Config_GetLogging: {
            auto *enabled = reply.Out<u32>();
            if (enabled == nullptr) {
                return 1;
            }
            return GetLogging(enabled);
        }
        case Cmd_Config_SetLogging: {
            if (!req.InSizeOk(sizeof(u32))) {
                return 1;
            }
            return SetLogging(*req.In<u32>());
        }
        case Cmd_Config_GetEnabled: {
            auto *enabled = reply.Out<u32>();
            if (enabled == nullptr) {
                return 1;
            }
            *enabled = s_enabled ? 1 : 0;
            return 0;
        }
        case Cmd_Config_SetEnabled: {
            if (!req.InSizeOk(sizeof(u32))) {
                return 1;
            }
            s_enabled = (*req.In<u32>() != 0);
            return 0;
        }
        default:
            return s_extra != nullptr ? s_extra(req, reply) : ldn_nx::ResultUnknownCommandId;
    }
}

ILdnMitMService::ILdnMitMService(Handle forward_session, LanDiscoveryFactory lan_factory, u64 program_id) : m_forwardSession(forward_session), m_lanFactory(lan_factory), m_programId(program_id) {
    LogFormat("LdnMitMService created");
}

Result ILdnMitMService::Invoke(ldn_nx::Request &req, ldn_nx::Reply &reply) {
    switch (req.cmd_id) {
        case Cmd_Mitm_CreateUserLocalCommunicationService: {
            LogFormat("CreateUserLocalCommunicationService: enabled %d", static_cast<u32>(ILdnConfigService::IsEnabled()));

            if (ILdnConfigService::IsEnabled()) {
                ILanDiscovery *lan = this->m_lanFactory != nullptr ? this->m_lanFactory() : nullptr;
                if (lan != nullptr) {
                    lan->setProgramId(this->m_programId);
                }
                if (lan == nullptr) {
                    return ldn_nx::ResultServerOutOfResource;
                }
                auto *service = new (std::nothrow) ICommunicationService(lan);
                if (service == nullptr) {
                    delete lan;
                    return ldn_nx::ResultServerOutOfResource;
                }
                reply.AddObject(service);
                return 0;
            }
            return ldn_nx::ResultShouldForwardToSession;
        }
        case Cmd_Mitm_CreateClientProcessMonitor: {
            LogFormat("CreateClientProcessMonitor called");
            reply.AddObject(new IClientProcessMonitor());
            return 0;
        }
        case Cmd_Mitm_CreateLdnMitmConfigService: {
            reply.AddObject(new ILdnConfigService());
            return 0;
        }
        default:
            return ldn_nx::ResultShouldForwardToSession;
    }
}

}
