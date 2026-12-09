#include "settings.h"

#include <cstdio>
#include <memory>

#include "nvs.h"
#include "nvs_flash.h"

namespace settings {
namespace {

constexpr char kNamespace[] = "reader";
nvs_handle_t g_nvs = 0;

// NVS keys are limited to 15 characters, so books are keyed by a hash.
std::string BookKey(const std::string& path) {
    uint32_t hash = 2166136261u;
    for (unsigned char c : path) {
        hash = (hash ^ c) * 16777619u;
    }
    char key[16];
    std::snprintf(key, sizeof(key), "b%08lx", static_cast<unsigned long>(hash));
    return key;
}

}  // namespace

esp_err_t Init() {
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        err = nvs_flash_init();
    }
    if (err != ESP_OK) {
        return err;
    }
    return nvs_open(kNamespace, NVS_READWRITE, &g_nvs);
}

std::string GetString(const char* key, const char* fallback) {
    size_t length = 0;
    if (g_nvs == 0 || nvs_get_str(g_nvs, key, nullptr, &length) != ESP_OK || length == 0) {
        return fallback;
    }
    std::unique_ptr<char[]> buffer(new char[length]);
    if (nvs_get_str(g_nvs, key, buffer.get(), &length) != ESP_OK) {
        return fallback;
    }
    return std::string(buffer.get());
}

void SetString(const char* key, const std::string& value) {
    if (g_nvs != 0 && nvs_set_str(g_nvs, key, value.c_str()) == ESP_OK) {
        nvs_commit(g_nvs);
    }
}

int32_t GetInt(const char* key, int32_t fallback) {
    int32_t value = fallback;
    if (g_nvs == 0 || nvs_get_i32(g_nvs, key, &value) != ESP_OK) {
        return fallback;
    }
    return value;
}

void SetInt(const char* key, int32_t value) {
    if (g_nvs != 0 && nvs_set_i32(g_nvs, key, value) == ESP_OK) {
        nvs_commit(g_nvs);
    }
}

void Erase(const char* key) {
    if (g_nvs != 0 && nvs_erase_key(g_nvs, key) == ESP_OK) {
        nvs_commit(g_nvs);
    }
}

size_t GetBookPosition(const std::string& path) {
    return static_cast<size_t>(GetInt(BookKey(path).c_str(), 0));
}

void SetBookPosition(const std::string& path, size_t offset) {
    const std::string key = BookKey(path);
    if (GetInt(key.c_str(), -1) != static_cast<int32_t>(offset)) {
        SetInt(key.c_str(), static_cast<int32_t>(offset));
    }
}

void ForgetBook(const std::string& path) {
    Erase(BookKey(path).c_str());
}

}  // namespace settings
