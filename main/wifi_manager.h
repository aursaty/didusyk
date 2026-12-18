#ifndef READER_WIFI_MANAGER_H_
#define READER_WIFI_MANAGER_H_

#include <string>
#include <vector>

#include "esp_err.h"
#include "esp_wifi_types.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"

struct WifiNetwork {
    std::string ssid;
    int rssi = 0;
    bool secured = false;
};

struct SavedNetwork {
    std::string ssid;
    std::string password;
};

// Station-mode Wi-Fi with several networks remembered in NVS.
class WifiManager {
public:
    static constexpr int kMaxSaved = 5;

    static WifiManager& Get();

    esp_err_t Init();

    // Scans in the background and joins the strongest saved network in range,
    // falling back to the next one if it fails.
    void AutoConnect();
    // Like AutoConnect, but blocks until connected, failed, or timed out. An
    // attempt already under way is waited for rather than restarted.
    bool ConnectSaved(int timeout_ms = 15000);

    std::vector<WifiNetwork> Scan();
    // Blocks until connected, failed, or timed out.
    bool Connect(const std::string& ssid, const std::string& password,
                 int timeout_ms = 15000);
    void Disconnect();

    bool IsConnected() const;
    int Rssi() const;
    std::string Ip() const;
    std::string ConnectedSsid() const;

    // Most recently used first.
    std::vector<SavedNetwork> SavedNetworks() const;
    bool HasSaved() const;
    // Empty if the network is not saved.
    std::string SavedPassword(const std::string& ssid) const;
    // Adds or updates the network and moves it to the front; the least
    // recently used one is dropped when the list is full.
    void SaveCredentials(const std::string& ssid, const std::string& password);
    void ForgetCredentials(const std::string& ssid);

private:
    WifiManager() = default;
    static void EventHandler(void* arg, esp_event_base_t base, int32_t id, void* data);
    void StartConnect(const std::string& ssid, const std::string& password);
    void JoinCandidate(const SavedNetwork& network);
    void OnAutoScanDone();
    void StoreSaved(const std::vector<SavedNetwork>& networks);

    EventGroupHandle_t events_ = nullptr;
    bool started_ = false;
    bool want_connected_ = false;
    int retries_ = 0;
    uint32_t ip_ = 0;
    // Auto-connect state, used from the event task once the scan starts.
    bool auto_scan_ = false;
    std::vector<SavedNetwork> saved_snapshot_;
    std::vector<SavedNetwork> candidates_;  // in range, strongest first
    size_t candidate_ = 0;
};

#endif  // READER_WIFI_MANAGER_H_
