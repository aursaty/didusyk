#include <cstdio>

#include "apps.h"
#include "text_input.h"
#include "ui.h"
#include "wifi_manager.h"

namespace {

void ShowStatus(const char* title, const char* line) {
    ui::Message(title, {line}, false);
}

void JoinAndSave(const std::string& ssid, const std::string& password) {
    WifiManager& wifi = WifiManager::Get();
    ShowStatus("Wi-Fi", ("Connecting to " + ssid + "...").c_str());
    if (wifi.Connect(ssid, password)) {
        wifi.SaveCredentials(ssid, password);
        ui::Message("Wi-Fi", {"Connected to " + ssid, "IP address: " + wifi.Ip(), "",
                              "The network is saved and will be joined when in range."});
    } else {
        ui::Message("Wi-Fi", {"Could not connect to " + ssid,
                              "Check the password and signal strength."});
    }
}

void ConnectFlow(const WifiNetwork& network) {
    std::string password;
    if (network.secured) {
        password = WifiManager::Get().SavedPassword(network.ssid);
        const std::string prompt = "Password for " + network.ssid;
        if (!TextInput("Wi-Fi password", prompt.c_str(), &password)) {
            return;
        }
    }
    JoinAndSave(network.ssid, password);
}

void ScanFlow() {
    ShowStatus("Wi-Fi", "Scanning for networks...");
    const std::vector<WifiNetwork> networks = WifiManager::Get().Scan();
    if (networks.empty()) {
        ui::Message("Wi-Fi", {"No networks found."});
        return;
    }
    std::vector<ui::MenuItem> items;
    for (const WifiNetwork& network : networks) {
        char detail[24];
        std::snprintf(detail, sizeof(detail), "%s%d dBm", network.secured ? "lock  " : "",
                      network.rssi);
        items.push_back({network.ssid, detail});
    }
    const int choice = ui::Menu("Choose network", items);
    if (choice >= 0) {
        ConnectFlow(networks[choice]);
    }
}

void SavedFlow() {
    WifiManager& wifi = WifiManager::Get();
    int selected = 0;
    while (true) {
        const std::vector<SavedNetwork> saved = wifi.SavedNetworks();
        if (saved.empty()) {
            ui::Message("Saved networks", {"No saved networks. Use Scan first."});
            return;
        }
        const std::string current = wifi.ConnectedSsid();
        std::vector<ui::MenuItem> items;
        for (const SavedNetwork& network : saved) {
            items.push_back({network.ssid, network.ssid == current ? "connected" : ""});
        }
        selected = ui::Menu("Saved networks", items, selected);
        if (selected < 0) {
            return;
        }
        const SavedNetwork network = saved[selected];
        const int action = ui::Menu(network.ssid.c_str(), {{"Connect", ""}, {"Forget", ""}});
        if (action == 0) {
            JoinAndSave(network.ssid, network.password);
            selected = 0;  // now first: most recently used
        } else if (action == 1 &&
                   ui::Confirm("Wi-Fi", ("Forget " + network.ssid + "?").c_str())) {
            if (network.ssid == current) {
                wifi.Disconnect();
            }
            wifi.ForgetCredentials(network.ssid);
            selected = 0;
        }
    }
}

enum class Action { kNone, kScan, kSaved, kToggle };

}  // namespace

void RunWifiApp() {
    WifiManager& wifi = WifiManager::Get();
    Action last = Action::kNone;
    while (true) {
        std::vector<ui::MenuItem> items;
        std::vector<Action> actions;
        const size_t saved = wifi.SavedNetworks().size();
        if (wifi.IsConnected()) {
            items.push_back({"Status: connected", wifi.ConnectedSsid()});
            items.push_back({"IP address", wifi.Ip()});
            actions.insert(actions.end(), {Action::kNone, Action::kNone});
        } else {
            items.push_back({"Status: offline", ""});
            actions.push_back(Action::kNone);
        }
        char count[16];
        std::snprintf(count, sizeof(count), "%u of %d", static_cast<unsigned>(saved),
                      WifiManager::kMaxSaved);
        items.push_back({"Scan and choose network", ""});
        items.push_back({"Saved networks", count});
        items.push_back({wifi.IsConnected() ? "Disconnect" : "Connect to saved network", ""});
        actions.insert(actions.end(), {Action::kScan, Action::kSaved, Action::kToggle});

        // The list changes length with the connection: keep the cursor on the action.
        int selected = 0;
        for (size_t i = 0; i < actions.size(); ++i) {
            if (actions[i] == last) {
                selected = static_cast<int>(i);
                break;
            }
        }
        selected = ui::Menu("Wi-Fi settings", items, selected);
        if (selected == ui::kMenuBack) {
            return;
        }
        last = selected >= 0 ? actions[selected] : Action::kScan;
        switch (last) {
            case Action::kScan:
                ScanFlow();
                break;
            case Action::kSaved:
                SavedFlow();
                break;
            case Action::kToggle:
                if (wifi.IsConnected()) {
                    wifi.Disconnect();
                } else if (saved == 0) {
                    ui::Message("Wi-Fi", {"No saved networks. Use Scan first."});
                } else {
                    ShowStatus("Wi-Fi", "Connecting to a saved network...");
                    if (!wifi.ConnectSaved(20000)) {
                        ui::Message("Wi-Fi", {"No saved network could be joined."});
                    }
                }
                break;
            case Action::kNone:
                break;
        }
    }
}
