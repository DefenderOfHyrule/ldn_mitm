#pragma once

#include <switch.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

#define WIFI_MTU_COMPAT       1500
#define WIFI_MTU_DEFAULT      1400
#define WIFI_MTU_MAX_NETWORKS 0x200
#define WIFI_MTU_BACKUP_PATH  "sdmc:/config/ldn_mitm/mtu_backup.txt"

typedef struct {
    int total;
    int at_compat;
} WifiMtuStatus;

static inline bool wifiMtuStatusIsOn(const WifiMtuStatus *s) {
    return s->total > 0 && s->at_compat == s->total;
}

Result wifiMtuGetStatus(WifiMtuStatus *out);

Result wifiMtuSetCompat(bool enable, int *changed);

void wifiMtuSetBackupPath(const char *path);

#ifdef __cplusplus
}
#endif
