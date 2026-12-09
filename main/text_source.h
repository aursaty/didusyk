#ifndef READER_TEXT_SOURCE_H_
#define READER_TEXT_SOURCE_H_

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

enum class CharKind : uint8_t {
    kText = 0,
    kSpace,
    kNewline,
    kIgnore,
};

struct DecodedChar {
    CharKind kind = CharKind::kIgnore;
    uint8_t bytes = 1;     // UTF-8 bytes consumed
    uint8_t length = 0;    // number of glyph bytes
    char glyphs[4] = {};   // glyph bytes: ASCII or Windows-1251 (see fonts.h)
};

// Decodes one UTF-8 sequence and maps it onto the font's one-byte glyph set.
DecodedChar DecodeChar(const uint8_t* data, size_t available);

// Random-access reader over a plain text book stored on flash.
class TextSource {
public:
    ~TextSource();

    bool Open(const std::string& path);
    void Close();
    bool is_open() const { return file_ != nullptr; }
    size_t size() const { return size_; }

    // True when single newlines are soft wraps (Project Gutenberg style)
    // and only blank lines separate paragraphs.
    bool reflow() const { return reflow_; }

    // Reads up to `length` bytes at `offset` into `out`.
    size_t Read(size_t offset, size_t length, std::vector<uint8_t>* out);

    // Moves an offset forward to the start of a UTF-8 sequence.
    size_t AlignToChar(size_t offset);

private:
    void DetectReflow();

    FILE* file_ = nullptr;
    size_t size_ = 0;
    bool reflow_ = false;
};

#endif  // READER_TEXT_SOURCE_H_
