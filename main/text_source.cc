#include "text_source.h"

#include <cstring>

#include "fonts.h"

namespace {

struct Replacement {
    uint32_t codepoint;
    const char* text;
};

// Fallbacks for characters the font has no glyph for.
constexpr Replacement kReplacements[] = {
    {0x00A0, " "},   {0x00AB, "\""},  {0x00BB, "\""},  {0x00B4, "'"},
    {0x00B7, "."},   {0x00D7, "x"},   {0x2010, "-"},   {0x2011, "-"},
    {0x2012, "-"},   {0x2013, "-"},   {0x2014, "--"},  {0x2015, "--"},
    {0x2018, "'"},   {0x2019, "'"},   {0x201A, "'"},   {0x201B, "'"},
    {0x201C, "\""},  {0x201D, "\""},  {0x201E, "\""},  {0x201F, "\""},
    {0x2022, "*"},   {0x2026, "..."}, {0x2032, "'"},   {0x2033, "\""},
    {0x2039, "<"},   {0x203A, ">"},   {0x2212, "-"},   {0x00A9, "(c)"},
    {0x00AE, "(R)"}, {0x2122, "TM"},  {0x00BD, "1/2"}, {0x00BC, "1/4"},
    {0x00BE, "3/4"}, {0x00B0, "o"},
};

// Strips accents from Latin-1 letters (U+00C0..U+00FF).
constexpr char kLatin1Base[] =
    "AAAAAAACEEEEIIII"   // C0-CF
    "DNOOOOOxOUUUUYTs"   // D0-DF
    "aaaaaaaceeeeiiii"   // E0-EF
    "dnooooo/ouuuuyty";  // F0-FF

void SetGlyphs(DecodedChar* out, const char* text) {
    const size_t length = std::strlen(text);
    std::memcpy(out->glyphs, text, length);
    out->length = static_cast<uint8_t>(length);
}

// Byte 0x80-0xFF whose glyph is `codepoint`, or 0.
uint8_t UpperGlyph(uint32_t codepoint) {
    if (codepoint == 0x02BC) {
        codepoint = 0x2019;  // Ukrainian apostrophe drawn as a right quote
    }
    for (int i = 0; i < 128; ++i) {
        if (kFontUpperUnicode[i] == codepoint) {
            return static_cast<uint8_t>(0x80 + i);
        }
    }
    return 0;
}

}  // namespace

DecodedChar DecodeChar(const uint8_t* data, size_t available) {
    DecodedChar out;
    if (available == 0) {
        out.bytes = 0;
        return out;
    }
    const uint8_t lead = data[0];
    if (lead < 0x80) {
        out.bytes = 1;
        if (lead == '\n') {
            out.kind = CharKind::kNewline;
        } else if (lead == ' ' || lead == '\t') {
            out.kind = CharKind::kSpace;
        } else if (lead >= 0x20 && lead < 0x7f) {
            out.kind = CharKind::kText;
            out.glyphs[0] = static_cast<char>(lead);
            out.length = 1;
        }
        return out;
    }

    int extra = 0;
    uint32_t codepoint = 0;
    if ((lead & 0xE0) == 0xC0) {
        extra = 1;
        codepoint = lead & 0x1F;
    } else if ((lead & 0xF0) == 0xE0) {
        extra = 2;
        codepoint = lead & 0x0F;
    } else if ((lead & 0xF8) == 0xF0) {
        extra = 3;
        codepoint = lead & 0x07;
    } else {
        out.bytes = 1;  // stray continuation byte
        return out;
    }
    if (available < static_cast<size_t>(extra) + 1) {
        out.bytes = static_cast<uint8_t>(available);
        return out;
    }
    for (int i = 1; i <= extra; ++i) {
        if ((data[i] & 0xC0) != 0x80) {
            out.bytes = static_cast<uint8_t>(i);
            return out;
        }
        codepoint = (codepoint << 6) | (data[i] & 0x3F);
    }
    out.bytes = static_cast<uint8_t>(extra + 1);

    if (codepoint == 0xFEFF || codepoint == 0x00AD || codepoint == 0x200B) {
        return out;  // BOM, soft hyphen, zero-width space
    }
    if (codepoint == 0x00A0 || codepoint == 0x2009 || codepoint == 0x202F ||
        (codepoint >= 0x2000 && codepoint <= 0x200A)) {
        out.kind = CharKind::kSpace;
        return out;
    }
    if (codepoint == 0x2028 || codepoint == 0x2029) {
        out.kind = CharKind::kNewline;
        return out;
    }
    out.kind = CharKind::kText;
    if (const uint8_t glyph = UpperGlyph(codepoint)) {
        out.glyphs[0] = static_cast<char>(glyph);
        out.length = 1;
        return out;
    }
    for (const Replacement& replacement : kReplacements) {
        if (replacement.codepoint == codepoint) {
            SetGlyphs(&out, replacement.text);
            return out;
        }
    }
    if (codepoint >= 0xC0 && codepoint <= 0xFF) {
        out.glyphs[0] = kLatin1Base[codepoint - 0xC0];
        out.length = 1;
        return out;
    }
    out.glyphs[0] = '?';
    out.length = 1;
    return out;
}

TextSource::~TextSource() {
    Close();
}

bool TextSource::Open(const std::string& path) {
    Close();
    file_ = std::fopen(path.c_str(), "rb");
    if (file_ == nullptr) {
        return false;
    }
    std::fseek(file_, 0, SEEK_END);
    size_ = static_cast<size_t>(std::ftell(file_));
    std::fseek(file_, 0, SEEK_SET);
    DetectReflow();
    return true;
}

void TextSource::Close() {
    if (file_ != nullptr) {
        std::fclose(file_);
        file_ = nullptr;
    }
    size_ = 0;
}

size_t TextSource::Read(size_t offset, size_t length, std::vector<uint8_t>* out) {
    out->clear();
    if (file_ == nullptr || offset >= size_) {
        return 0;
    }
    if (offset + length > size_) {
        length = size_ - offset;
    }
    out->resize(length);
    std::fseek(file_, static_cast<long>(offset), SEEK_SET);
    const size_t got = std::fread(out->data(), 1, length, file_);
    out->resize(got);
    return got;
}

size_t TextSource::AlignToChar(size_t offset) {
    std::vector<uint8_t> buffer;
    Read(offset, 4, &buffer);
    size_t skip = 0;
    while (skip < buffer.size() && (buffer[skip] & 0xC0) == 0x80) {
        ++skip;
    }
    return offset + skip;
}

void TextSource::DetectReflow() {
    std::vector<uint8_t> sample;
    // Skip the start of the file: titles and front matter are atypical.
    const size_t start = size_ > 32768 ? 8192 : 0;
    Read(start, 16384, &sample);
    int lines = 0;
    int blank_lines = 0;
    int long_lines = 0;
    size_t line_length = 0;
    for (uint8_t c : sample) {
        if (c == '\r') {
            continue;
        }
        if (c == '\n') {
            ++lines;
            if (line_length == 0) {
                ++blank_lines;
            } else if (line_length > 100) {
                ++long_lines;
            }
            line_length = 0;
        } else {
            ++line_length;
        }
    }
    const int text_lines = lines - blank_lines;
    // Hard-wrapped text: many short lines, few lines longer than ~100 chars.
    reflow_ = text_lines > 20 && long_lines * 10 < text_lines;
}
