#include "display.h"

#include <cstring>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"

namespace {
constexpr char kTag[] = "display";
}  // namespace

Display& Display::Get() {
    static Display display;
    return display;
}

esp_err_t Display::Init() {
    zectrix_epd_config_t config;
    zectrix_epd_get_default_config(&config);
    esp_err_t err = zectrix_epd_new(&config, &epd_);
    if (err != ESP_OK) {
        return err;
    }
    err = zectrix_epd_power_on(epd_);
    if (err != ESP_OK) {
        return err;
    }
    patch_ = static_cast<uint8_t*>(
        heap_caps_malloc(ZECTRIX_EPD_1BPP_FRAME_BYTES, MALLOC_CAP_DEFAULT));
    canvas_.Clear();
    return patch_ != nullptr ? ESP_OK : ESP_ERR_NO_MEM;
}

bool Display::DirtyBounds(int* x0, int* y0, int* x1, int* y1) const {
    const uint8_t* now = canvas_.data();
    int top = -1;
    int bottom = -1;
    int left_byte = Canvas::kStride;
    int right_byte = -1;
    for (int y = 0; y < Canvas::kHeight; ++y) {
        const size_t row = static_cast<size_t>(y) * Canvas::kStride;
        if (std::memcmp(now + row, shown_.data() + row, Canvas::kStride) == 0) {
            continue;
        }
        if (top < 0) {
            top = y;
        }
        bottom = y;
        for (int b = 0; b < Canvas::kStride; ++b) {
            if (now[row + b] != shown_[row + b]) {
                left_byte = b < left_byte ? b : left_byte;
                right_byte = b > right_byte ? b : right_byte;
            }
        }
    }
    if (top < 0) {
        return false;
    }
    *x0 = left_byte * 8;
    *x1 = right_byte * 8 + 7;
    *y0 = top;
    *y1 = bottom;
    return true;
}

int Display::Show(Refresh mode) {
    if (epd_ == nullptr) {
        return 0;
    }
    const int64_t start = esp_timer_get_time();
    bool full = mode == Refresh::kFull || !base_valid_;
    if (!full && mode == Refresh::kAuto && partial_count_ >= full_interval_) {
        full = true;
    }

    esp_err_t err = ESP_OK;
    if (full) {
        err = zectrix_epd_refresh_full_1bpp(epd_, canvas_.data(), canvas_.size());
        partial_count_ = 0;
    } else {
        int x0, y0, x1, y1;
        if (!DirtyBounds(&x0, &y0, &x1, &y1)) {
            return 0;
        }
        const zectrix_epd_rect_t rect = {x0, y0, x1 - x0 + 1, y1 - y0 + 1};
        const size_t bytes = canvas_.ExtractRect(rect.x, rect.y, rect.width, rect.height, patch_);
        err = zectrix_epd_refresh_partial_1bpp(epd_, &rect, patch_, bytes);
        ++partial_count_;
        if (err == ESP_ERR_INVALID_STATE) {
            err = zectrix_epd_refresh_full_1bpp(epd_, canvas_.data(), canvas_.size());
            partial_count_ = 0;
        }
    }

    base_valid_ = err == ESP_OK;
    if (err == ESP_OK) {
        std::memcpy(shown_.data(), canvas_.data(), shown_.size());
    } else {
        ESP_LOGE(kTag, "refresh failed: %s", esp_err_to_name(err));
    }
    return static_cast<int>((esp_timer_get_time() - start) / 1000);
}

void Display::Sleep() {
    if (epd_ != nullptr && zectrix_epd_is_powered(epd_)) {
        zectrix_epd_power_off(epd_);
    }
    base_valid_ = false;
}
