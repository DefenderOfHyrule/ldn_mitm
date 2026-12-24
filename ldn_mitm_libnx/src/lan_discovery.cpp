#include "lan_discovery.hpp"
#include <arpa/inet.h>
#include "ipinfo.hpp"
#include "nifm_manager.hpp"
#include "settings.hpp"
#include "net/relay_client.hpp"
#include "net/vnet.hpp"

namespace ams::mitm::ldn {
    namespace {
        constexpr uintptr_t AlignUp(uintptr_t value, size_t alignment) {
            return (value + alignment - 1) & ~static_cast<uintptr_t>(alignment - 1);
        }
    }

    static const int ModuleID = 0xFD;
    static const int LdnModuleId = 0xCB;

    const char *LANDiscovery::FakeSsid = "12345678123456781234567812345678";
    const LanEventFunc LANDiscovery::EmptyFunc = [](){};

    int LanStation::onRead() {
        if (!this->socket) {
            LogFormat("Nullptr %d\n", this->nodeId);
            return -1;
        }
        return this->socket->recvPacket([&](LANPacketType type, const void *data, size_t size, ReplyFunc reply) -> int {
			(void)(reply);
            if (type == LANPacketType::Connect) {
                LogFormat("on connect");
                NodeInfo *info = (decltype(info))data;
                if (size != sizeof(*info)) {
                    LogFormat("NodeInfo size is wrong");
                    return -1;
                }
                *this->nodeInfo = *info;
                this->status = NodeStatus::Connected;

                this->discovery->updateNodes();
            } else {
                LogFormat("unexpecting type %d", static_cast<int>(type));
            }
            return 0;
        });
    }

    void LanStation::link(int fd) {
        this->socket = std::make_unique<TcpLanSocketBase>(this->discovery->backend(), fd);
        this->status = NodeStatus::Connect;
    }

    LDTcpSocket::LDTcpSocket(int fd, LANDiscovery *discovery)
        :   TcpLanSocketBase(discovery->backend(), fd),
            discovery(discovery) {
        /* ... */
    }

    void LanStation::onClose() {
        LogFormat("LanStation::onClose %d", this->nodeId);
        this->reset();
        this->discovery->updateNodes();
    }

    LDUdpSocket::LDUdpSocket(int fd, LANDiscovery *discovery)
        :   UdpLanSocketBase(discovery->backend(), fd, discovery->getListenPort()),
            discovery(discovery) {
        /* ... */
    }

    const NetworkInfo *LANDiscovery::networkInfoFor(const ldn_net::Addr &sender) {
        if (sender.ip != RelayServerScanAddress || this->programId == 0 ||
            this->networkInfo.networkId.intentId.localCommunicationId != DefaultLocalCommunicationId) {
            return &this->networkInfo;
        }
        this->serverNetworkInfo = this->networkInfo;
        this->serverNetworkInfo.networkId.intentId.localCommunicationId = this->programId;
        return &this->serverNetworkInfo;
    }

    int LDUdpSocket::onRead() {
        LogFormat("LDUdpSocket::onRead");
        return this->recvPacket([&](LANPacketType type, const void *data, size_t size, ReplyFunc reply) -> int {
            switch (type) {
                case LANPacketType::Scan: {
                    if (this->discovery->getState() == CommState::AccessPointCreated) {
                        reply(LANPacketType::ScanResp, this->discovery->networkInfoFor(this->lastSender()), sizeof(NetworkInfo));
                    }
                    break;
                }
                case LANPacketType::ScanResp: {
                    LogFormat("ScanResp");
                    NetworkInfo *info = (decltype(info))data;
                    if (size != sizeof(*info)) {
                        break;
                    }
                    this->scanResults.insert({info->common.bssid, *info});
                    break;
                }
                default: {
                    LogFormat("LDUdpSocket::onRead unhandle type %d", static_cast<int>(type));
                    break;
                }
            }
            return 0;
        });
    }

    void LDUdpSocket::onClose() {
        discovery->disconnect_reason = DisconnectReason::SignalLost;
        discovery->setState(CommState::Error);
    };

