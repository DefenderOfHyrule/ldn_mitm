#include <stdio.h>
#include <stdlib.h>
#include <switch.h>
#include <string.h>
#include "ldn.h"
#include "icon.h"
#include "relay_servers.h"
#include "wifi_mtu.h"
#include "ui.h"
#include <stdarg.h>

#define MODULEID 0x233
static Service g_ldnSrv;
static LdnMitmConfigService g_ldnConfig;

static bool g_relaySupported;
static WifiMtuStatus g_mtu;
static Result g_mtuRc;
static bool g_mtuRestartNeeded;
static RelayServerList g_servers;
static int g_selected;
static PrintConsole *g_console;
static char g_message[160];
static UiMessageKind g_messageKind = UiMessage_None;

Result saveLogToFile() {
    Result rc = 0;
    rc = ldnMitmSaveLogToFile(&g_ldnConfig);
    if (R_FAILED(rc)) {
        return rc;
    }

    return rc;
}

void cleanup() {
    serviceClose(&g_ldnSrv);
    serviceClose(&g_ldnConfig.s);
}

void die(const char *reason) {

    printf("\x1b[0m\x1b[2J\x1b[3;3Hfatal: %s\n\n  Press any button to exit.", reason);
    padConfigureInput(8, HidNpadStyleSet_NpadStandard);

    PadState pad;
    padInitializeAny(&pad);

    while(appletMainLoop()) {
        padUpdate(&pad);
        u64 kDown = padGetButtonsDown(&pad);
        if (kDown) {
            break;
        }
        consoleUpdate(NULL);
    }
    consoleExit(NULL);
    cleanup();
    exit(1);
}

static void say(UiMessageKind kind, const char *format, ...) {
    va_list args;
    va_start(args, format);
    vsnprintf(g_message, sizeof(g_message), format, args);
    va_end(args);
    g_messageKind = kind;
}

static void clearMessage() {
    g_message[0] = '\0';
    g_messageKind = UiMessage_None;
}

void reprint() {
    static char version[32];
    static char server[RELAY_SERVER_NAME_MAX];
    UiState state;
    memset(&state, 0, sizeof(state));

    if (R_FAILED(ldnMitmGetVersion(&g_ldnConfig, version))) {
        strcpy(version, "unknown");
    }
    state.app_version = VERSION_STRING;
    state.sysmodule_version = version;
    state.has_icon = iconIsLoaded();

    u32 value = 0;
    if (R_FAILED(ldnMitmGetEnabled(&g_ldnConfig, &value))) {
        die("failed to get enabled status");
    }
    state.ldn_enabled = value != 0;
    if (R_FAILED(ldnMitmGetLogging(&g_ldnConfig, &value))) {
        die("failed to get logging status");
    }
    state.logging = value != 0;

    state.mtu_readable = R_SUCCEEDED(g_mtuRc);
    state.mtu_error = g_mtuRc;
    state.mtu_total = g_mtu.total;
    state.mtu_at_1500 = g_mtu.at_compat;
    state.mtu_restart_needed = g_mtuRestartNeeded;

    state.relay_supported = g_relaySupported;
    if (g_relaySupported) {
        u32 enabled = 0;
        LdnMitmRelayStatus status;
        memset(&status, 0, sizeof(status));
        server[0] = '\0';
        ldnMitmGetRelayEnabled(&g_ldnConfig, &enabled);
        ldnMitmGetRelayServer(&g_ldnConfig, server, sizeof(server));
        ldnMitmGetRelayStatus(&g_ldnConfig, &status);
        state.relay_enabled = enabled != 0;
        state.relay_server = server;
        state.relay_state = (UiRelayState)status.state;
        state.relay_latency_ms = status.latency_ms;
        state.relay_address = status.virtual_ip;
        state.game_traffic_available = status.bsd_mitm != 0;
        u32 pmtu = LDN_MITM_PMTU_DEFAULT;
        state.pmtu_known = R_SUCCEEDED(ldnMitmGetPmtu(&g_ldnConfig, &pmtu));
        state.pmtu = pmtu;
        state.pmtu_default = LDN_MITM_PMTU_DEFAULT;
        for (int i = 0; i < g_servers.count && i < UI_MAX_SERVERS; ++i) {
            state.servers[i] = g_servers.names[i];
        }
        state.server_count = g_servers.count < UI_MAX_SERVERS ? g_servers.count : UI_MAX_SERVERS;
        state.selected = g_selected;
        state.servers_path = "sd:/config/ldn_mitm/servers.txt";
    }

    state.message = g_message;
    state.message_kind = g_messageKind;
    uiRender(&state);
    iconDraw(g_console, UI_ICON_X, UI_ICON_Y);
}

