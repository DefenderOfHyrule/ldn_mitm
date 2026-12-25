#include "ui.h"

#include <stdio.h>
#include <string.h>

#define FG(r, g, b) "\x1b[38;2;" #r ";" #g ";" #b "m"
#define BG(r, g, b) "\x1b[48;2;" #r ";" #g ";" #b "m"
#define RESET "\x1b[0m"

#define C_TEXT    FG(227, 231, 237)
#define C_MUTED   FG(140, 150, 164)
#define C_FAINT   FG(84, 93, 107)
#define C_ACCENT  FG(140, 178, 255)
#define C_ON      FG(62, 224, 122)
#define C_OFF     FG(255, 106, 92)
#define C_WARN    FG(255, 181, 46)
#define C_DIM_LED FG(85, 96, 111)
#define BG_BAR    BG(38, 44, 54)
#define BG_SELECT BG(36, 52, 82)
#define BG_KEY    BG(70, 79, 94)

#define LED "\xFE"
#define ARROW_RIGHT "\x1A"
#define ARROW_UP "\x18"
#define ARROW_DOWN "\x19"
#define POINTER "\x10"
#define RULE_CHAR '\xC4'

#define COL_LABEL 4
#define COL_VALUE 24
#define COL_KEYS_END 78

#define ROW_HEADER 2
#define ROW_RELAY 5
#define ROW_SERVERS 20
#define ROW_LIST 23
#define ROW_LIST_END 30
#define ROW_GENERAL 32
#define ROW_MESSAGE 41
#define ROW_FOOTER 44
#define ROW_STEP 2

static void moveTo(int row, int col) {
    printf("\x1b[%d;%dH", row, col);
}

static void spaces(int count) {
    for (int i = 0; i < count; ++i) {
        putchar(' ');
    }
}

static void bar(int row, const char *background) {
    moveTo(row, 1);
    printf("%s", background);
    spaces(UI_WIDTH);
    printf(RESET);
}

static void rule(int row) {
    moveTo(row, 2);
    printf(C_FAINT);
    for (int i = 2; i < UI_WIDTH; ++i) {
        putchar(RULE_CHAR);
    }
    printf(RESET);
}

static int keyWidth(const char *key) {
    return (int)strlen(key) + 2;
}

static void key(const char *label) {
    printf(BG_KEY C_TEXT " %s " RESET, label);
}

static void keysRight(int row, const char *const *keys, int count) {
    int width = 0;
    for (int i = 0; i < count; ++i) {
        width += keyWidth(keys[i]) + (i > 0 ? 1 : 0);
    }
    moveTo(row, COL_KEYS_END - width + 1);
    for (int i = 0; i < count; ++i) {
        if (i > 0) {
            putchar(' ');
        }
        key(keys[i]);
    }
}

static void keyRight(int row, const char *label) {
    keysRight(row, &label, 1);
}

static void label(int row, const char *text) {
    moveTo(row, COL_LABEL);
    printf(C_MUTED "%s" RESET, text);
    moveTo(row, COL_VALUE);
}

static void heading(int row, const char *title, const char *note) {
    moveTo(row, 2);
    printf("\x1b[1m" C_ACCENT "%s" RESET, title);
    if (note != NULL && note[0] != '\0') {
        printf(C_MUTED "   %s" RESET, note);
    }
    rule(row + 1);
}

static void printClipped(const char *text, int max) {
    const int length = (int)strlen(text);
    if (length <= max) {
        printf("%s", text);
        return;
    }
    printf("%.*s...", max - 3, text);
}

static void onOff(bool on, const char *off_color) {
    if (on) {
        printf(C_ON LED " On" RESET);
    } else {
        printf("%s" LED " Off" RESET, off_color);
    }
}

static void printIp(uint32_t ip) {
    printf("%u.%u.%u.%u", (unsigned)(ip >> 24) & 0xFF, (unsigned)(ip >> 16) & 0xFF, (unsigned)(ip >> 8) & 0xFF,
           (unsigned)ip & 0xFF);
}

