#pragma once

#include <cstddef>
#include <cstdint>

namespace relay {
    enum class State : uint32_t {
        Stopped    = 0,
        Resolving  = 1,
        Connecting = 2,
        Connected  = 3,
        Error      = 4,
    };

    struct Status {
        State    state = State::Stopped;
        uint32_t server_ip = 0;
        uint16_t server_port = 0;
        int32_t  latency_ms = -1;
        uint64_t packets_sent = 0;
        uint64_t packets_received = 0;
    };

    constexpr uint16_t DefaultPort = 11451;

    constexpr uint16_t DefaultPmtu = 1400;
    constexpr uint16_t MinPmtu     = 500;
    constexpr uint16_t MaxPmtu     = 1500;
    void SetPmtu(uint16_t pmtu);
    uint16_t GetPmtu();

    void SetLinkMtu(uint16_t mtu);
    uint16_t EffectivePmtu();

    bool ParseServer(const char *text, char *host, size_t host_size, uint16_t *port);

    void Acquire(const char *server);
    void Release();

    void SetServer(const char *server);

    Status GetStatus();

    bool WaitConnected(int timeout_ms);

}