    int LDTcpSocket::onRead() {
        LogFormat("LDTcpSocket::onRead");
        const auto state = this->discovery->getState();
        if (state == CommState::Station || state == CommState::StationConnected) {
            return this->recvPacket([&](LANPacketType type, const void *data, size_t size, ReplyFunc reply) -> int {
				(void)(reply);
                if (type == LANPacketType::SyncNetwork) {
                    LogFormat("SyncNetwork");
                    NetworkInfo *info = (decltype(info))data;
                    if (size != sizeof(*info)) {
                        return -1;
                    }

                    this->discovery->onSyncNetwork(info);
                } else {
                    LogFormat("LDTcpSocket::onRead unhandle type %d", static_cast<int>(type));
                    return -1;
                }

                return 0;
            });
        } else if (state == CommState::AccessPointCreated) {
            ldn_net::Addr addr;
            int new_fd = this->net.Accept(this->getFd(), &addr);
            if (new_fd < 0)
            {
                LogFormat("accept failed");
                return -1;
            }
            this->discovery->onConnect(new_fd);
            return 0;
        } else {
            LogFormat("LDTcpSocket::onRead wrong state %d", static_cast<int>(state));
            return -1;
        }
    }

    void LDTcpSocket::onClose() {
        LogFormat("LDTcpSocket::onClose");
        this->discovery->onDisconnectFromHost();
    }

    u32 LDUdpSocket::getBroadcast() {
        return this->discovery->getBroadcast();
    }

    Result LANDiscovery::getIpConfig(u32 *address, u32 *netmask) {
        if (this->relayMode) {
            *address = this->relayAddress;
            *netmask = this->relayNetmask;
            return 0;
        }

        ScopedNifmSession session;
        Result rc = session.GetResult();
        if (R_FAILED(rc)) {
            LogFormat("getIpConfig failed to acquire nifm session: %x", rc);
            return rc;
        }
        u32 gateway, primary_dns, secondary_dns;
        rc = nifmGetCurrentIpConfigInfo(address, netmask, &gateway, &primary_dns, &secondary_dns);
        if (R_FAILED(rc)) {
            return rc;
        }
        *address = ntohl(*address);
        *netmask = ntohl(*netmask);
        return 0;
    }

    u32 LANDiscovery::getBroadcast() {
        u32 address, netmask;
        if (R_FAILED(this->getIpConfig(&address, &netmask))) {
            LogFormat("Broadcast failed to get ip");
            return 0xFFFFFFFF;
        }
        return address | ~netmask;
    }

    bool LANDiscovery::getVirtualIpv4(u32 *address, u32 *netmask) {
        if (this->initialized) {
            if (!this->relayMode) {
                return false;
            }
            *address = this->relayAddress;
            *netmask = this->relayNetmask;
            return true;
        }
        if (!this->wantsRelay()) {
            return false;
        }
        *address = settings::VirtualIp();
        *netmask = settings::VirtualNetmask;
        return true;
    }

    void LANDiscovery::onSyncNetwork(NetworkInfo *info) {
        this->networkInfo = *info;
        if (this->state == CommState::Station) {
            this->setState(CommState::StationConnected);
        }
        this->onNetworkInfoChanged();
    }

    void LANDiscovery::onConnect(int new_fd) {
        LogFormat("Accepted %d", new_fd);
        if (this->stationCount() >= StationCountMax) {
            LogFormat("Close new_fd. stations are full");
            this->net->Close(new_fd);
            return;
        }

        bool found = false;
        for (auto &i : this->stations) {
            if (i.getStatus() == NodeStatus::Disconnected) {
                i.link(new_fd);
                found = true;
                break;
            }
        }

        if (!found) {
            LogFormat("Close new_fd. no free station found");
            this->net->Close(new_fd);
        }
    }

    void LANDiscovery::onDisconnectFromHost() {
        LogFormat("onDisconnectFromHost state: %d", static_cast<int>(this->state));
        if (this->state == CommState::StationConnected) {
            this->setState(CommState::Station);
        }
    }

    void LANDiscovery::onNetworkInfoChanged() {
        if (this->isNodeStateChanged()) {
            this->lanEvent();
        }
        return;
    }

    Result LANDiscovery::setAdvertiseData(const u8 *data, uint16_t size) {
        if (size > AdvertiseDataSizeMax) {
            return MAKERESULT(ModuleID, 10);
        }

        if (size > 0 && data != nullptr) {
            std::memcpy(this->networkInfo.ldn.advertiseData, data, size);
        } else {
            LogFormat("LANDiscovery::setAdvertiseData data %p size %lu", data, size);
        }
        this->networkInfo.ldn.advertiseDataSize = size;

        this->updateNodes();

        return 0;
    }

