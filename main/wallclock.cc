#include "wallclock.h"

#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <sys/time.h>

#include "board.h"
#include "driver/i2c_master.h"
#include "esp_log.h"
#include "esp_sntp.h"

namespace wallclock {
namespace {

constexpr char kTag[] = "clock";
// Kyiv: EET/EEST with EU daylight-saving rules.
constexpr char kTimeZone[] = "EET-2EEST,M3.5.0/3,M10.5.0/4";
constexpr uint8_t kRtcAddress = 0x51;  // PCF8563
constexpr time_t kValidAfter = 1735689600;  // 2025-01-01: earlier means "not set"

i2c_master_dev_handle_t g_rtc = nullptr;

int FromBcd(uint8_t v) {
    return (v >> 4) * 10 + (v & 0x0f);
}

uint8_t ToBcd(int v) {
    return static_cast<uint8_t>(((v / 10) << 4) | (v % 10));
}

// The RTC holds UTC.
bool ReadRtc(time_t* out) {
    if (g_rtc == nullptr) {
        return false;
    }
    const uint8_t reg = 0x02;
    uint8_t r[7];
    if (i2c_master_transmit_receive(g_rtc, &reg, 1, r, sizeof(r), 100) != ESP_OK) {
        return false;
    }
    if (r[0] & 0x80) {
        return false;  // VL: the clock lost power, time is invalid
    }
    tm t = {};
    t.tm_sec = FromBcd(r[0] & 0x7f);
    t.tm_min = FromBcd(r[1] & 0x7f);
    t.tm_hour = FromBcd(r[2] & 0x3f);
    t.tm_mday = FromBcd(r[3] & 0x3f);
    t.tm_mon = FromBcd(r[5] & 0x1f) - 1;
    t.tm_year = FromBcd(r[6]) + ((r[5] & 0x80) ? 200 : 100);
    // timegm() equivalent: interpret as UTC.
    t.tm_isdst = 0;
    const time_t local = mktime(&t);  // TZ is UTC while this runs (see Init)
    *out = local;
    return true;
}

void WriteRtc(time_t now) {
    if (g_rtc == nullptr) {
        return;
    }
    tm t;
    gmtime_r(&now, &t);
    const uint8_t data[8] = {
        0x02,
        ToBcd(t.tm_sec),
        ToBcd(t.tm_min),
        ToBcd(t.tm_hour),
        ToBcd(t.tm_mday),
        static_cast<uint8_t>(t.tm_wday),
        static_cast<uint8_t>(ToBcd(t.tm_mon + 1) | (t.tm_year >= 200 ? 0x80 : 0)),
        ToBcd(t.tm_year % 100),
    };
    if (i2c_master_transmit(g_rtc, data, sizeof(data), 100) != ESP_OK) {
        ESP_LOGW(kTag, "RTC write failed");
    }
}

void OnTimeSync(timeval* tv) {
    ESP_LOGI(kTag, "time set from NTP");
    WriteRtc(tv->tv_sec);
}

}  // namespace

void Init() {
    i2c_master_bus_handle_t bus = Board::Get().I2cBus();
    if (bus != nullptr) {
        i2c_device_config_t config = {};
        config.dev_addr_length = I2C_ADDR_BIT_LEN_7;
        config.device_address = kRtcAddress;
        config.scl_speed_hz = 100000;
        if (i2c_master_bus_add_device(bus, &config, &g_rtc) != ESP_OK) {
            g_rtc = nullptr;
        }
    }

    // Read the RTC with TZ=UTC so mktime() treats its fields as UTC.
    setenv("TZ", "UTC0", 1);
    tzset();
    time_t rtc = 0;
    if (ReadRtc(&rtc) && rtc > kValidAfter) {
        const timeval tv = {rtc, 0};
        settimeofday(&tv, nullptr);
        ESP_LOGI(kTag, "time restored from RTC");
    } else {
        ESP_LOGW(kTag, "RTC time not available");
    }
    setenv("TZ", kTimeZone, 1);
    tzset();

    esp_sntp_setoperatingmode(ESP_SNTP_OPMODE_POLL);
    esp_sntp_setservername(0, "pool.ntp.org");
    esp_sntp_setservername(1, "time.cloudflare.com");
    sntp_set_time_sync_notification_cb(OnTimeSync);
    esp_sntp_init();
}

bool Format(char* out, size_t size) {
    const time_t now = time(nullptr);
    if (now < kValidAfter) {
        return false;
    }
    tm t;
    localtime_r(&now, &t);
    std::snprintf(out, size, "%02d:%02d", t.tm_hour, t.tm_min);
    return true;
}

long Minute() {
    const time_t now = time(nullptr);
    return now < kValidAfter ? -1 : static_cast<long>(now / 60);
}

}  // namespace wallclock
