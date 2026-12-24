#define TESLA_INIT_IMPL // If you have more than one file using the tesla header, only define this in the main one
#include <tesla.hpp>    // The Tesla Header
#include "ldn.h"
#include "relay_servers.h"
#include "wifi_mtu.h"

enum class State {
    Uninit,
    Error,
    Loaded,
};

Service g_ldnSrv;
LdnMitmConfigService g_ldnConfig;
State g_state;
char g_version[32];
bool g_relaySupported;

class EnabledToggleListItem : public tsl::elm::ToggleListItem {
public:
    EnabledToggleListItem() : ToggleListItem("Enabled", false) {
        u32 enabled;
        Result rc;

        rc = ldnMitmGetEnabled(&g_ldnConfig, &enabled);
        if (R_FAILED(rc)) {
            g_state = State::Error;
        }

        this->setState(enabled);

        this->setStateChangedListener([](bool enabled) {
            Result rc = ldnMitmSetEnabled(&g_ldnConfig, enabled);
            if (R_FAILED(rc)) {
                g_state = State::Error;
            }
        });
    }
};

class LoggingToggleListItem : public tsl::elm::ToggleListItem {
public:
    LoggingToggleListItem() : ToggleListItem("Logging", false) {
        u32 enabled;
        Result rc;

        rc = ldnMitmGetLogging(&g_ldnConfig, &enabled);
        if (R_FAILED(rc)) {
            g_state = State::Error;
        }

        this->setState(enabled);

        this->setStateChangedListener([](bool enabled) {
            Result rc = ldnMitmSetLogging(&g_ldnConfig, enabled);
            if (R_FAILED(rc)) {
                g_state = State::Error;
            }
        });
    }
};

static std::string CurrentServer() {
    char server[RELAY_SERVER_NAME_MAX] = {0};
    if (R_FAILED(ldnMitmGetRelayServer(&g_ldnConfig, server, sizeof(server))) || server[0] == '\0') {
        return "";
    }
    return server;
}

static std::string StatusText(const LdnMitmRelayStatus &status) {
    switch (status.state) {
        case 0: return "Waiting for a game";
        case 1: return "Looking up";
        case 2: return "Connecting";
        case 3: return status.latency_ms >= 0 ? "Connected, " + std::to_string(status.latency_ms) + " ms" : "Connected";
        case 4: return "Unreachable";
        default: return "?";
    }
}

static std::string IpText(u32 ip) {
    return std::to_string((ip >> 24) & 0xFF) + "." + std::to_string((ip >> 16) & 0xFF) + "." +
           std::to_string((ip >> 8) & 0xFF) + "." + std::to_string(ip & 0xFF);
}

class ServerListGui : public tsl::Gui {
public:
    virtual tsl::elm::Element* createUI() override {
        auto frame = new tsl::elm::OverlayFrame("Relay server", "servers.txt");
        auto list = new tsl::elm::List();

        RelayServerList servers;
        tsl::hlp::doWithSDCardHandle([&] { relayServersLoad(&servers); });
        const std::string current = CurrentServer();

        if (servers.count == 0) {
            list->addItem(new tsl::elm::ListItem("No servers yet."));
            list->addItem(new tsl::elm::ListItem("Add them in ldn_mitm-config"));
            list->addItem(new tsl::elm::ListItem("or sd:/config/ldn_mitm/servers.txt"));
        }
        for (int i = 0; i < servers.count; ++i) {
            const std::string name = servers.names[i];
            auto item = new tsl::elm::ListItem(name, name == current ? "Selected" : "");
            item->setClickListener([name](u64 keys) {
                if (keys & HidNpadButton_A) {
                    ldnMitmSetRelayServer(&g_ldnConfig, name.c_str());
                    tsl::goBack();
                    return true;
                }
                return false;
            });
            list->addItem(item);
        }

        frame->setContent(list);
        return frame;
    }
};

static std::string PmtuText(u32 pmtu) {
    if (pmtu == 0) {
        return "Off";
    }
    return std::to_string(pmtu) + (pmtu == LDN_MITM_PMTU_DEFAULT ? " (default)" : "");
}

