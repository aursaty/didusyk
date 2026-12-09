#include "canvas.h"

#include <algorithm>
#include <cstring>

#include "art.h"
#include "fonts.h"

namespace {

const FontData& FontFor(FontSize size) {
    switch (size) {
        case FontSize::kLarge:
            return kFontLarge;
        case FontSize::kHuge:
            return kFontHuge;
        case FontSize::kTimer:
            return kFontTimer;
        default:
            return kFontSmall;
    }
}

const FontGlyph& GlyphFor(const FontData& font, char c) {
    const unsigned char code = static_cast<unsigned char>(c);
    int index = -1;
    if (code >= 0x20 && code <= 0x7e) {
        index = code - 0x20;
    } else if (code >= 0x80) {
        index = 95 + (code - 0x80);
    }
    if (index < 0 || !font.glyphs[index].present) {
        index = '?' - 0x20;
    }
    return font.glyphs[index];
}

}  // namespace

void Canvas::Clear(bool white) {
    pixels_.fill(white ? 0xff : 0x00);
    ++generation_;
}

void Canvas::Pixel(int x, int y, bool black) {
    if (x < 0 || x >= kWidth || y < 0 || y >= kHeight) {
        return;
    }
    uint8_t& byte = pixels_[static_cast<size_t>(y) * kStride + x / 8];
    const uint8_t mask = static_cast<uint8_t>(1U << (7 - (x & 7)));
    if (black) {
        byte &= static_cast<uint8_t>(~mask);
    } else {
        byte |= mask;
    }
}

bool Canvas::GetPixel(int x, int y) const {
    if (x < 0 || x >= kWidth || y < 0 || y >= kHeight) {
        return false;
    }
    const uint8_t byte = pixels_[static_cast<size_t>(y) * kStride + x / 8];
    return (byte & (1U << (7 - (x & 7)))) == 0;
}

void Canvas::FillRect(int x, int y, int width, int height, bool black) {
    const int left = std::max(0, x);
    const int top = std::max(0, y);
    const int right = std::min(kWidth, x + width);
    const int bottom = std::min(kHeight, y + height);
    for (int py = top; py < bottom; ++py) {
        for (int px = left; px < right; ++px) {
            Pixel(px, py, black);
        }
    }
}

void Canvas::Rect(int x, int y, int width, int height, bool black) {
    HLine(x, y, width, black);
    HLine(x, y + height - 1, width, black);
    VLine(x, y, height, black);
    VLine(x + width - 1, y, height, black);
}

void Canvas::HLine(int x, int y, int width, bool black) {
    FillRect(x, y, width, 1, black);
}

void Canvas::VLine(int x, int y, int height, bool black) {
    FillRect(x, y, 1, height, black);
}

void Canvas::Circle(int cx, int cy, int r, bool black, int thickness) {
    const int outer = r * r;
    const int inner = (r - thickness) * (r - thickness);
    for (int y = -r; y <= r; ++y) {
        for (int x = -r; x <= r; ++x) {
            const int d = x * x + y * y;
            if (d <= outer && d > inner) {
                Pixel(cx + x, cy + y, black);
            }
        }
    }
}

void Canvas::FillCircle(int cx, int cy, int r, bool black) {
    for (int y = -r; y <= r; ++y) {
        for (int x = -r; x <= r; ++x) {
            if (x * x + y * y <= r * r) {
                Pixel(cx + x, cy + y, black);
            }
        }
    }
}

namespace {

// True if (px, py) lies inside a w x h rounded rectangle at the origin.
bool InRoundRect(int px, int py, int w, int h, int r) {
    if (px < 0 || py < 0 || px >= w || py >= h) {
        return false;
    }
    const int cx = px < r ? r - px : px >= w - r ? px - (w - r - 1) : 0;
    const int cy = py < r ? r - py : py >= h - r ? py - (h - r - 1) : 0;
    return cx == 0 || cy == 0 || cx * cx + cy * cy <= r * r;
}

}  // namespace

void Canvas::RoundRect(int x, int y, int width, int height, int radius, bool black,
                       int thickness) {
    radius = std::min({radius, width / 2, height / 2});
    const int t = thickness;
    for (int py = 0; py < height; ++py) {
        for (int px = 0; px < width; ++px) {
            if (!InRoundRect(px, py, width, height, radius)) {
                continue;
            }
            if (t > 0 && InRoundRect(px - t, py - t, width - 2 * t, height - 2 * t,
                                     std::max(0, radius - t))) {
                continue;  // interior of an outline
            }
            Pixel(x + px, y + py, black);
        }
    }
}

void Canvas::Bitmap(int x, int y, const ArtImage& image, bool inverted) {
    const int stride = (image.width + 7) / 8;
    for (int row = 0; row < image.height; ++row) {
        const uint8_t* bits = image.bits + row * stride;
        for (int column = 0; column < image.width; ++column) {
            if (bits[column / 8] & (0x80 >> (column & 7))) {
                Pixel(x + column, y + row, !inverted);
            }
        }
    }
}

int Canvas::Char(int x, int y, char c, FontSize size, bool inverted) {
    const FontData& font = FontFor(size);
    const FontGlyph& glyph = GlyphFor(font, c);
    if (inverted) {
        FillRect(x, y, glyph.advance, font.height, true);
    }
    const int stride = (glyph.width + 7) / 8;
    const uint8_t* bits = font.bitmaps + glyph.offset;
    for (int row = 0; row < font.height; ++row) {
        for (int column = 0; column < glyph.width; ++column) {
            if (bits[row * stride + column / 8] & (0x80 >> (column & 7))) {
                Pixel(x + glyph.left + column, y + row, !inverted);
            }
        }
    }
    return x + glyph.advance;
}

int Canvas::Text(int x, int y, const char* text, FontSize size, bool inverted) {
    if (text == nullptr) {
        return x;
    }
    for (const char* cursor = text; *cursor != '\0'; ++cursor) {
        x = Char(x, y, *cursor, size, inverted);
    }
    return x;
}

void Canvas::TextCentered(int y, const char* text, FontSize size, bool inverted) {
    Text((kWidth - TextWidth(text, size)) / 2, y, text, size, inverted);
}

void Canvas::TextRight(int right, int y, const char* text, FontSize size) {
    Text(right - TextWidth(text, size), y, text, size);
}

int Canvas::LineHeight(FontSize size) {
    return FontFor(size).height;
}

int Canvas::CharWidth(char c, FontSize size) {
    return GlyphFor(FontFor(size), c).advance;
}

int Canvas::TextWidth(const char* text, FontSize size) {
    return text == nullptr ? 0 : TextWidth(text, std::strlen(text), size);
}

int Canvas::TextWidth(const char* text, size_t length, FontSize size) {
    int width = 0;
    for (size_t i = 0; i < length; ++i) {
        width += CharWidth(text[i], size);
    }
    return width;
}

size_t Canvas::ExtractRect(int x, int y, int width, int height, uint8_t* out) const {
    const int stride = (width + 7) / 8;
    std::memset(out, 0xff, static_cast<size_t>(stride) * height);
    for (int row = 0; row < height; ++row) {
        for (int column = 0; column < width; ++column) {
            if (GetPixel(x + column, y + row)) {
                out[row * stride + column / 8] &=
                    static_cast<uint8_t>(~(1U << (7 - (column & 7))));
            }
        }
    }
    return static_cast<size_t>(stride) * height;
}