void toggleLogging() {
    u32 enabled;
    Result rc = ldnMitmGetLogging(&g_ldnConfig, &enabled);
    if (R_FAILED(rc)) {
        die("failed to get logging status");
    }
    rc = ldnMitmSetLogging(&g_ldnConfig, !enabled);
    if (R_FAILED(rc)) {
        die("failed to set logging status");
    }
}

void toggleEnabled() {
    u32 enabled;
    Result rc = ldnMitmGetEnabled(&g_ldnConfig, &enabled);
    if (R_FAILED(rc)) {
        die("failed to get enabled status");
    }
    rc = ldnMitmSetEnabled(&g_ldnConfig, !enabled);
    if (R_FAILED(rc)) {
        die("failed to set enabled status");
    }
}

static void toggleRelay() {
    u32 enabled = 0;
    if (R_FAILED(ldnMitmGetRelayEnabled(&g_ldnConfig, &enabled))) {
        return;
    }
    if (!enabled) {
        char server[RELAY_SERVER_NAME_MAX] = {0};
        ldnMitmGetRelayServer(&g_ldnConfig, server, sizeof(server));
        if (server[0] == '\0') {
            say(UiMessage_Warning, "Pick a server first: choose one in the list and press A.");
            return;
        }
    }
    if (R_FAILED(ldnMitmSetRelayEnabled(&g_ldnConfig, !enabled))) {
        say(UiMessage_Error, "Could not change relay mode.");
        return;
    }
    say(UiMessage_Success, "Relay mode %s. Start the game now, or restart it if it is running.", enabled ? "off" : "on");
}

static void useSelectedServer() {
    if (g_selected < 0 || g_selected >= g_servers.count) {
        return;
    }
    Result rc = ldnMitmSetRelayServer(&g_ldnConfig, g_servers.names[g_selected]);
    if (R_FAILED(rc)) {
        say(UiMessage_Error, "ldn_mitm rejected this server (0x%x).", rc);
    } else {
        say(UiMessage_Success, "Using %s.", g_servers.names[g_selected]);
    }
}

static void addServer() {
    SwkbdConfig kbd;
    if (R_FAILED(swkbdCreate(&kbd, 0))) {
        say(UiMessage_Error, "The keyboard is not available here.");
        return;
    }
    swkbdConfigMakePresetDefault(&kbd);
    swkbdConfigSetHeaderText(&kbd, "lan-play server");
    swkbdConfigSetGuideText(&kbd, "host or host:port (port 11451 if omitted)");
    swkbdConfigSetStringLenMax(&kbd, RELAY_SERVER_NAME_MAX - 1);
    char text[RELAY_SERVER_NAME_MAX] = {0};
    Result rc = swkbdShow(&kbd, text, sizeof(text));
    swkbdClose(&kbd);
    if (R_FAILED(rc) || text[0] == '\0') {
        return;
    }
    if (!relayServerIsValid(text)) {
        say(UiMessage_Error, "\"%s\" is not a valid address. Use host or host:port.", text);
        return;
    }
    if (!relayServersAdd(&g_servers, text)) {
        say(UiMessage_Warning, "That server is already listed, or the list is full.");
        return;
    }
    g_selected = g_servers.count - 1;
    if (!relayServersSave(&g_servers)) {
        say(UiMessage_Error, "Could not write " RELAY_SERVERS_PATH ".");
        return;
    }
    char current[RELAY_SERVER_NAME_MAX] = {0};
    ldnMitmGetRelayServer(&g_ldnConfig, current, sizeof(current));
    if (current[0] == '\0') {
        useSelectedServer();
    } else {
        say(UiMessage_Success, "Added %s. Press A to use it.", text);
    }
}

