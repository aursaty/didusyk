#include "wifi_manager.h"

#include <algorithm>
#include <cstring>

#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "settings.h"

namespace {

constexpr char kTag[] = "wifi";
constexpr EventBits_t kConnectedBit = BIT0;
constexpr EventBits_t kFailedBit = BIT1;
constexpr int kMaxRetries = 4;
constexpr char kSsidKey[] = "wifi_ssid";
constexpr char kPassKey[] = "wifi_pass";

}  // namespace

WifiManager& WifiManager::Get() {
    static WifiManager manager;
    return manager;
}

esp_err_t WifiManager::Init() {
    events_ = xEventGroupCreate();
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_sta();

    wifi_init_config_t config = WIFI_INIT_CONFIG_DEFAULT();
    esp_err_t err = esp_wifi_init(&config);
    if (err != ESP_OK) {
        return err;
    }
    esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID, &EventHandler, this,
                                        nullptr);
    esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP, &EventHandler, this,
                                        nullptr);
    esp_wifi_set_storage(WIFI_STORAGE_RAM);
    esp_wifi_set_mode(WIFI_MODE_STA);
    err = esp_wifi_start();
    started_ = err == ESP_OK;
    return err;
}

void WifiManager::EventHandler(void* arg, esp_event_base_t base, int32_t id, void* data) {
    auto* self = static_cast<WifiManager*>(arg);
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        self->ip_ = 0;
        xEventGroupClearBits(self->events_, kConnectedBit);
        if (self->want_connected_ && self->retries_ < kMaxRetries) {
            ++self->retries_;
            esp_wifi_connect();
        } else if (self->want_connected_) {
            xEventGroupSetBits(self->events_, kFailedBit);
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        auto* event = static_cast<ip_event_got_ip_t*>(data);
        self->ip_ = event->ip_info.ip.addr;
        self->retries_ = 0;
        xEventGroupSetBits(self->events_, kConnectedBit);
        ESP_LOGI(kTag, "connected, ip " IPSTR, IP2STR(&event->ip_info.ip));
    }
}

void WifiManager::StartConnect(const std::string& ssid, const std::string& password) {
    wifi_config_t config = {};
    std::strncpy(reinterpret_cast<char*>(config.sta.ssid), ssid.c_str(),
                 sizeof(config.sta.ssid));
    std::strncpy(reinterpret_cast<char*>(config.sta.password), password.c_str(),
                 sizeof(config.sta.password));
    config.sta.threshold.authmode = password.empty() ? WIFI_AUTH_OPEN : WIFI_AUTH_WEP;
    config.sta.pmf_cfg.capable = true;

    want_connected_ = false;
    esp_wifi_disconnect();
    xEventGroupClearBits(events_, kConnectedBit | kFailedBit);
    esp_wifi_set_config(WIFI_IF_STA, &config);
    retries_ = 0;
    want_connected_ = true;
    esp_wifi_connect();
}

void WifiManager::AutoConnect() {
    const std::string ssid = SavedSsid();
    if (started_ && !ssid.empty()) {
        StartConnect(ssid, SavedPassword());
    }
}

std::vector<WifiNetwork> WifiManager::Scan() {
    std::vector<WifiNetwork> networks;
    if (!started_) {
        return networks;
    }
    // A pending connect attempt blocks scanning; pause it.
    const bool was_connected = IsConnected();
    if (!was_connected) {
        want_connected_ = false;
        esp_wifi_disconnect();
    }
    wifi_scan_config_t scan = {};
    scan.show_hidden = false;
    if (esp_wifi_scan_start(&scan, true) != ESP_OK) {
        return networks;
    }
    uint16_t count = 0;
    esp_wifi_scan_get_ap_num(&count);
    std::vector<wifi_ap_record_t> records(count);
    esp_wifi_scan_get_ap_records(&count, records.data());
    records.resize(count);

    for (const wifi_ap_record_t& record : records) {
        const std::string ssid(reinterpret_cast<const char*>(record.ssid));
        if (ssid.empty()) {
            continue;
        }
        auto existing = std::find_if(networks.begin(), networks.end(),
                                     [&](const WifiNetwork& n) { return n.ssid == ssid; });
        if (existing != networks.end()) {
            existing->rssi = std::max(existing->rssi, static_cast<int>(record.rssi));
            continue;
        }
        networks.push_back({ssid, record.rssi, record.authmode != WIFI_AUTH_OPEN});
    }
    std::sort(networks.begin(), networks.end(),
              [](const WifiNetwork& a, const WifiNetwork& b) { return a.rssi > b.rssi; });
    return networks;
}

bool WifiManager::Connect(const std::string& ssid, const std::string& password,
                          int timeout_ms) {
    if (!started_) {
        return false;
    }
    StartConnect(ssid, password);
    const EventBits_t bits =
        xEventGroupWaitBits(events_, kConnectedBit | kFailedBit, pdFALSE, pdFALSE,
                            pdMS_TO_TICKS(timeout_ms));
    if ((bits & kConnectedBit) != 0) {
        return true;
    }
    want_connected_ = false;
    esp_wifi_disconnect();
    return false;
}

void WifiManager::Disconnect() {
    want_connected_ = false;
    if (started_) {
        esp_wifi_disconnect();
    }
}

bool WifiManager::IsConnected() const {
    return events_ != nullptr && (xEventGroupGetBits(events_) & kConnectedBit) != 0;
}

int WifiManager::Rssi() const {
    wifi_ap_record_t info = {};
    if (!IsConnected() || esp_wifi_sta_get_ap_info(&info) != ESP_OK) {
        return -100;
    }
    return info.rssi;
}

std::string WifiManager::Ip() const {
    if (!IsConnected()) {
        return "";
    }
    esp_ip4_addr_t addr = {ip_};
    char text[16];
    esp_ip4addr_ntoa(&addr, text, sizeof(text));
    return text;
}

std::string WifiManager::ConnectedSsid() const {
    wifi_ap_record_t info = {};
    if (!IsConnected() || esp_wifi_sta_get_ap_info(&info) != ESP_OK) {
        return "";
    }
    return reinterpret_cast<const char*>(info.ssid);
}

std::string WifiManager::SavedSsid() const {
    return settings::GetString(kSsidKey);
}

std::string WifiManager::SavedPassword() const {
    return settings::GetString(kPassKey);
}

void WifiManager::SaveCredentials(const std::string& ssid, const std::string& password) {
    settings::SetString(kSsidKey, ssid);
    settings::SetString(kPassKey, password);
}

void WifiManager::ForgetCredentials() {
    settings::Erase(kSsidKey);
    settings::Erase(kPassKey);
}
