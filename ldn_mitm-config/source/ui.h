#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define UI_WIDTH 80
#define UI_HEIGHT 45
#define UI_MAX_SERVERS 32
#define UI_ICON_SIZE 40
#define UI_ICON_X 1224
#define UI_ICON_Y 4

typedef enum {
    UiMessage_None,
    UiMessage_Info,
    UiMessage_Success,
    UiMessage_Warning,
    UiMessage_Error,
} UiMessageKind;

typedef enum {
    UiRelay_Waiting    = 0,
    UiRelay_Resolving  = 1,
    UiRelay_Connecting = 2,
    UiRelay_Connected  = 3,
    UiRelay_Error      = 4,
} UiRelayState;

typedef struct {
    const char *app_version;
    const char *sysmodule_version;
    bool has_icon;

    bool ldn_enabled;
    bool logging;

    bool mtu_readable;
    uint32_t mtu_error;
    int mtu_total;
    int mtu_at_1500;
    bool mtu_restart_needed;

    bool relay_supported;
    bool relay_enabled;
    const char *relay_server;
    UiRelayState relay_state;
    int relay_latency_ms;
    uint32_t relay_address;
    bool pmtu_known;
    uint32_t pmtu;
    uint32_t pmtu_default;
    bool game_traffic_available;

    const char *servers[UI_MAX_SERVERS];
    int server_count;
    int selected;
    const char *servers_path;

    const char *message;
    UiMessageKind message_kind;
} UiState;

void uiRender(const UiState *state);

#ifdef __cplusplus
}
#endif