static void removeServer() {
    if (g_selected < 0 || g_selected >= g_servers.count) {
        return;
    }
    relayServersRemove(&g_servers, g_selected);
    if (g_selected >= g_servers.count) {
        g_selected = g_servers.count - 1;
    }
    if (g_selected < 0) {
        g_selected = 0;
    }
    relayServersSave(&g_servers);
    say(UiMessage_Info, "Server removed.");
}

static void setPmtu(u32 pmtu) {
    Result rc = ldnMitmSetPmtu(&g_ldnConfig, pmtu);
    if (R_FAILED(rc)) {
        say(UiMessage_Error, "Could not set the packet size (0x%x).", rc);
    } else if (pmtu == 0) {
        say(UiMessage_Success, "Packets are no longer split. This applies at once.");
    } else {
        say(UiMessage_Success, "Packets over %u bytes are now split. This applies at once.", (unsigned)pmtu);
    }
}

static void stepPmtu(int direction) {
    static const u32 presets[] = LDN_MITM_PMTU_PRESETS;
    u32 current = LDN_MITM_PMTU_DEFAULT;
    if (R_FAILED(ldnMitmGetPmtu(&g_ldnConfig, &current))) {
        return;
    }
    if (direction > 0) {
        for (int i = 0; i < LDN_MITM_PMTU_PRESET_COUNT; ++i) {
            if (presets[i] > current) {
                setPmtu(presets[i]);
                return;
            }
        }
    } else {
        for (int i = LDN_MITM_PMTU_PRESET_COUNT - 1; i >= 0; --i) {
            if (presets[i] < current) {
                setPmtu(presets[i]);
                return;
            }
        }
    }
}

static void typePmtu() {
    SwkbdConfig kbd;
    if (R_FAILED(swkbdCreate(&kbd, 0))) {
        say(UiMessage_Error, "The keyboard is not available here.");
        return;
    }
    swkbdConfigMakePresetDefault(&kbd);
    swkbdConfigSetType(&kbd, SwkbdType_NumPad);
    swkbdConfigSetHeaderText(&kbd, "Packet size (pmtu)");
    swkbdConfigSetGuideText(&kbd, "500 to 1500, or 0 to never split packets");
    swkbdConfigSetStringLenMax(&kbd, 4);
    char text[8] = {0};
    Result rc = swkbdShow(&kbd, text, sizeof(text));
    swkbdClose(&kbd);
    if (R_FAILED(rc) || text[0] == '\0') {
        return;
    }
    char *end = NULL;
    long value = strtol(text, &end, 10);
    if (end == text || *end != '\0' || (value != 0 && (value < LDN_MITM_PMTU_MIN || value > LDN_MITM_PMTU_MAX))) {
        say(UiMessage_Error, "\"%s\" is not a packet size. Use %d to %d, or 0.", text, LDN_MITM_PMTU_MIN, LDN_MITM_PMTU_MAX);
        return;
    }
    setPmtu((u32)value);
}

static void refreshWifiMtu() {
    g_mtuRc = wifiMtuGetStatus(&g_mtu);
}

static void toggleWifiMtu() {
    if (R_FAILED(g_mtuRc) || g_mtu.total == 0) {
        return;
    }
    const bool enable = !wifiMtuStatusIsOn(&g_mtu);
    int changed = 0;
    Result rc = wifiMtuSetCompat(enable, &changed);
    refreshWifiMtu();
    if (R_FAILED(rc)) {
        say(UiMessage_Error, "Could not change the network settings (0x%x). Nothing was changed.", rc);
        return;
    }
    if (changed > 0) {
        g_mtuRestartNeeded = true;
        say(UiMessage_Success, "%d network(s) changed. Restart the console before editing network settings.", changed);
    } else {
        say(UiMessage_Info, "Nothing to change.");
    }
}