    Result LANDiscovery::initNetworkInfo() {
        Result rc = getFakeMac(&this->networkInfo.common.bssid);
        if (R_FAILED(rc)) {
            return rc;
        }
        this->networkInfo.common.channel = 6;
        this->networkInfo.common.linkLevel = 3;
        this->networkInfo.common.networkType = 2;
        this->networkInfo.common.ssid = FakeSsid;

        auto nodes = this->networkInfo.ldn.nodes;
        for (int i = 0; i < NodeCountMax; i++) {
            nodes[i].nodeId = i;
            nodes[i].isConnected = 0;
        }

        return 0;
    }

    Result LANDiscovery::getFakeMac(MacAddress *mac) {
        mac->raw[0] = 0x02;
        mac->raw[1] = 0x00;

        if (this->relayMode) {
            const u32 ip = this->relayAddress;
            memcpy(mac->raw + 2, &ip, sizeof(ip));
            return 0;
        }

        ScopedNifmSession session;
        Result rc = session.GetResult();
        if (R_FAILED(rc)) {
            return rc;
        }

        u32 ip;
        rc = nifmGetCurrentIpAddress(&ip);
        if (R_SUCCEEDED(rc)) {
            ip = ntohl(ip);
            memcpy(mac->raw + 2, &ip, sizeof(ip));
        }

        return rc;
    }

    Result LANDiscovery::setSocketOpts(int fd) {
        int rc;

        {
            rc = this->net->SetBroadcast(fd);
            if (rc != 0) {
                return MAKERESULT(ModuleID, 4);
            }
        }
        {
            rc = this->net->SetReuseAddr(fd);
            if (rc != 0) {
                // return MAKERESULT(ModuleID, 5);
                LogFormat("SO_REUSEADDR failed");
            }
        }

        return 0;
    }

    Result LANDiscovery::initTcp(bool listening) {
        int fd;
        Result rc;
        LdnLock<LdnMutex> lock(this->pollMutex);

        if (this->tcp) {
            this->tcp->close();
        }
        fd = this->net->Socket(true);
        if (fd < 0) {
            return MAKERESULT(ModuleID, 6);
        }
        auto tcpSocket = std::make_unique<LDTcpSocket>(fd, this);

        if (listening) {
            this->net->SetReuseAddr(fd);
            if (this->net->Bind(fd, ldn_net::Addr{0, listenPort}) != 0) {
                return MAKERESULT(ModuleID, 7);
            }
            if (this->net->Listen(fd, 10) != 0) {
                return MAKERESULT(ModuleID, 8);
            }
        }
        rc = setSocketOpts(fd);
        if (R_FAILED(rc)) {
            return rc;
        }

        this->tcp = std::move(tcpSocket);

        return 0;
    }

    Result LANDiscovery::initUdp(bool listening) {
        int fd;
        Result rc;
        LdnLock<LdnMutex> lock(this->pollMutex);

        if (this->udp) {
            this->udp->close();
        }
        fd = this->net->Socket(false);
        if (fd < 0) {
            return MAKERESULT(ModuleID, 1);
        }
        auto udpSocket = std::make_unique<LDUdpSocket>(fd, this);

        if (listening) {
            if (this->net->Bind(fd, ldn_net::Addr{0, listenPort}) != 0) {
                return MAKERESULT(ModuleID, 2);
            }
        }
        rc = setSocketOpts(fd);
        if (R_FAILED(rc)) {
            return rc;
        }

        this->udp = std::move(udpSocket);

        return 0;
    }

    void LANDiscovery::initNodeStateChange() {
        for (auto &i : this->nodeChanges) {
            i.stateChange = NodeStateChange_None;
        }
        for (auto &i : this->nodeLastStates) {
            i = 0;
        }
    }

    bool LANDiscovery::isNodeStateChanged() {
        bool changed = false;
        const auto &nodes = this->networkInfo.ldn.nodes;
        for (int i = 0; i < NodeCountMax; i++) {
            if (nodes[i].isConnected != this->nodeLastStates[i]) {
                if (nodes[i].isConnected) {
                    this->nodeChanges[i].stateChange |= NodeStateChange_Connect;
                } else {
                    this->nodeChanges[i].stateChange |= NodeStateChange_Disconnect;
                }
                this->nodeLastStates[i] = nodes[i].isConnected;
                changed = true;
            }
        }
        return changed;
    }

