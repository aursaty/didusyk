#ifndef READER_CANVAS_H_
#define READER_CANVAS_H_

#include <array>
#include <cstddef>
#include <cstdint>

#include "zectrix_epd.h"

struct ArtImage;  // art.h

enum class FontSize : uint8_t {
    kSmall = 0,  // UI and default body text
    kLarge,      // large body text
    kHuge,       // speed reading
    kTimer,      // tea timer countdown: digits and ':' only
};

// 1bpp framebuffer in the panel's native format (MSB first, 1 = white).
// Text is one byte per glyph: ASCII plus Windows-1251 for Cyrillic (see
// fonts.h). The y coordinate of text calls is the top of the text line.
class Canvas {
public:
    static constexpr int kWidth = ZECTRIX_EPD_PANEL_WIDTH;
    static constexpr int kHeight = ZECTRIX_EPD_PANEL_HEIGHT;
    static constexpr int kStride = kWidth / 8;

    void Clear(bool white = true);
    // Counts Clear() calls, so overlays (the clock) know if a new screen was drawn.
    uint32_t generation() const { return generation_; }
    void Pixel(int x, int y, bool black);
    bool GetPixel(int x, int y) const;
    void FillRect(int x, int y, int width, int height, bool black);
    void Rect(int x, int y, int width, int height, bool black = true);
    void HLine(int x, int y, int width, bool black = true);
    void VLine(int x, int y, int height, bool black = true);
    void Circle(int cx, int cy, int r, bool black = true, int thickness = 1);
    void FillCircle(int cx, int cy, int r, bool black = true);
    // Rounded rectangle; `thickness` 0 fills it.
    void RoundRect(int x, int y, int width, int height, int radius, bool black = true,
                   int thickness = 1);
    // Draws the black ink of a 1-bit image; `inverted` draws it white (on a
    // black background). Unset pixels are left as they are.
    void Bitmap(int x, int y, const ArtImage& image, bool inverted = false);

    // Draws ASCII text; returns the x after the last glyph.
    int Text(int x, int y, const char* text, FontSize size = FontSize::kSmall,
             bool inverted = false);
    int Char(int x, int y, char c, FontSize size = FontSize::kSmall, bool inverted = false);
    void TextCentered(int y, const char* text, FontSize size = FontSize::kSmall,
                      bool inverted = false);
    void TextRight(int right, int y, const char* text, FontSize size = FontSize::kSmall);

    static int LineHeight(FontSize size = FontSize::kSmall);
    static int CharWidth(char c, FontSize size = FontSize::kSmall);
    static int TextWidth(const char* text, FontSize size = FontSize::kSmall);
    static int TextWidth(const char* text, size_t length, FontSize size);

    // Copies a rect (x aligned down to 8) into a tightly packed buffer.
    size_t ExtractRect(int x, int y, int width, int height, uint8_t* out) const;

    uint8_t* data() { return pixels_.data(); }
    const uint8_t* data() const { return pixels_.data(); }
    size_t size() const { return pixels_.size(); }

private:
    std::array<uint8_t, ZECTRIX_EPD_1BPP_FRAME_BYTES> pixels_ = {};
    uint32_t generation_ = 0;
};

#endif  // READER_CANVAS_H_
