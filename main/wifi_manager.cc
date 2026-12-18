#include "wifi_manager.h"

#include <algorithm>
#include <cstdio>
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
// Before several networks were remembered: one network under these keys.
constexpr char kLegacySsidKey[] = "wifi_ssid";
constexpr char kLegacyPassKey[] = "wifi_pass";

std::string SlotKey(const char* prefix, int slot) {
    char key[16];
    std::snprintf(key, sizeof(key), "%s%d", prefix, slot);
    return key;
}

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
    const std::string legacy = settings::GetString(kLegacySsidKey);
    if (!legacy.empty()) {
        if (!HasSaved()) {
            StoreSaved({{legacy, settings::GetString(kLegacyPassKey)}});
        }
        settings::Erase(kLegacySsidKey);
        settings::Erase(kLegacyPassKey);
    }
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
        } else if (self->want_connected_ &&
                   self->candidate_ + 1 < self->candidates_.size()) {
            ++self->candidate_;
            self->JoinCandidate(self->candidates_[self->candidate_]);
        } else if (self->want_connected_) {
            xEventGroupSetBits(self->events_, kFailedBit);
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        auto* event = static_cast<ip_event_got_ip_t*>(data);
        self->ip_ = event->ip_info.ip.addr;
        self->retries_ = 0;
        xEventGroupSetBits(self->events_, kConnectedBit);
        ESP_LOGI(kTag, "connected, ip " IPSTR, IP2STR(&event->ip_info.ip));
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_SCAN_DONE && self->auto_scan_) {
        self->OnAutoScanDone();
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
    if (auto_scan_) {
        auto_scan_ = false;
        esp_wifi_scan_stop();
    }
    candidates_.clear();
    esp_wifi_disconnect();
    xEventGroupClearBits(events_, kConnectedBit | kFailedBit);
    esp_wifi_set_config(WIFI_IF_STA, &config);
    retries_ = 0;
    want_connected_ = true;
    esp_wifi_connect();
}

void WifiManager::JoinCandidate(const SavedNetwork& network) {
    wifi_config_t config = {};
    std::strncpy(reinterpret_cast<char*>(config.sta.ssid), network.ssid.c_str(),
                 sizeof(config.sta.ssid));
    std::strncpy(reinterpret_cast<char*>(config.sta.password), network.password.c_str(),
                 sizeof(config.sta.password));
    config.sta.threshold.authmode = network.password.empty() ? WIFI_AUTH_OPEN : WIFI_AUTH_WEP;
    config.sta.pmf_cfg.capable = true;
    ESP_LOGI(kTag, "joining %s", network.ssid.c_str());
    esp_wifi_set_config(WIFI_IF_STA, &config);
    retries_ = 0;
    esp_wifi_connect();
}

void WifiManager::AutoConnect() {
    if (!started_ || IsConnected() || auto_scan_) {
        return;
    }
    want_connected_ = false;
    esp_wifi_disconnect();
    xEventGroupClearBits(events_, kConnectedBit | kFailedBit);
    saved_snapshot_ = SavedNetworks();
    candidates_.clear();
    if (saved_snapshot_.empty()) {
        xEventGroupSetBits(events_, kFailedBit);
        return;
    }
    auto_scan_ = true;
    wifi_scan_config_t scan = {};
    if (esp_wifi_scan_start(&scan, false) != ESP_OK) {
        auto_scan_ = false;
        xEventGroupSetBits(events_, kFailedBit);
    }
}