    void LANDiscovery::Worker(void* args) {
        LANDiscovery* self = (LANDiscovery*)args;

        self->worker();
    }

    Result LANDiscovery::scan(NetworkInfo *pOutNetwork, u16 *count, ScanFilter filter) {
        {
            LdnLock<LdnMutex> lock(this->pollMutex);
            this->udp->scanResults.clear();
        }

        int len = this->udp->sendBroadcast(LANPacketType::Scan);
        if (len < 0) {
            return MAKERESULT(ModuleID, 20);
        }

        svcSleepThread(1000000000L); // 1sec

        LdnLock<LdnMutex> lock(this->pollMutex);
        int i = 0;
        for (auto& item : this->udp->scanResults) {
            if (i >= *count) {
                break;
            }
            auto &info = item.second;

            bool copy = true;
            // filter
            if (filter.flag & ScanFilterFlag_LocalCommunicationId) {
                copy &= filter.networkId.intentId.localCommunicationId == info.networkId.intentId.localCommunicationId;
            }
            if (filter.flag & ScanFilterFlag_SessionId) {
                copy &= filter.networkId.sessionId == info.networkId.sessionId;
            }
            if (filter.flag & ScanFilterFlag_NetworkType) {
                copy &= filter.networkType == info.common.networkType;
            }
            if (filter.flag & ScanFilterFlag_Ssid) {
                copy &= filter.ssid == info.common.ssid;
            }
            if (filter.flag & ScanFilterFlag_SceneId) {
                copy &= filter.networkId.intentId.sceneId == info.networkId.intentId.sceneId;
            }

            if (copy) {
                pOutNetwork[i++] = info;
            }
        }
        *count = i;

        return 0;
    }

    void LANDiscovery::resetStations() {
        for (auto &i : this->stations) {
            i.reset();
        }
    }

    int LANDiscovery::stationCount() {
        int count = 0;

        for (auto const &i : this->stations) {
            if (i.getStatus() != NodeStatus::Disconnected) {
                count++;
            }
        }

        return count;
    }

    void LANDiscovery::updateNodes() {
        int count = 0;
        for (auto &i : this->stations) {
            bool connected = i.getStatus() == NodeStatus::Connected;
            if (connected) {
                count++;
            }
            i.overrideInfo();
        }
        this->networkInfo.ldn.nodeCount = count + 1;

        for (auto &i : stations) {
            if (i.getStatus() == NodeStatus::Connected) {
                int ret = i.sendPacket(LANPacketType::SyncNetwork, &this->networkInfo, sizeof(this->networkInfo));
                if (ret < 0) {
                    LogFormat("Failed to sendTcp");
                }
            }
        }

        this->onNetworkInfoChanged();
    }

    int LANDiscovery::loopPoll() {
        int rc;
        if (!initialized) {
            return 0;
        }

        LdnLock<LdnMutex> lock(this->pollMutex);
        int nfds = 2 + StationCountMax;
        Pollable *fds[nfds];
        fds[0] = this->udp.get();
        fds[1] = this->tcp.get();
        for (int i = 0; i < StationCountMax; i++) {
            fds[2 + i] = this->stations.data() + i;
        }
        rc = Pollable::Poll(*this->net, fds, nfds);

        return rc;
    }

    LANDiscovery::~LANDiscovery() {
        LogFormat("~LANDiscovery");
        if (this->initialized) {
            LogFormat("finalize not called");
            Result rc = this->finalize();
            LogFormat("finalize: %d", rc);
        }
    }

    void LANDiscovery::worker() {
        while (!this->stop) {
            int rc = loopPoll();
            if (rc < 0) {
                break;
            }
            svcSleepThread(10000000L); // 10ms
        }
        vnet::ThreadExit();
        LogFormat("Worker exit");
    }

    Result LANDiscovery::getNetworkInfo(NetworkInfo *pOutNetwork) {
        Result rc = 0;

        if (this->state == CommState::AccessPointCreated || this->state == CommState::StationConnected) {
            std::memcpy(pOutNetwork, &networkInfo, sizeof(networkInfo));
        } else {
            rc = MAKERESULT(LdnModuleId, 32);
        }

        return rc;
    }