static void renderHeader(const UiState *s) {
    bar(ROW_HEADER - 1, BG_BAR);
    bar(ROW_HEADER, BG_BAR);
    bar(ROW_HEADER + 1, BG_BAR);
    moveTo(ROW_HEADER, 3);
    printf(BG_BAR "\x1b[1m" C_TEXT "ldn_mitm-config" RESET);
    char right[96];
    snprintf(right, sizeof(right), "app %s   ldn_mitm %s", s->app_version, s->sysmodule_version);
    moveTo(ROW_HEADER, UI_WIDTH - (int)strlen(right) - (s->has_icon ? 4 : 1));
    printf(BG_BAR C_MUTED "%s" RESET, right);
}

static void renderConnection(const UiState *s) {
    switch (s->relay_state) {
        case UiRelay_Connected:
            printf(C_ON LED " Connected" RESET);
            if (s->relay_latency_ms >= 0) {
                printf(C_TEXT ", %d ms" RESET, s->relay_latency_ms);
            }
            break;
        case UiRelay_Resolving:
            printf(C_WARN LED " Looking up the server" RESET);
            break;
        case UiRelay_Connecting:
            printf(C_WARN LED " Connecting" RESET);
            break;
        case UiRelay_Error:
            printf(C_OFF LED " Can't reach the server" RESET C_MUTED ", retrying" RESET);
            break;
        default:
            printf(C_DIM_LED LED RESET C_MUTED " Waiting for a game" RESET);
            break;
    }
}

static void renderRelay(const UiState *s) {
    heading(ROW_RELAY, "Relay mode", "on-console packet forwarding to a lan-play server");
    int row = ROW_RELAY + 3;

    if (!s->relay_supported) {
        moveTo(row, COL_LABEL);
        printf(C_MUTED "Not available: this needs the libnx build of ldn_mitm." RESET);
        return;
    }

    label(row, "Relay mode");
    onOff(s->relay_enabled, C_DIM_LED);
    keyRight(row, "R");
    row += ROW_STEP;

    label(row, "Server");
    if (s->relay_server != NULL && s->relay_server[0] != '\0') {
        printf(C_TEXT);
        printClipped(s->relay_server, COL_KEYS_END - COL_VALUE);
        printf(RESET);
    } else {
        printf(C_MUTED "None yet: choose one below and press A" RESET);
    }
    row += ROW_STEP;

    label(row, "Connection");
    if (s->relay_enabled) {
        renderConnection(s);
    } else {
        printf(C_MUTED "Off" RESET);
    }
    row += ROW_STEP;

    label(row, "Your address");
    if (s->relay_address != 0) {
        printf(C_TEXT);
        printIp(s->relay_address);
        printf(RESET);
    } else {
        printf(C_MUTED "-" RESET);
    }
    row += ROW_STEP;

    label(row, "Packet size");
    if (s->pmtu_known) {
        if (s->pmtu == 0) {
            printf(C_TEXT "Never split" RESET);
        } else {
            printf(C_TEXT "%u" RESET, (unsigned)s->pmtu);
            if (s->pmtu == s->pmtu_default) {
                printf(C_MUTED " (default)" RESET);
            }
        }
    } else {
        printf(C_MUTED "-" RESET);
    }
    {
        static const char *const keys[] = {"ZL", "ZR", "RS"};
        keysRight(row, keys, 3);
    }
    row += 2;

    moveTo(row, COL_LABEL);
    if (!s->game_traffic_available) {
        printf(C_OFF "Game traffic can't use the relay: another sysmodule intercepts bsd:u." RESET);
    } else {
        printf(C_MUTED "Change these before starting the game. RS: type a packet size." RESET);
    }
}

