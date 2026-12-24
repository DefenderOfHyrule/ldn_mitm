#include "ldn.h"
#include <string.h>

Result ldnMitmGetConfig(LdnMitmConfigService *out) {
    Handle handle;
    Result rc = svcConnectToNamedPort(&handle, "ldnmitm");
    if (R_SUCCEEDED(rc)) {
        serviceCreate(&out->s, handle);
    }
    return rc;
}

Result ldnMitmGetConfigFromService(Service* s, LdnMitmConfigService *out) {
    return serviceDispatch(s, 65000,
        .out_num_objects = 1,
        .out_objects = &out->s
    );
}

Result ldnMitmGetLogging(LdnMitmConfigService *s, u32 *enabled) {
    return serviceDispatchOut(&s->s, 65002, *enabled);
}

Result ldnMitmSetLogging(LdnMitmConfigService *s, u32 enabled) {
    return serviceDispatchIn(&s->s, 65003, enabled);
}

Result ldnMitmGetEnabled(LdnMitmConfigService *s, u32 *enabled) {
    return serviceDispatchOut(&s->s, 65004, *enabled);
}

Result ldnMitmSetEnabled(LdnMitmConfigService *s, u32 enabled) {
    return serviceDispatchIn(&s->s, 65005, enabled);
}

Result ldnMitmGetVersion(LdnMitmConfigService *s, char *version) {
    char version_s[32];
    Result rc = serviceDispatchOut(&s->s, 65001, version_s);
    if (R_SUCCEEDED(rc)) {
        strcpy(version, version_s);
    }
    return rc;
}

Result ldnMitmSaveLogToFile(LdnMitmConfigService *s) {
    return serviceDispatch(&s->s, 65000);
}

Result ldnMitmGetRelayEnabled(LdnMitmConfigService *s, u32 *enabled) {
    return serviceDispatchOut(&s->s, 65010, *enabled);
}

Result ldnMitmSetRelayEnabled(LdnMitmConfigService *s, u32 enabled) {
    return serviceDispatchIn(&s->s, 65011, enabled);
}

Result ldnMitmGetRelayServer(LdnMitmConfigService *s, char *server, size_t size) {
    memset(server, 0, size);
    return serviceDispatch(&s->s, 65012,
        .buffer_attrs = { SfBufferAttr_HipcMapAlias | SfBufferAttr_Out },
        .buffers = { { server, size } }
    );
}

Result ldnMitmSetRelayServer(LdnMitmConfigService *s, const char *server) {
    return serviceDispatch(&s->s, 65013,
        .buffer_attrs = { SfBufferAttr_HipcMapAlias | SfBufferAttr_In },
        .buffers = { { server, strlen(server) + 1 } }
    );
}

Result ldnMitmGetRelayStatus(LdnMitmConfigService *s, LdnMitmRelayStatus *status) {
    return serviceDispatchOut(&s->s, 65014, *status);
}

Result ldnMitmGetVirtualIp(LdnMitmConfigService *s, u32 *ip) {
    return serviceDispatchOut(&s->s, 65015, *ip);
}

Result ldnMitmSetVirtualIp(LdnMitmConfigService *s, u32 ip) {
    return serviceDispatchIn(&s->s, 65016, ip);
}

Result ldnMitmGetPmtu(LdnMitmConfigService *s, u32 *pmtu) {
    return serviceDispatchOut(&s->s, 65017, *pmtu);
}

Result ldnMitmSetPmtu(LdnMitmConfigService *s, u32 pmtu) {
    return serviceDispatchIn(&s->s, 65018, pmtu);
}