    Result LANDiscovery::getNetworkInfo(NetworkInfo *pOutNetwork, NodeLatestUpdate *pOutUpdates, int bufferCount) {
        Result rc = 0;

        if (bufferCount < 0 || bufferCount > NodeCountMax) {
            return MAKERESULT(ModuleID, 50);
        }

        if (this->state == CommState::AccessPointCreated || this->state == CommState::StationConnected) {
            std::memcpy(pOutNetwork, &networkInfo, sizeof(networkInfo));

            char str[10] = {0};
            for (int i = 0; i < bufferCount; i++) {
                pOutUpdates[i].stateChange = nodeChanges[i].stateChange;
                nodeChanges[i].stateChange = NodeStateChange_None;
                str[i] = '0' + pOutUpdates[i].stateChange;
            }
            LogFormat("getNetworkInfo updates %s", str);
        } else {
            rc = MAKERESULT(LdnModuleId, 32);
        }

        return rc;
    }

    Result LANDiscovery::getNodeInfo(NodeInfo *node, const UserConfig *userConfig, u16 localCommunicationVersion) {
        u32 ipAddress;
        Result rc;
        if (this->relayMode) {
            ipAddress = this->relayAddress;
        } else {
            ScopedNifmSession session;
            rc = session.GetResult();
            if (R_FAILED(rc)) {
                return rc;
            }

            rc = nifmGetCurrentIpAddress(&ipAddress);
            if (R_FAILED(rc))
            {
                return rc;
            }
            ipAddress = ntohl(ipAddress);
        }
        rc = getFakeMac(&node->macAddress);
        if (R_FAILED(rc)) {
            return rc;
        }

        node->isConnected = 1;
        strcpy(node->userName, userConfig->userName);
        node->localCommunicationVersion = localCommunicationVersion;
        node->ipv4Address = ipAddress;

        return 0;
    }

    Result LANDiscovery::createNetwork(const SecurityConfig *securityConfig, const UserConfig *userConfig, const NetworkConfig *networkConfig) {
        LogFormat("SecurityConfig");
        LogHex(securityConfig->passphrase, securityConfig->passphraseSize);
        Result rc = 0;

        if (this->state != CommState::AccessPoint) {
            return MAKERESULT(LdnModuleId, 32);
        }

        rc = this->initTcp(true);
        if (R_FAILED(rc)) {
            return rc;
        }
        rc = this->initNetworkInfo();
        if (R_FAILED(rc)) {
            return rc;
        }
        this->networkInfo.ldn.nodeCountMax = networkConfig->nodeCountMax;
        this->networkInfo.ldn.securityMode = securityConfig->securityMode;

        if (networkConfig->channel == 0) {
            this->networkInfo.common.channel = 6;
        } else {
            this->networkInfo.common.channel = networkConfig->channel;
        }

        randomGet(&this->networkInfo.networkId.sessionId, sizeof(SessionId));
        this->networkInfo.networkId.intentId = networkConfig->intentId;

        NodeInfo *node0 = &this->networkInfo.ldn.nodes[0];
        rc = this->getNodeInfo(node0, userConfig, networkConfig->localCommunicationVersion);
        if (R_FAILED(rc)) {
            return rc;
        }

        this->setState(CommState::AccessPointCreated);

        this->initNodeStateChange();
        node0->isConnected = 1;
        this->updateNodes();

        return rc;
    }

    Result LANDiscovery::destroyNetwork() {
        if (this->tcp) {
            this->tcp->close();
        }
        this->resetStations();

        this->setState(CommState::AccessPoint);

        return 0;
    }

    Result LANDiscovery::disconnect() {
        if (this->tcp) {
            this->tcp->close();
        }
        this->setState(CommState::Station);

        return 0;
    }

    Result LANDiscovery::openAccessPoint() {
        this->disconnect_reason = DisconnectReason::None;
        if (this->state == CommState::None) {
            return MAKERESULT(LdnModuleId, 32);
        }

        if (this->tcp) {
            this->tcp->close();
        }
        this->resetStations();

        this->setState(CommState::AccessPoint);

        return 0;
    }

    Result LANDiscovery::closeAccessPoint() {
        if (this->state == CommState::None) {
            return MAKERESULT(LdnModuleId, 32);
        }

        if (this->tcp) {
            this->tcp->close();
        }
        this->resetStations();

        this->setState(CommState::Initialized);

        return 0;
    }