static void renderServers(const UiState *s) {
    if (!s->relay_supported) {
        return;
    }
    heading(ROW_SERVERS, "Servers", NULL);
    if (s->servers_path != NULL) {
        const int length = (int)strlen(s->servers_path);
        moveTo(ROW_SERVERS, COL_KEYS_END - length + 1);
        printf(C_FAINT "%s" RESET, s->servers_path);
    }

    if (s->server_count == 0) {
        moveTo(ROW_LIST, COL_LABEL);
        printf(C_MUTED "No servers yet. Press " RESET);
        key("L");
        printf(C_MUTED " to add one, for example lanplay.example.com:11451." RESET);
        return;
    }

    const int visible = ROW_LIST_END - ROW_LIST + 1;
    int first = 0;
    if (s->server_count > visible) {
        first = s->selected - visible / 2;
        if (first < 0) {
            first = 0;
        }
        if (first > s->server_count - visible) {
            first = s->server_count - visible;
        }
    }

    for (int i = first; i < s->server_count && i < first + visible; ++i) {
        const int row = ROW_LIST + (i - first);
        const bool selected = i == s->selected;
        const bool in_use = s->relay_server != NULL && strcmp(s->servers[i], s->relay_server) == 0;
        const char *background = selected ? BG_SELECT : "";
        if (selected) {
            bar(row, BG_SELECT);
        }
        moveTo(row, 2);
        printf("%s%s", background, selected ? C_ACCENT POINTER : " ");
        moveTo(row, COL_LABEL);
        printf("%s%s", background, selected ? "\x1b[1m" C_TEXT : C_TEXT);
        printClipped(s->servers[i], 56);
        printf(RESET);
        if (in_use) {
            moveTo(row, COL_KEYS_END - 7);
            printf("%s" C_ON LED "%s in use" RESET, background, background);
        }
    }

    if (first > 0) {
        moveTo(ROW_LIST, UI_WIDTH - 1);
        printf(C_MUTED ARROW_UP RESET);
    }
    if (first + visible < s->server_count) {
        moveTo(ROW_LIST_END, UI_WIDTH - 1);
        printf(C_MUTED ARROW_DOWN RESET);
    }
}

static void renderGeneral(const UiState *s) {
    heading(ROW_GENERAL, "General", NULL);
    int row = ROW_GENERAL + 3;

    label(row, "ldn_mitm");
    onOff(s->ldn_enabled, C_OFF);
    keyRight(row, "Y");
    row += ROW_STEP;

    label(row, "Logging");
    onOff(s->logging, C_DIM_LED);
    printf(C_FAINT "   sd:/ldn_mitm.log" RESET);
    keyRight(row, "X");
    row += ROW_STEP;

    label(row, "Wi-Fi MTU 1500");
    if (!s->mtu_readable) {
        printf(C_OFF "Can't read the network settings (0x%x)" RESET, (unsigned)s->mtu_error);
    } else if (s->mtu_total == 0) {
        printf(C_MUTED "No saved networks" RESET);
    } else {
        if (s->mtu_at_1500 == s->mtu_total) {
            printf(C_ON LED " On" RESET);
        } else if (s->mtu_at_1500 == 0) {
            printf(C_DIM_LED LED " Off" RESET);
        } else {
            printf(C_WARN LED " Partly" RESET);
        }
        if (s->mtu_restart_needed) {
            printf(C_WARN "   Restart the console to apply" RESET);
        } else {
            printf(C_FAINT "   %d of %d saved networks" RESET, s->mtu_at_1500, s->mtu_total);
        }
        keyRight(row, ARROW_RIGHT);
    }
}

static void renderMessage(const UiState *s) {
    if (s->message == NULL || s->message[0] == '\0' || s->message_kind == UiMessage_None) {
        return;
    }
    const char *color = C_TEXT;
    switch (s->message_kind) {
        case UiMessage_Success: color = C_ON; break;
        case UiMessage_Warning: color = C_WARN; break;
        case UiMessage_Error:   color = C_OFF; break;
        default: break;
    }
    moveTo(ROW_MESSAGE, 3);
    printf("%s", color);
    printClipped(s->message, UI_WIDTH - 4);
    printf(RESET);
}

static void footerItem(const char *key_label, const char *text) {
    printf(BG_BAR " ");
    key(key_label);
    printf(BG_BAR C_MUTED " %s " RESET, text);
}

static void renderFooter(const UiState *s) {
    bar(ROW_FOOTER - 1, BG_BAR);
    bar(ROW_FOOTER, BG_BAR);
    bar(ROW_FOOTER + 1, BG_BAR);
    moveTo(ROW_FOOTER, 2);
    if (s->relay_supported) {
        footerItem(ARROW_UP ARROW_DOWN, "Choose");
        footerItem("A", "Use");
        footerItem("L", "Add");
        footerItem("-", "Remove");
    }
    moveTo(ROW_FOOTER, UI_WIDTH - 10);
    footerItem("+", "Exit");
}

void uiRender(const UiState *s) {
    printf(RESET "\x1b[2J");
    renderHeader(s);
    renderRelay(s);
    renderServers(s);
    renderGeneral(s);
    renderMessage(s);
    renderFooter(s);
    moveTo(UI_HEIGHT, 1);
}
