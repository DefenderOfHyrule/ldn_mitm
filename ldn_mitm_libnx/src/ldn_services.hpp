#pragma once

#include <memory>

#include <switch.h>

#include "ipc_server.hpp"
#include "lan_discovery_interface.hpp"
#include "ldn_types.hpp"

namespace ams::mitm::ldn {
    class ICommunicationService final : public ldn_nx::ServerObject {
        public:
            explicit ICommunicationService(ILanDiscovery *lan);
            ~ICommunicationService() override;

            Result Invoke(ldn_nx::Request &req, ldn_nx::Reply &reply) override;
            void Release() override { }

        private:
            Result InitializeService();
            Result FinalizeService();
            Result SetProtocol(u32 protocol);
            void OnEventFired();

            std::unique_ptr<ILanDiscovery> m_lanOwner;
            ILanDiscovery &m_lan;
            Event stateEvent;
            bool stateEventCreated = false;
            u64 errorState = 0;
            u32 m_protocol = 1;
    };

    class IClientProcessMonitor final : public ldn_nx::ServerObject {
        public:
            Result Invoke(ldn_nx::Request &req, ldn_nx::Reply &reply) override;
    };

    struct LdnMitmVersion {
        char raw[32];
    };

    class ILdnConfigService final : public ldn_nx::ServerObject {
        public:
            Result Invoke(ldn_nx::Request &req, ldn_nx::Reply &reply) override;

            static bool IsEnabled();
            static void SetEnabled(bool enabled);

            using ExtraHandler = Result (*)(ldn_nx::Request &req, ldn_nx::Reply &reply);
            static void SetExtraHandler(ExtraHandler handler);

        private:
            static bool s_enabled;
            static ExtraHandler s_extra;
    };

    using LanDiscoveryFactory = ILanDiscovery *(*)();

    class ILdnMitMService final : public ldn_nx::ServerObject {
        public:
            ILdnMitMService(Handle forward_session, LanDiscoveryFactory lan_factory, u64 program_id = 0);

            Result Invoke(ldn_nx::Request &req, ldn_nx::Reply &reply) override;

            Handle forward_session() const { return m_forwardSession; }

        private:
            Handle m_forwardSession;
            LanDiscoveryFactory m_lanFactory;
            u64 m_programId;
    };

}