void getLdnMitmConfig() {
    Result rc = ldnMitmGetConfig(&g_ldnConfig);
    if (R_SUCCEEDED(rc)) {
        return;
    }

    Result namedRc = rc;
    rc = smGetService(&g_ldnSrv, "ldn:u");
    if (R_FAILED(rc)) {
        die("failed to get service ldn:u");
    }
    rc = ldnMitmGetConfigFromService(&g_ldnSrv, &g_ldnConfig);
    if (R_SUCCEEDED(rc)) {
        return;
    }

    printf("error code: 0x%x, 0x%x\n", rc, namedRc);
    die("ldn_mitm is not loaded");
}

int main(int argc, char* argv[]) {
    g_console = consoleInit(NULL);
    if (argc > 0) {
        iconLoad(argv[0], UI_ICON_SIZE);
    }

    getLdnMitmConfig();
    {
        u32 relay = 0;
        g_relaySupported = R_SUCCEEDED(ldnMitmGetRelayEnabled(&g_ldnConfig, &relay));
    }
    refreshWifiMtu();
    if (g_relaySupported) {
        relayServersLoad(&g_servers);
        char current[RELAY_SERVER_NAME_MAX] = {0};
        ldnMitmGetRelayServer(&g_ldnConfig, current, sizeof(current));
        for (int i = 0; i < g_servers.count; ++i) {
            if (strcmp(g_servers.names[i], current) == 0) {
                g_selected = i;
            }
        }
        if (current[0] != '\0' && relayServersAdd(&g_servers, current)) {
            g_selected = g_servers.count - 1;
        }
    }
    padConfigureInput(8, HidNpadStyleSet_NpadStandard);

    PadState pad;
    padInitializeAny(&pad);

    u32 kDownOld = 0;
    u32 frames = 0;

    reprint();
    while(appletMainLoop()) {
        padUpdate(&pad);
        u64 kDown = padGetButtonsDown(&pad);

        if (kDown & HidNpadButton_Plus) {
            break;
        }
        if(kDown != kDownOld)
        {
            bool redraw = false;
            if (kDown & HidNpadButton_StickL) {
                Result rc = saveLogToFile();
                if (R_SUCCEEDED(rc)) {
                    say(UiMessage_Success, "Log saved.");
                } else {
                    say(UiMessage_Error, "Could not save the log (0x%x).", rc);
                }
                redraw = true;
            }

            if (kDown & HidNpadButton_X) {
                toggleLogging();
                redraw = true;
            }

            if (kDown & HidNpadButton_Y) {
                toggleEnabled();
                redraw = true;
            }

            if (kDown & HidNpadButton_Right) {
                clearMessage();
                toggleWifiMtu();
                redraw = true;
            }

            if (g_relaySupported && kDown) {
                if (kDown & (HidNpadButton_R | HidNpadButton_A | HidNpadButton_L | HidNpadButton_Minus |
                             HidNpadButton_AnyUp | HidNpadButton_AnyDown |
                             HidNpadButton_ZL | HidNpadButton_ZR | HidNpadButton_StickR)) {
                    clearMessage();
                }
                if (kDown & HidNpadButton_R) {
                    toggleRelay();
                }
                if (kDown & HidNpadButton_AnyUp) {
                    if (g_selected > 0) {
                        --g_selected;
                    }
                }
                if (kDown & HidNpadButton_AnyDown) {
                    if (g_selected + 1 < g_servers.count) {
                        ++g_selected;
                    }
                }
                if (kDown & HidNpadButton_A) {
                    useSelectedServer();
                }
                if (kDown & HidNpadButton_L) {
                    addServer();
                }
                if (kDown & HidNpadButton_Minus) {
                    removeServer();
                }
                if (kDown & HidNpadButton_ZR) {
                    stepPmtu(+1);
                }
                if (kDown & HidNpadButton_ZL) {
                    stepPmtu(-1);
                }
                if (kDown & HidNpadButton_StickR) {
                    typePmtu();
                }
                redraw = true;
            }

            if (redraw) {
                reprint();
            }
        }

        kDownOld = kDown;

        if (g_relaySupported && ++frames % 60 == 0) {
            reprint();
        }

        consoleUpdate(NULL);
    }

    consoleExit(NULL);
    cleanup();
    return 0;
}
