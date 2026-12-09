#ifndef READER_DISPLAY_H_
#define READER_DISPLAY_H_

#include <array>
#include <cstdint>

#include "canvas.h"
#include "esp_err.h"
#include "zectrix_epd.h"

enum class Refresh : uint8_t {
    // Partial refresh of the changed region; escalates to a full refresh
    // every few updates to clear ghosting.
    kAuto = 0,
    // Partial refresh of the changed region, never escalates.
    kFast,
    // Full flashing refresh.
    kFull,
};

class Display {
public:
    static Display& Get();

    esp_err_t Init();
    Canvas& canvas() { return canvas_; }

    // Pushes the canvas to the panel. Returns the refresh time in ms.
    int Show(Refresh mode = Refresh::kAuto);
    void SetFullRefreshInterval(int partials) { full_interval_ = partials; }
    void Sleep();

private:
    Display() = default;
    bool DirtyBounds(int* x0, int* y0, int* x1, int* y1) const;

    zectrix_epd_handle_t epd_ = nullptr;
    Canvas canvas_;
    std::array<uint8_t, ZECTRIX_EPD_1BPP_FRAME_BYTES> shown_ = {};
    uint8_t* patch_ = nullptr;
    bool base_valid_ = false;
    int partial_count_ = 0;
    int full_interval_ = 10;
};

#endif  // READER_DISPLAY_H_
