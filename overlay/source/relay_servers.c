#include "relay_servers.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

static void trim(char *s) {
    size_t n = strlen(s);
    while (n > 0 && isspace((unsigned char)s[n - 1])) {
        s[--n] = '\0';
    }
    size_t start = 0;
    while (s[start] != '\0' && isspace((unsigned char)s[start])) {
        ++start;
    }
    if (start != 0) {
        memmove(s, s + start, n - start + 1);
    }
}

bool relayServerIsValid(const char *name) {
    if (name == NULL || name[0] == '\0' || strlen(name) >= RELAY_SERVER_NAME_MAX) {
        return false;
    }
    const char *colon = strrchr(name, ':');
    size_t host_len = colon != NULL ? (size_t)(colon - name) : strlen(name);
    if (host_len == 0) {
        return false;
    }
    for (size_t i = 0; i < host_len; ++i) {
        const unsigned char c = (unsigned char)name[i];
        if (!(isalnum(c) || c == '.' || c == '-' || c == '_')) {
            return false;
        }
    }
    if (colon != NULL) {
        const char *p = colon + 1;
        if (*p == '\0') {
            return false;
        }
        long port = 0;
        for (; *p != '\0'; ++p) {
            if (!isdigit((unsigned char)*p)) {
                return false;
            }
            port = port * 10 + (*p - '0');
            if (port > 65535) {
                return false;
            }
        }
        if (port == 0) {
            return false;
        }
    }
    return true;
}

void relayServersLoad(RelayServerList *list) {
    memset(list, 0, sizeof(*list));
    FILE *f = fopen(RELAY_SERVERS_PATH, "r");
    if (f == NULL) {
        return;
    }
    char line[256];
    while (fgets(line, sizeof(line), f) != NULL) {
        char *hash = strchr(line, '#');
        if (hash != NULL) {
            *hash = '\0';
        }
        trim(line);
        if (relayServerIsValid(line)) {
            relayServersAdd(list, line);
        }
    }
    fclose(f);
}

bool relayServersSave(const RelayServerList *list) {
    mkdir("sdmc:/config", 0777);
    mkdir("sdmc:/config/ldn_mitm", 0777);
    FILE *f = fopen(RELAY_SERVERS_PATH, "w");
    if (f == NULL) {
        return false;
    }
    fputs("# lan-play relay servers for ldn_mitm's relay mode, one host[:port] per line\n", f);
    for (int i = 0; i < list->count; ++i) {
        fprintf(f, "%s\n", list->names[i]);
    }
    fclose(f);
    return true;
}

bool relayServersAdd(RelayServerList *list, const char *name) {
    char tmp[RELAY_SERVER_NAME_MAX];
    if (name == NULL || strlen(name) >= sizeof(tmp)) {
        return false;
    }
    strcpy(tmp, name);
    trim(tmp);
    if (!relayServerIsValid(tmp) || list->count >= RELAY_SERVERS_MAX) {
        return false;
    }
    for (int i = 0; i < list->count; ++i) {
        if (strcmp(list->names[i], tmp) == 0) {
            return false;
        }
    }
    strcpy(list->names[list->count++], tmp);
    return true;
}

void relayServersRemove(RelayServerList *list, int index) {
    if (index < 0 || index >= list->count) {
        return;
    }
    for (int i = index; i + 1 < list->count; ++i) {
        strcpy(list->names[i], list->names[i + 1]);
    }
    --list->count;
    memset(list->names[list->count], 0, RELAY_SERVER_NAME_MAX);
}