    Result LANDiscovery::openStation() {
        this->disconnect_reason = DisconnectReason::None;
        if (this->state == CommState::None) {
            return MAKERESULT(LdnModuleId, 32);
        }

        if (this->tcp) {
            this->tcp->close();
        }
        this->resetStations();

        this->setState(CommState::Station);

        return 0;
    }

    Result LANDiscovery::closeStation() {
        if (this->state == CommState::None) {
            return MAKERESULT(LdnModuleId, 32);
        }

        if (this->tcp) {
            this->tcp->close();
        }
        this->resetStations();

        this->setState(CommState::Initialized);

        return 0;
    }

    Result LANDiscovery::connect(const NetworkInfo *networkInfo, UserConfig *userConfig, u16 localCommunicationVersion) {
        if (networkInfo->ldn.nodeCount == 0) {
            return MAKERESULT(ModuleID, 30);
        }

        u32 hostIp = networkInfo->ldn.nodes[0].ipv4Address;
        const ldn_net::Addr addr{hostIp, listenPort};
        LogFormat("connect hostIp %x (%s)", hostIp, this->net->Name());

        Result rc = this->initTcp(false);
        if (R_FAILED(rc)) {
            return rc;
        }

        int ret = this->net->Connect(this->tcp->getFd(), addr);
        if (ret != 0) {
            LogFormat("connect failed");
            return MAKERESULT(ModuleID, 31);
        }

        NodeInfo myNode = {0};
        rc = this->getNodeInfo(&myNode, userConfig, localCommunicationVersion);
        if (R_FAILED(rc)) {
            return rc;
        }
        ret = this->tcp->sendPacket(LANPacketType::Connect, &myNode, sizeof(myNode));
        if (ret < 0) {
            LogFormat("sendPacket failed");
            return MAKERESULT(ModuleID, 32);
        }
        this->initNodeStateChange();

        svcSleepThread(1000000000L); // 1sec

        return 0;
    }

    namespace {
        Result UndoNifmSetup(NifmRequest *request, bool requestCreated, bool requestSubmitted, bool mtuChanged, int originalMtu) {
            Result result = 0;

            if (requestSubmitted) {
                result = nifmRequestCancel(request);
                if (R_FAILED(result)) {
                    LogFormat("nifmRequestCancel failed: %x", result);
                }
            }
            if (requestCreated) {
                nifmRequestClose(request);
            }

            if (mtuChanged) {
                NifmNetworkProfileData networkProfile;
                result = nifmGetCurrentNetworkProfile(&networkProfile);
                if (R_FAILED(result)) {
                    LogFormat("restore: nifmGetCurrentNetworkProfile failed: %x", result);
                } else {
                    networkProfile.ip_setting_data.mtu = originalMtu;
                    result = nifmSetNetworkProfile(&networkProfile, &networkProfile.uuid);
                    if (R_FAILED(result)) {
                        LogFormat("restore: nifmSetNetworkProfile failed: %x", result);
                    }
                }
            }

            return result;
        }

    }

    bool (*LANDiscovery::s_relayGate)(u64 pid) = nullptr;

    bool LANDiscovery::wantsRelay() {
        if (!settings::RelayEnabled()) {
            return false;
        }
        if (s_relayGate != nullptr && this->clientPid != 0 && !s_relayGate(this->clientPid)) {
            LogFormat("relay mode is on, but the sockets of pid %llu are not intercepted (game started before relay "
                      "mode was enabled?): using the local network", static_cast<unsigned long long>(this->clientPid));
            return false;
        }
        return true;
    }

    Result LANDiscovery::startRelay() {
        this->net = &ldn_net::Real();
        this->relayMode = false;

        if (!this->wantsRelay()) {
            return 0;
        }

        char server[settings::ServerMax];
        settings::GetServer(server, sizeof(server));
        this->relayAddress = settings::VirtualIp();
        this->relayNetmask = settings::VirtualNetmask;

        if (!ldn_net::PrepareVirtualStack(this->relayAddress, this->relayNetmask)) {
            LogFormat("relay: virtual network failed to start");
            return MAKERESULT(ModuleID, 60);
        }

        relay::Acquire(server);
        this->relayAcquired = true;
        this->relayMode = true;
        this->net = &ldn_net::Virtual();

        LogFormat("relay mode: %s, virtual ip %u.%u.%u.%u, pmtu %u (in use %u)", server,
                  (this->relayAddress >> 24) & 0xFF, (this->relayAddress >> 16) & 0xFF,
                  (this->relayAddress >> 8) & 0xFF, this->relayAddress & 0xFF,
                  static_cast<unsigned>(relay::GetPmtu()), static_cast<unsigned>(relay::EffectivePmtu()));

        if (!relay::WaitConnected(3000)) {
            LogFormat("relay: not connected yet (state %d)", static_cast<int>(relay::GetStatus().state));
        }
        return 0;
    }