// Runs on the event task when AutoConnect's background scan finishes.
void WifiManager::OnAutoScanDone() {
    auto_scan_ = false;
    uint16_t count = 0;
    esp_wifi_scan_get_ap_num(&count);
    std::vector<wifi_ap_record_t> records(count);
    if (count > 0) {
        esp_wifi_scan_get_ap_records(&count, records.data());
        records.resize(count);
    } else {
        esp_wifi_clear_ap_list();
    }
    std::vector<std::pair<int, size_t>> in_range;  // rssi, index into saved_snapshot_
    for (size_t i = 0; i < saved_snapshot_.size(); ++i) {
        int best = -1000;
        for (const wifi_ap_record_t& record : records) {
            if (saved_snapshot_[i].ssid == reinterpret_cast<const char*>(record.ssid)) {
                best = std::max(best, static_cast<int>(record.rssi));
            }
        }
        if (best > -1000) {
            in_range.push_back({best, i});
        }
    }
    // Strongest first; on a tie the more recently used one.
    std::stable_sort(in_range.begin(), in_range.end(),
                     [](const auto& a, const auto& b) { return a.first > b.first; });
    candidates_.clear();
    for (const auto& [rssi, i] : in_range) {
        candidates_.push_back(saved_snapshot_[i]);
    }
    if (candidates_.empty()) {
        ESP_LOGI(kTag, "none of %u saved networks among %u in range",
                 static_cast<unsigned>(saved_snapshot_.size()), static_cast<unsigned>(count));
        xEventGroupSetBits(events_, kFailedBit);
        return;
    }
    candidate_ = 0;
    want_connected_ = true;
    JoinCandidate(candidates_[0]);
}

bool WifiManager::ConnectSaved(int timeout_ms) {
    if (!started_) {
        return false;
    }
    if (IsConnected()) {
        return true;
    }
    const bool failed = (xEventGroupGetBits(events_) & kFailedBit) != 0;
    if (failed || (!auto_scan_ && !want_connected_)) {
        AutoConnect();
    }
    const EventBits_t bits =
        xEventGroupWaitBits(events_, kConnectedBit | kFailedBit, pdFALSE, pdFALSE,
                            pdMS_TO_TICKS(timeout_ms));
    return (bits & kConnectedBit) != 0;
}

std::vector<WifiNetwork> WifiManager::Scan() {
    std::vector<WifiNetwork> networks;
    if (!started_) {
        return networks;
    }
    // A pending connect attempt blocks scanning; pause it.
    const bool was_connected = IsConnected();
    if (auto_scan_) {
        auto_scan_ = false;
        esp_wifi_scan_stop();
    }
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

std::vector<SavedNetwork> WifiManager::SavedNetworks() const {
    std::vector<SavedNetwork> networks;
    for (int i = 0; i < kMaxSaved; ++i) {
        std::string ssid = settings::GetString(SlotKey("wifi_ssid", i).c_str());
        if (ssid.empty()) {
            break;
        }
        networks.push_back({std::move(ssid), settings::GetString(SlotKey("wifi_pass", i).c_str())});
    }
    return networks;
}

bool WifiManager::HasSaved() const {
    return !settings::GetString(SlotKey("wifi_ssid", 0).c_str()).empty();
}

std::string WifiManager::SavedPassword(const std::string& ssid) const {
    for (const SavedNetwork& network : SavedNetworks()) {
        if (network.ssid == ssid) {
            return network.password;
        }
    }
    return "";
}

void WifiManager::StoreSaved(const std::vector<SavedNetwork>& networks) {
    for (int i = 0; i < kMaxSaved; ++i) {
        const std::string ssid_key = SlotKey("wifi_ssid", i);
        const std::string pass_key = SlotKey("wifi_pass", i);
        if (i < static_cast<int>(networks.size())) {
            settings::SetString(ssid_key.c_str(), networks[i].ssid);
            settings::SetString(pass_key.c_str(), networks[i].password);
        } else {
            settings::Erase(ssid_key.c_str());
            settings::Erase(pass_key.c_str());
        }
    }
}

void WifiManager::SaveCredentials(const std::string& ssid, const std::string& password) {
    std::vector<SavedNetwork> networks = SavedNetworks();
    networks.erase(std::remove_if(networks.begin(), networks.end(),
                                  [&](const SavedNetwork& n) { return n.ssid == ssid; }),
                   networks.end());
    networks.insert(networks.begin(), {ssid, password});
    if (networks.size() > static_cast<size_t>(kMaxSaved)) {
        networks.resize(kMaxSaved);
    }
    StoreSaved(networks);
}

void WifiManager::ForgetCredentials(const std::string& ssid) {
    std::vector<SavedNetwork> networks = SavedNetworks();
    networks.erase(std::remove_if(networks.begin(), networks.end(),
                                  [&](const SavedNetwork& n) { return n.ssid == ssid; }),
                   networks.end());
    StoreSaved(networks);
}
