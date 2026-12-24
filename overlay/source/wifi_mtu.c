#include "wifi_mtu.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define WIFI_MTU_MODULE 0x1F5
#define RESULT_NO_MEMORY    MAKERESULT(WIFI_MTU_MODULE, 1)
#define RESULT_TOO_MANY     MAKERESULT(WIFI_MTU_MODULE, 2)
#define RESULT_BACKUP_WRITE MAKERESULT(WIFI_MTU_MODULE, 3)
#define RESULT_VERIFY       MAKERESULT(WIFI_MTU_MODULE, 4)

static char g_backup_path[256] = WIFI_MTU_BACKUP_PATH;

void wifiMtuSetBackupPath(const char *path) {
    snprintf(g_backup_path, sizeof(g_backup_path), "%s", path);
}

typedef struct {
    Uuid uuid;
    u16  mtu;
} BackupEntry;

typedef struct {
    int count;
    BackupEntry entries[WIFI_MTU_MAX_NETWORKS];
} Backup;

static void uuidToHex(const Uuid *u, char out[33]) {
    for (int i = 0; i < 16; ++i) {
        snprintf(out + i * 2, 3, "%02x", u->uuid[i]);
    }
}

static bool hexToUuid(const char *hex, Uuid *u) {
    for (int i = 0; i < 16; ++i) {
        unsigned v;
        if (sscanf(hex + i * 2, "%2x", &v) != 1) {
            return false;
        }
        u->uuid[i] = (u8)v;
    }
    return true;
}

static const BackupEntry *backupFind(const Backup *b, const Uuid *u) {
    for (int i = 0; i < b->count; ++i) {
        if (memcmp(&b->entries[i].uuid, u, sizeof(*u)) == 0) {
            return &b->entries[i];
        }
    }
    return NULL;
}

static bool backupLoad(Backup *b) {
    b->count = 0;
    FILE *f = fopen(g_backup_path, "r");
    if (f == NULL) {
        return false;
    }
    char line[128];
    while (fgets(line, sizeof(line), f) != NULL && b->count < WIFI_MTU_MAX_NETWORKS) {
        char hex[33] = {0};
        unsigned mtu = 0;
        if (line[0] == '#' || sscanf(line, "%32s %u", hex, &mtu) != 2 || strlen(hex) != 32) {
            continue;
        }
        BackupEntry *e = &b->entries[b->count];
        if (hexToUuid(hex, &e->uuid) && mtu <= 0xFFFF) {
            e->mtu = (u16)mtu;
            ++b->count;
        }
    }
    fclose(f);
    return true;
}

static bool backupSave(const Backup *b) {
    mkdir("sdmc:/config", 0777);
    mkdir("sdmc:/config/ldn_mitm", 0777);
    FILE *f = fopen(g_backup_path, "w");
    if (f == NULL) {
        return false;
    }
    bool ok = fprintf(f, "# MTU of each saved network before \"Wi-Fi MTU 1500\" was turned on (ldn_mitm config app/overlay)\n") > 0;
    for (int i = 0; i < b->count && ok; ++i) {
        char hex[33];
        uuidToHex(&b->entries[i].uuid, hex);
        ok = fprintf(f, "%s %u\n", hex, (unsigned)b->entries[i].mtu) > 0;
    }
    ok = (fclose(f) == 0) && ok;
    return ok;
}

static Result readNetworks(SetSysNetworkSettings **list, s32 *count) {
    *list = NULL;
    *count = 0;
    SetSysNetworkSettings *buf = (SetSysNetworkSettings *)calloc(WIFI_MTU_MAX_NETWORKS, sizeof(*buf));
    if (buf == NULL) {
        return RESULT_NO_MEMORY;
    }
    s32 n = 0;
    Result rc = setsysGetNetworkSettings(&n, buf, WIFI_MTU_MAX_NETWORKS);
    if (R_FAILED(rc)) {
        free(buf);
        return rc;
    }
    if (n < 0 || n >= WIFI_MTU_MAX_NETWORKS) {
        free(buf);
        return RESULT_TOO_MANY;
    }
    *list = buf;
    *count = n;
    return 0;
}

Result wifiMtuGetStatus(WifiMtuStatus *out) {
    out->total = 0;
    out->at_compat = 0;
    Result rc = setsysInitialize();
    if (R_FAILED(rc)) {
        return rc;
    }
    SetSysNetworkSettings *list;
    s32 n;
    rc = readNetworks(&list, &n);
    if (R_SUCCEEDED(rc)) {
        out->total = n;
        for (s32 i = 0; i < n; ++i) {
            if (list[i].mtu == WIFI_MTU_COMPAT) {
                ++out->at_compat;
            }
        }
        free(list);
    }
    setsysExit();
    return rc;
}

Result wifiMtuSetCompat(bool enable, int *changed) {
    *changed = 0;
    Backup *backup = (Backup *)calloc(1, sizeof(Backup));
    if (backup == NULL) {
        return RESULT_NO_MEMORY;
    }
    Result rc = setsysInitialize();
    if (R_FAILED(rc)) {
        free(backup);
        return rc;
    }

    SetSysNetworkSettings *list = NULL;
    s32 n = 0;
    rc = readNetworks(&list, &n);
    const bool haveBackup = backupLoad(backup);
    int count = 0;

    if (R_SUCCEEDED(rc) && enable) {
        for (s32 i = 0; i < n; ++i) {
            if (backupFind(backup, &list[i].uuid) == NULL && backup->count < WIFI_MTU_MAX_NETWORKS) {
                backup->entries[backup->count].uuid = list[i].uuid;
                backup->entries[backup->count].mtu = list[i].mtu;
                ++backup->count;
            }
            if (list[i].mtu != WIFI_MTU_COMPAT) {
                ++count;
            }
        }
        if (n > 0 && !backupSave(backup) && count > 0) {
            rc = RESULT_BACKUP_WRITE;
        }
        for (s32 i = 0; R_SUCCEEDED(rc) && i < n; ++i) {
            list[i].mtu = WIFI_MTU_COMPAT;
        }
    } else if (R_SUCCEEDED(rc)) {
        for (s32 i = 0; i < n; ++i) {
            const BackupEntry *e = backupFind(backup, &list[i].uuid);
            u16 mtu = list[i].mtu;
            if (e != NULL) {
                mtu = e->mtu;
            } else if (!haveBackup && mtu == WIFI_MTU_COMPAT) {
                mtu = WIFI_MTU_DEFAULT;
            }
            if (mtu != list[i].mtu) {
                list[i].mtu = mtu;
                ++count;
            }
        }
    }

    if (R_SUCCEEDED(rc) && count > 0) {
        rc = setsysSetNetworkSettings(list, n);
        if (R_SUCCEEDED(rc)) {
            SetSysNetworkSettings *check = NULL;
            s32 m = 0;
            Result vrc = readNetworks(&check, &m);
            if (R_FAILED(vrc) || m != n) {
                rc = R_FAILED(vrc) ? vrc : RESULT_VERIFY;
            } else {
                for (s32 i = 0; i < n; ++i) {
                    if (memcmp(&check[i].uuid, &list[i].uuid, sizeof(Uuid)) != 0 || check[i].mtu != list[i].mtu) {
                        rc = RESULT_VERIFY;
                        break;
                    }
                }
            }
            free(check);
        }
        if (R_SUCCEEDED(rc)) {
            *changed = count;
        }
    }
    if (R_SUCCEEDED(rc) && !enable) {
        remove(g_backup_path);
    }

    free(list);
    setsysExit();
    free(backup);
    return rc;
}
