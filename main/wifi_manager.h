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

// Station-mode Wi-Fi with credentials remembered in NVS.
class WifiManager {
public:
    static WifiManager& Get();

    esp_err_t Init();

    // Connects in the background with the saved network, if any.
    void AutoConnect();

    std::vector<WifiNetwork> Scan();
    // Blocks until connected, failed, or timed out.
    bool Connect(const std::string& ssid, const std::string& password,
                 int timeout_ms = 15000);
    void Disconnect();

    bool IsConnected() const;
    int Rssi() const;
    std::string Ip() const;
    std::string ConnectedSsid() const;

    std::string SavedSsid() const;
    std::string SavedPassword() const;
    void SaveCredentials(const std::string& ssid, const std::string& password);
    void ForgetCredentials();

private:
    WifiManager() = default;
    static void EventHandler(void* arg, esp_event_base_t base, int32_t id, void* data);
    void StartConnect(const std::string& ssid, const std::string& password);

    EventGroupHandle_t events_ = nullptr;
    bool started_ = false;
    bool want_connected_ = false;
    int retries_ = 0;
    uint32_t ip_ = 0;
};

#endif  // READER_WIFI_MANAGER_H_
