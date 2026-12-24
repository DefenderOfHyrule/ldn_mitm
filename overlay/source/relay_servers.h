#pragma once

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define RELAY_SERVERS_MAX      32
#define RELAY_SERVER_NAME_MAX  128
#define RELAY_SERVERS_PATH     "sdmc:/config/ldn_mitm/servers.txt"

typedef struct {
    int count;
    char names[RELAY_SERVERS_MAX][RELAY_SERVER_NAME_MAX];
} RelayServerList;

void relayServersLoad(RelayServerList *list);
bool relayServersSave(const RelayServerList *list);
bool relayServersAdd(RelayServerList *list, const char *name);
void relayServersRemove(RelayServerList *list, int index);
bool relayServerIsValid(const char *name);

#ifdef __cplusplus
}
#endif