class PmtuListGui : public tsl::Gui {
public:
    virtual tsl::elm::Element* createUI() override {
        auto frame = new tsl::elm::OverlayFrame("Packet size", "pmtu");
        auto list = new tsl::elm::List();

        u32 current = LDN_MITM_PMTU_DEFAULT;
        ldnMitmGetPmtu(&g_ldnConfig, &current);

        static const u32 presets[] = LDN_MITM_PMTU_PRESETS;
        bool listed = false;
        for (int i = 0; i < LDN_MITM_PMTU_PRESET_COUNT; ++i) {
            listed |= presets[i] == current;
        }
        if (!listed) {
            list->addItem(new tsl::elm::ListItem(PmtuText(current), "Selected"));
        }
        for (int i = 0; i < LDN_MITM_PMTU_PRESET_COUNT; ++i) {
            const u32 value = presets[i];
            auto item = new tsl::elm::ListItem(PmtuText(value), value == current ? "Selected" : "");
            item->setClickListener([value](u64 keys) {
                if (keys & HidNpadButton_A) {
                    ldnMitmSetPmtu(&g_ldnConfig, value);
                    tsl::goBack();
                    return true;
                }
                return false;
            });
            list->addItem(item);
        }

        frame->setContent(list);
        return frame;
    }
};

class RelayToggleListItem : public tsl::elm::ToggleListItem {
public:
    RelayToggleListItem() : ToggleListItem("Relay mode", false) {
        u32 enabled = 0;
        ldnMitmGetRelayEnabled(&g_ldnConfig, &enabled);
        this->setState(enabled);
        this->setStateChangedListener([this](bool enabled) {
            if (enabled && CurrentServer().empty()) {
                this->setState(false);
                return;
            }
            ldnMitmSetRelayEnabled(&g_ldnConfig, enabled);
        });
    }
};

static Result WifiMtuStatusRead(WifiMtuStatus *status) {
    Result rc = 0;
    tsl::hlp::doWithSmSession([&] { rc = wifiMtuGetStatus(status); });
    return rc;
}

static std::string WifiMtuText(Result rc, const WifiMtuStatus &status, bool restart) {
    if (R_FAILED(rc)) {
        return "Unavailable";
    }
    if (restart) {
        return "Restart to apply";
    }
    return std::to_string(status.at_compat) + "/" + std::to_string(status.total) + " at MTU 1500";
}

class WifiMtuToggleListItem : public tsl::elm::ToggleListItem {
public:
    WifiMtuToggleListItem(tsl::elm::ListItem *info) : ToggleListItem("Wi-Fi MTU 1500", false), m_info(info) {
        WifiMtuStatus status = {};
        const Result rc = WifiMtuStatusRead(&status);
        this->setState(R_SUCCEEDED(rc) && wifiMtuStatusIsOn(&status));
        m_info->setValue(WifiMtuText(rc, status, false), true);
        this->setStateChangedListener([this](bool enabled) {
            Result rc = 0;
            int changed = 0;
            tsl::hlp::doWithSmSession([&] {
                tsl::hlp::doWithSDCardHandle([&] { rc = wifiMtuSetCompat(enabled, &changed); });
            });
            WifiMtuStatus status = {};
            const Result src = WifiMtuStatusRead(&status);
            if (R_FAILED(rc)) {
                this->setState(!enabled);
                char text[32];
                snprintf(text, sizeof(text), "Failed: 0x%x", rc);
                m_info->setValue(text, true);
                return;
            }
            m_restart |= changed > 0;
            m_info->setValue(WifiMtuText(src, status, m_restart), !m_restart);
        });
    }

private:
    tsl::elm::ListItem *m_info;
    bool m_restart = false;
};

class MainGui : public tsl::Gui {
public:
    MainGui() { }

