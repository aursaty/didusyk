#include <cstdio>

#include "apps.h"
#include "text_input.h"
#include "ui.h"
#include "wifi_manager.h"

namespace {

void ShowStatus(const char* title, const char* line) {
    ui::Message(title, {line}, false);
}

void ConnectFlow(const WifiNetwork& network) {
    WifiManager& wifi = WifiManager::Get();
    std::string password;
    if (network.secured) {
        if (network.ssid == wifi.SavedSsid()) {
            password = wifi.SavedPassword();
        }
        const std::string prompt = "Password for " + network.ssid;
        if (!TextInput("Wi-Fi password", prompt.c_str(), &password)) {
            return;
        }
    }
    const std::string connecting = "Connecting to " + network.ssid + "...";
    ShowStatus("Wi-Fi", connecting.c_str());
    if (wifi.Connect(network.ssid, password)) {
        wifi.SaveCredentials(network.ssid, password);
        ui::Message("Wi-Fi", {"Connected to " + network.ssid, "IP address: " + wifi.Ip(),
                              "", "The network is saved and will be joined at startup."});
    } else {
        ui::Message("Wi-Fi", {"Could not connect to " + network.ssid,
                              "Check the password and signal strength."});
    }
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

}  // namespace

void RunWifiApp() {
    WifiManager& wifi = WifiManager::Get();
    int selected = 0;
    while (true) {
        std::vector<ui::MenuItem> items;
        const std::string saved = wifi.SavedSsid();
        if (wifi.IsConnected()) {
            items.push_back({"Status: connected", wifi.ConnectedSsid()});
            items.push_back({"IP address", wifi.Ip()});
        } else {
            items.push_back({"Status: offline", ""});
            items.push_back({"Saved network", saved.empty() ? "none" : saved});
        }
        items.push_back({"Scan and choose network", ""});
        items.push_back({wifi.IsConnected() ? "Disconnect" : "Reconnect saved network", ""});
        items.push_back({"Forget saved network", ""});

        selected = ui::Menu("Wi-Fi settings", items, selected);
        switch (selected) {
            case ui::kMenuBack:
                return;
            case 2:
                ScanFlow();
                break;
            case 3:
                if (wifi.IsConnected()) {
                    wifi.Disconnect();
                } else if (!saved.empty()) {
                    ShowStatus("Wi-Fi", ("Connecting to " + saved + "...").c_str());
                    if (!wifi.Connect(saved, wifi.SavedPassword())) {
                        ui::Message("Wi-Fi", {"Could not connect to " + saved});
                    }
                } else {
                    ui::Message("Wi-Fi", {"No saved network. Use Scan first."});
                }
                break;
            case 4:
                if (!saved.empty() && ui::Confirm("Wi-Fi", ("Forget " + saved + "?").c_str())) {
                    wifi.Disconnect();
                    wifi.ForgetCredentials();
                }
                break;
            default:
                break;
        }
        if (selected < 0) {
            selected = 0;
        }
    }
}
