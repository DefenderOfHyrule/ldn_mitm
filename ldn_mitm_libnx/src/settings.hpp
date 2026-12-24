#pragma once

#include <cstddef>
#include <cstdint>

namespace settings {
    constexpr uint32_t VirtualNetwork = 0x0A0D0000u;
    constexpr uint32_t VirtualNetmask = 0xFFFF0000u;

    constexpr size_t ServerMax = 128;

    void Load();
    void SetPath(const char *path);

    bool RelayEnabled();
    void SetRelayEnabled(bool enabled);

    void GetServer(char *out, size_t size);
    bool SetServer(const char *server);

    bool BsdSkipFirstSession();

    uint16_t Pmtu();
    bool SetPmtu(uint16_t pmtu);

    uint32_t VirtualIp();
    bool SetVirtualIp(uint32_t ip);
    bool IsUsableVirtualIp(uint32_t ip);

}