    virtual tsl::elm::Element* createUI() override {
        auto frame = new tsl::elm::OverlayFrame("ldn_mitm", g_version);

        auto list = new tsl::elm::List();

        if (g_state == State::Error) {
            list->addItem(new tsl::elm::ListItem("ldn_mitm is not loaded."));
        } else if (g_state == State::Uninit) {
            list->addItem(new tsl::elm::ListItem("wrong state"));
        } else {
            list->addItem(new EnabledToggleListItem());
            list->addItem(new LoggingToggleListItem());

            auto mtuInfo = new tsl::elm::ListItem("Saved networks", "");
            list->addItem(new WifiMtuToggleListItem(mtuInfo));
            list->addItem(mtuInfo);

            if (g_relaySupported) {
                list->addItem(new tsl::elm::CategoryHeader("Relay"));
                list->addItem(new RelayToggleListItem());

                m_server = new tsl::elm::ListItem("Server", "");
                m_server->setClickListener([](u64 keys) {
                    if (keys & HidNpadButton_A) {
                        tsl::changeTo<ServerListGui>();
                        return true;
                    }
                    return false;
                });
                list->addItem(m_server);

                m_pmtu = new tsl::elm::ListItem("Packet size", "");
                m_pmtu->setClickListener([](u64 keys) {
                    if (keys & HidNpadButton_A) {
                        tsl::changeTo<PmtuListGui>();
                        return true;
                    }
                    return false;
                });
                list->addItem(m_pmtu);

                m_status = new tsl::elm::ListItem("Status", "");
                list->addItem(m_status);
                m_address = new tsl::elm::ListItem("Address", "");
                list->addItem(m_address);
                list->addItem(new tsl::elm::ListItem("Set before starting the game"));
                this->refresh();
            }
        }

        frame->setContent(list);

        return frame;
    }

    // Called once every frame to update values
    virtual void update() override {
        if (g_relaySupported && m_status != nullptr && ++m_frames % 30 == 0) {
            this->refresh();
        }
    }

    // Called once every frame to handle inputs not handled by other UI elements
    virtual bool handleInput(u64 keysDown, u64 keysHeld, const HidTouchState &touchPos, HidAnalogStickState joyStickPosLeft, HidAnalogStickState joyStickPosRight) {
        return false;
    }

private:
    void refresh() {
        const std::string server = CurrentServer();
        m_server->setValue(server.empty() ? "Choose..." : server, server.empty());
        u32 pmtu = LDN_MITM_PMTU_DEFAULT;
        if (R_SUCCEEDED(ldnMitmGetPmtu(&g_ldnConfig, &pmtu))) {
            m_pmtu->setValue(PmtuText(pmtu), false);
        }
        LdnMitmRelayStatus status = {};
        if (R_SUCCEEDED(ldnMitmGetRelayStatus(&g_ldnConfig, &status))) {
            m_status->setValue(status.bsd_mitm ? StatusText(status) : "No game traffic", status.state != 3);
            m_address->setValue(IpText(status.virtual_ip), true);
        }
    }

    tsl::elm::ListItem *m_server = nullptr;
    tsl::elm::ListItem *m_pmtu = nullptr;
    tsl::elm::ListItem *m_status = nullptr;
    tsl::elm::ListItem *m_address = nullptr;
    u32 m_frames = 0;
};

class Overlay : public tsl::Overlay {
public:
    virtual void initServices() override {
        g_state = State::Uninit;
        tsl::hlp::doWithSmSession([&] {
            Result rc;

            rc = smGetService(&g_ldnSrv, "ldn:u");
            if (R_FAILED(rc)) {
                g_state = State::Error;
                return;
            }

            rc = ldnMitmGetConfigFromService(&g_ldnSrv, &g_ldnConfig);
            if (R_FAILED(rc)) {
                g_state = State::Error;
                return;
            }

            rc = ldnMitmGetVersion(&g_ldnConfig, g_version);
            if (R_FAILED(rc)) {
                strcpy(g_version, "Error");
            }

            u32 relay = 0;
            g_relaySupported = R_SUCCEEDED(ldnMitmGetRelayEnabled(&g_ldnConfig, &relay));

            g_state = State::Loaded;
        });

    }
    virtual void exitServices() override {
        serviceClose(&g_ldnConfig.s);
        serviceClose(&g_ldnSrv);
    }

    virtual void onShow() override {}    // Called before overlay wants to change from invisible to visible state
    virtual void onHide() override {}    // Called before overlay wants to change from visible to invisible state

    virtual std::unique_ptr<tsl::Gui> loadInitialGui() override {
        return initially<MainGui>();  // Initial Gui to load. It's possible to pass arguments to it's constructor like this
    }
};

int main(int argc, char **argv) {
    return tsl::loop<Overlay>(argc, argv);
}
