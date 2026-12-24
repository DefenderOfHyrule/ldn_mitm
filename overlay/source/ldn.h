#pragma once
#include <switch.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    Service s;
} LdnMitmConfigService;

Result ldnMitmSaveLogToFile(LdnMitmConfigService *s);
Result ldnMitmGetVersion(LdnMitmConfigService *s, char *version);
Result ldnMitmGetLogging(LdnMitmConfigService *s, u32 *enabled);
Result ldnMitmSetLogging(LdnMitmConfigService *s, u32 enabled);
Result ldnMitmGetEnabled(LdnMitmConfigService *s, u32 *enabled);
Result ldnMitmSetEnabled(LdnMitmConfigService *s, u32 enabled);
Result ldnMitmGetConfig(LdnMitmConfigService *out);
Result ldnMitmGetConfigFromService(Service* s, LdnMitmConfigService *out);

typedef struct {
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
} LdnMitmRelayStatus;

Result ldnMitmGetRelayEnabled(LdnMitmConfigService *s, u32 *enabled);
Result ldnMitmSetRelayEnabled(LdnMitmConfigService *s, u32 enabled);
Result ldnMitmGetRelayServer(LdnMitmConfigService *s, char *server, size_t size);
Result ldnMitmSetRelayServer(LdnMitmConfigService *s, const char *server);
Result ldnMitmGetRelayStatus(LdnMitmConfigService *s, LdnMitmRelayStatus *status);
Result ldnMitmGetVirtualIp(LdnMitmConfigService *s, u32 *ip);
Result ldnMitmSetVirtualIp(LdnMitmConfigService *s, u32 ip);

#define LDN_MITM_PMTU_DEFAULT 1400
#define LDN_MITM_PMTU_MIN     500
#define LDN_MITM_PMTU_MAX     1500
#define LDN_MITM_PMTU_PRESETS { 0, 500, 600, 700, 800, 900, 1000, 1100, 1200, 1300, 1400, 1500 }
#define LDN_MITM_PMTU_PRESET_COUNT 12
Result ldnMitmGetPmtu(LdnMitmConfigService *s, u32 *pmtu);
Result ldnMitmSetPmtu(LdnMitmConfigService *s, u32 pmtu);

#ifdef __cplusplus
}
#endif