    void LANDiscovery::stopRelay() {
        if (this->relayAcquired) {
            relay::Release();
            this->relayAcquired = false;
        }
        this->relayMode = false;
        this->net = &ldn_net::Real();
    }

    Result LANDiscovery::finalize() {
        Result rc = 0;

        if (this->initialized) {
            this->stop = true;
            threadWaitForExit(&this->workerThread);
            threadClose(&this->workerThread);
            this->udp.reset();
            this->tcp.reset();
            this->resetStations();
            this->initialized = false;

            this->stopRelay();

            rc = UndoNifmSetup(&this->request, true, true, this->mtuChanged, this->originalMtu);
            this->mtuChanged = false;

            // release the held session from initialize()
            NifmSessionManager::Release();
        }

        this->setState(CommState::None);

        return rc;
    }

    Result LANDiscovery::initialize(LanEventFunc lanEvent, bool listening) {
        if (this->initialized)
        {
            return 0;
        }

        // acquire nifm session for the entire lifecycle of this network session
        Result rc = NifmSessionManager::Acquire();
        if (R_FAILED(rc)) {
            LogFormat("initialize failed to acquire nifm session: %x", rc);
            return rc;
        }

        this->mtuChanged = false;
        bool requestCreated = false;
        bool requestSubmitted = false;
        auto fail = [&](Result result) -> Result {
            this->stopRelay();
            UndoNifmSetup(&this->request, requestCreated, requestSubmitted, this->mtuChanged, this->originalMtu);
            this->mtuChanged = false;
            NifmSessionManager::Release();
            return result;
        };

        NifmNetworkProfileData networkProfile;
        rc = nifmGetCurrentNetworkProfile(&networkProfile);
        if (R_FAILED(rc))
        {
            LogFormat("nifmGetCurrentNetworkProfile failed: %x", rc);
            originalMtu = 0;
        } else {
            originalMtu = networkProfile.ip_setting_data.mtu;
        }
        LogFormat("network profile left as is (mtu %d)", originalMtu);

        relay::SetLinkMtu(static_cast<u16>(originalMtu > 0 ? originalMtu : 0));

        rc = nifmCreateRequest(&request, true);
        if (R_FAILED(rc))
        {
            LogFormat("nifmCreateRequest failed: %x", rc);
            return fail(rc);
        }
        requestCreated = true;

        rc = nifmSetLocalNetworkMode(&request, true);
        if (R_FAILED(rc)) {
            LogFormat("nifmSetLocalNetworkMode failed %x", rc);
            return fail(rc);
        }

        requestSubmitted = true;
        rc = nifmRequestSubmitAndWait(&request);
        if (R_FAILED(rc))
        {
            LogFormat("nifmRequestSubmitAndWait failed: %x", rc);
            return fail(rc);
        }

        rc = this->startRelay();
        if (R_FAILED(rc)) {
            return fail(rc);
        }

        for (auto &i : stations) {
            i.discovery = this;
            i.nodeInfo = &this->networkInfo.ldn.nodes[i.nodeId];
            i.reset();
        }

        this->lanEvent = lanEvent;
        rc = this->initUdp(listening);
        if (R_FAILED(rc)) {
            LogFormat("initUdp %x", rc);
            return fail(rc);
        }

        rc = threadCreate(&this->workerThread, &Worker, this, reinterpret_cast<void *>(AlignUp(reinterpret_cast<uintptr_t>(stack.get()), ThreadStackAlignment)), StackSize, WorkerThreadPriority, 2);
        if (R_FAILED(rc)) {
            LogFormat("LANDiscovery Failed to threadCreate: %x", rc);
            this->udp.reset();
            return fail(0xF601);
        }

        this->stop = false;
        threadStart(&this->workerThread);
        this->setState(CommState::Initialized);

        this->initialized = true;
        return 0;
    }
}
