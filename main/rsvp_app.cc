// Speed reading: words flash one chunk at a time at a fixed focus point
// (rapid serial visual presentation). Each chunk is a partial refresh of the
// word band only, so the panel's refresh time bounds the top speed; showing
// several words per flash raises the effective words per minute.

#include <algorithm>
#include <cstdio>
#include <vector>

#include "apps.h"
#include "esp_timer.h"
#include "library.h"
#include "settings.h"
#include "text_source.h"
#include "ui.h"

namespace {

constexpr char kWpmKey[] = "rsvp_wpm";
constexpr char kChunkKey[] = "rsvp_chunk";
constexpr int kMinWpm = 60;
constexpr int kMaxWpm = 3000;
constexpr int kMaxChunkWords = 5;

// Finer steps at low speed, coarser at high speed.
int WpmStep(int wpm, bool up) {
    const int edge = up ? wpm : wpm - 1;
    return edge >= 1000 ? 250 : edge >= 500 ? 100 : 25;
}

constexpr int kBandTop = 100;      // word band, refreshed per chunk
constexpr int kBandHeight = 80;
constexpr int kFocusX = 165;       // fixed focus (ORP) column
constexpr int kStatusY = 214;

struct Word {
    std::string text;
    size_t start = 0;
    size_t end = 0;
    bool paragraph = false;  // first word of a paragraph
};

// Sequential word tokenizer over a TextSource with a sliding window.
class WordStream {
public:
    explicit WordStream(TextSource& source) : source_(source) {}

    // Reads the word starting at or after `pos`.
    bool Next(size_t pos, Word* word) {
        int newlines = 0;
        word->text.clear();
        while (true) {
            if (!EnsureWindow(pos)) {
                return !word->text.empty() && Finish(word, pos);
            }
            const size_t index = pos - base_;
            const DecodedChar d = DecodeChar(buffer_.data() + index, buffer_.size() - index);
            if (d.bytes == 0) {
                return !word->text.empty() && Finish(word, pos);
            }
            const bool boundary = d.kind == CharKind::kSpace || d.kind == CharKind::kNewline;
            if (word->text.empty()) {
                if (d.kind == CharKind::kNewline) {
                    ++newlines;
                }
                if (d.kind == CharKind::kText) {
                    word->start = pos;
                    word->paragraph = newlines >= (source_.reflow() ? 2 : 1);
                    word->text.append(d.glyphs, d.length);
                }
            } else if (boundary) {
                return Finish(word, pos);
            } else if (d.kind == CharKind::kText) {
                word->text.append(d.glyphs, d.length);
            }
            pos += d.bytes;
        }
    }

    // Returns the start offset of the word `count` words before `pos`.
    size_t Back(size_t pos, int count) {
        if (pos == 0) {
            return 0;
        }
        const size_t span = static_cast<size_t>(count) * 24 + 64;
        size_t from = pos > span ? source_.AlignToChar(pos - span) : 0;
        std::vector<size_t> starts;
        Word word;
        size_t cursor = from;
        while (cursor < pos && Next(cursor, &word) && word.start < pos) {
            starts.push_back(word.start);
            cursor = word.end;
        }
        // The first word of the window may be cut; skip it when possible.
        if (from > 0 && starts.size() > static_cast<size_t>(count)) {
            starts.erase(starts.begin());
        }
        if (starts.empty()) {
            return from;
        }
        const size_t index = starts.size() > static_cast<size_t>(count)
                                 ? starts.size() - static_cast<size_t>(count)
                                 : 0;
        return starts[index];
    }

private:
    bool Finish(Word* word, size_t end) {
        word->end = end;
        return true;
    }

    bool EnsureWindow(size_t pos) {
        if (pos >= source_.size()) {
            return false;
        }
        // Keep at least 8 bytes of look-ahead for UTF-8 sequences.
        if (pos < base_ || pos + 8 > base_ + buffer_.size()) {
            base_ = pos;
            source_.Read(base_, 4096, &buffer_);
        }
        return pos - base_ < buffer_.size();
    }

    TextSource& source_;
    std::vector<uint8_t> buffer_;
    size_t base_ = 0;
};

struct Chunk {
    std::string text;
    std::string first;  // first word, used for focus alignment
    size_t start = 0;
    size_t end = 0;
    int words = 0;
    float weight = 1.0f;  // display time multiplier
};

// Glyph bytes (Windows-1251) used for pause timing.
constexpr char kEllipsis = '\x85';
constexpr char kRightQuote = '\x94';
constexpr char kRightGuillemet = '\xbb';

bool IsSentenceEnd(char c) {
    return c == '.' || c == '!' || c == '?' || c == kEllipsis;
}

bool IsClosingQuote(char c) {
    return c == '"' || c == ')' || c == kRightQuote || c == kRightGuillemet;
}

bool ReadChunk(WordStream& stream, size_t pos, int max_words, Chunk* chunk) {
    *chunk = Chunk();
    Word word;
    while (chunk->words < max_words && stream.Next(pos, &word)) {
        if (chunk->words > 0 && word.paragraph) {
            break;  // never join words across paragraphs
        }
        if (chunk->words == 0) {
            chunk->start = word.start;
            chunk->first = word.text;
            chunk->weight = word.paragraph ? 1.6f : 1.0f;
        } else {
            chunk->text.push_back(' ');
        }
        chunk->text += word.text;
        chunk->end = word.end;
        ++chunk->words;
        pos = word.end;
        const char last = word.text.back();
        if (IsSentenceEnd(last) || IsClosingQuote(last) || last == ':' || last == ';' ||
            last == ',') {
            break;  // punctuation ends a chunk
        }
    }
    if (chunk->words == 0) {
        return false;
    }
    const char last = chunk->text.back();
    const char before = chunk->text.size() > 1 ? chunk->text[chunk->text.size() - 2] : ' ';
    if (IsSentenceEnd(last) || (IsClosingQuote(last) && IsSentenceEnd(before))) {
        chunk->weight += 1.0f;
    } else if (last == ',' || last == ';' || last == ':') {
        chunk->weight += 0.5f;
    }
    if (chunk->words == 1) {
        // Short words are recognised faster, long ones need more time.
        const size_t letters = chunk->text.size();
        if (letters <= 3) {
            chunk->weight -= 0.35f;
        } else if (letters <= 5) {
            chunk->weight -= 0.15f;
        } else if (letters > 9) {
            chunk->weight += 0.3f;
        }
    }
    return true;
}

// Optimal recognition point: slightly left of the word centre.
size_t FocusIndex(const std::string& word) {
    const size_t n = word.size();
    if (n <= 1) return 0;
    if (n <= 5) return 1;
    if (n <= 9) return 2;
    if (n <= 13) return 3;
    return 4;
}

void DrawFrame(Canvas& canvas, const std::string& title) {
    canvas.Clear();
    ui::DrawHeader(canvas, title.c_str());
    const int top = kBandTop - 6;
    const int bottom = kBandTop + kBandHeight + 5;
    canvas.HLine(ui::kMargin, top, Canvas::kWidth - 2 * ui::kMargin);
    canvas.HLine(ui::kMargin, bottom, Canvas::kWidth - 2 * ui::kMargin);
    canvas.FillRect(kFocusX - 1, top - 10, 3, 10, true);
    canvas.FillRect(kFocusX - 1, bottom + 1, 3, 10, true);
}

void DrawChunk(Canvas& canvas, const Chunk& chunk) {
    canvas.FillRect(0, kBandTop, Canvas::kWidth, kBandHeight, false);
    const int max_width = Canvas::kWidth - 2 * ui::kMargin;
    FontSize font = FontSize::kHuge;
    if (Canvas::TextWidth(chunk.text.c_str(), font) > max_width) {
        font = FontSize::kLarge;
    }
    if (Canvas::TextWidth(chunk.text.c_str(), font) > max_width) {
        font = FontSize::kSmall;
    }
    const int text_height = Canvas::LineHeight(font);
    const int y = kBandTop + (kBandHeight - text_height) / 2;
    const std::string& word = chunk.first;
    const size_t focus = FocusIndex(word);
    const int prefix = Canvas::TextWidth(word.c_str(), focus, font);
    const int focus_width = Canvas::CharWidth(word[focus], font);
    int x = kFocusX - prefix - focus_width / 2;
    // Keep the whole chunk on screen.
    const int total = Canvas::TextWidth(chunk.text.c_str(), font);
    x = std::clamp(x, ui::kMargin, Canvas::kWidth - ui::kMargin - total);
    canvas.Text(x, y, chunk.text.c_str(), font);
    // Underline the focus letter of the first word.
    canvas.FillRect(x + prefix, y + text_height + 2, focus_width, 3, true);
}

void DrawStatus(Canvas& canvas, bool playing, int wpm, int chunk_words, size_t pos,
                size_t size, int panel_ms) {
    canvas.FillRect(0, kStatusY - 4, Canvas::kWidth, Canvas::kHeight - kStatusY + 4, false);
    const int percent = size > 0 ? static_cast<int>(pos * 100 / size) : 0;
    char line[64];
    std::snprintf(line, sizeof(line), "%s   %d wpm   %d word%s/flash   %d%%",
                  playing ? "PLAYING" : "PAUSED", wpm, chunk_words, chunk_words > 1 ? "s" : "",
                  percent);
    canvas.TextCentered(kStatusY, line);
    const int bar = Canvas::kWidth - 2 * ui::kMargin;
    canvas.Rect(ui::kMargin, kStatusY + 22, bar, 6);
    canvas.FillRect(ui::kMargin, kStatusY + 22, bar * percent / 100, 6, true);
    if (panel_ms > 0 && !playing) {
        std::snprintf(line, sizeof(line), "panel refresh ~%d ms (max ~%d wpm at %d/flash)",
                      panel_ms, 60000 * chunk_words / std::max(panel_ms, 1), chunk_words);
        canvas.TextCentered(kStatusY + 34, line);
    }
    ui::DrawFooter(canvas, playing ? "OK pause  UP faster  DN slower"
                                   : "OK play  UP/DN -/+10 words  hold OK menu  hold UP close");
}

}  // namespace

ReadMode RunRsvpApp(const std::string& path) {
    TextSource source;
    if (!source.Open(path)) {
        ui::Message("Speed reading", {"Cannot open " + path});
        return ReadMode::kExit;
    }
    WordStream stream(source);
    const std::string title = library::DisplayName(path);
    int wpm = std::clamp(static_cast<int>(settings::GetInt(kWpmKey, 250)), kMinWpm, kMaxWpm);
    int chunk_words = std::clamp(static_cast<int>(settings::GetInt(kChunkKey, 1)), 1,
                                  kMaxChunkWords);

    size_t position = settings::GetBookPosition(path);
    if (position >= source.size()) {
        position = 0;
    }
    position = source.AlignToChar(position);

    ui::SetPowerOffHook([&]() { settings::SetBookPosition(path, position); });
    Display& display = Display::Get();
    Canvas& canvas = display.canvas();
    display.SetFullRefreshInterval(40);

    ReadMode result = ReadMode::kExit;
    bool playing = false;
    bool redraw_all = true;
    Refresh frame_refresh = Refresh::kAuto;
    int panel_ms = 0;
    int shown_since_save = 0;
    Chunk chunk;
    if (!ReadChunk(stream, position, chunk_words, &chunk)) {
        position = 0;
        ReadChunk(stream, position, chunk_words, &chunk);
    }
    Board::Get().DrainButtons();

    while (true) {
        position = chunk.start;
        TickType_t wait = portMAX_DELAY;
        if (redraw_all) {
            DrawFrame(canvas, title);
            DrawChunk(canvas, chunk);
            DrawStatus(canvas, playing, wpm, chunk_words, position, source.size(), panel_ms);
            display.Show(frame_refresh);
            frame_refresh = Refresh::kAuto;
            redraw_all = false;
        }
        if (playing) {
            const int64_t start = esp_timer_get_time();
            DrawChunk(canvas, chunk);
            const int took = display.Show(Refresh::kFast);
            if (took > 0) {
                panel_ms = panel_ms == 0 ? took : (panel_ms * 7 + took) / 8;
            }
            const int interval =
                static_cast<int>(60000.0f / wpm * chunk.words * chunk.weight);
            const int elapsed = static_cast<int>((esp_timer_get_time() - start) / 1000);
            wait = pdMS_TO_TICKS(std::max(1, interval - elapsed));
            if (++shown_since_save >= 30) {
                settings::SetBookPosition(path, position);
                shown_since_save = 0;
            }
        }

        ButtonEvent event;
        if (!ui::WaitButton(&event, wait)) {
            // Timer expired: advance to the next chunk.
            Chunk next;
            if (ReadChunk(stream, chunk.end, chunk_words, &next)) {
                chunk = next;
            } else {
                playing = false;
                redraw_all = true;
                settings::SetBookPosition(path, position);
                ui::Message("Speed reading", {"End of book."});
            }
            continue;
        }

        if (event.action == ButtonAction::kClick) {
            if (event.button == Button::kOk) {
                playing = !playing;
                if (!playing) {
                    settings::SetBookPosition(path, position);
                    DrawStatus(canvas, false, wpm, chunk_words, position, source.size(), panel_ms);
                    display.Show(Refresh::kAuto);
                } else {
                    DrawStatus(canvas, true, wpm, chunk_words, position, source.size(), 0);
                    display.Show(Refresh::kFast);
                }
                continue;
            }
            const bool up = event.button == Button::kUp;
            if (playing) {
                wpm = std::clamp(wpm + (up ? 1 : -1) * WpmStep(wpm, up), kMinWpm, kMaxWpm);
                settings::SetInt(kWpmKey, wpm);
                DrawStatus(canvas, true, wpm, chunk_words, position, source.size(), 0);
                // The next chunk refresh carries the status change along.
            } else {
                size_t target = up ? stream.Back(chunk.start, 10) : chunk.start;
                if (!up) {
                    Word word;
                    for (int i = 0; i < 10 && stream.Next(target, &word); ++i) {
                        target = word.end;
                    }
                }
                Chunk moved;
                if (ReadChunk(stream, target, chunk_words, &moved)) {
                    chunk = moved;
                }
                DrawChunk(canvas, chunk);
                DrawStatus(canvas, false, wpm, chunk_words, chunk.start, source.size(), panel_ms);
                display.Show(Refresh::kFast);
            }
        } else if (event.action == ButtonAction::kLongPress) {
            if (event.button == Button::kUp) {
                break;
            } else if (event.button == Button::kOk) {
                playing = false;
                settings::SetBookPosition(path, position);
                char wpm_text[16];
                std::snprintf(wpm_text, sizeof(wpm_text), "%d", wpm);
                char chunk_text[8];
                std::snprintf(chunk_text, sizeof(chunk_text), "%d", chunk_words);
                const int choice = ui::Menu("Speed reading",
                                            {{"Resume", ""},
                                             {"Switch to page reading", ""},
                                             {"Faster", wpm_text},
                                             {"Slower", wpm_text},
                                             {"Words per flash", chunk_text},
                                             {"Back one paragraph", ""},
                                             {"Go to beginning", ""},
                                             {"Close book", ""}});
                redraw_all = true;
                if (choice == 1) {
                    result = ReadMode::kPages;
                    break;
                } else if (choice == 2 || choice == 3) {
                    const bool faster = choice == 2;
                    wpm = std::clamp(wpm + (faster ? 1 : -1) * 2 * WpmStep(wpm, faster), kMinWpm,
                                     kMaxWpm);
                    settings::SetInt(kWpmKey, wpm);
                } else if (choice == 4) {
                    chunk_words = chunk_words % kMaxChunkWords + 1;
                    settings::SetInt(kChunkKey, chunk_words);
                    ReadChunk(stream, chunk.start, chunk_words, &chunk);
                } else if (choice == 5) {
                    // Walk back until a paragraph start.
                    size_t target = chunk.start;
                    for (int i = 0; i < 400 && target > 0; ++i) {
                        target = stream.Back(target, 1);
                        Word word;
                        if (stream.Next(target, &word) && word.paragraph && word.start < chunk.start) {
                            break;
                        }
                    }
                    ReadChunk(stream, target, chunk_words, &chunk);
                } else if (choice == 6) {
                    ReadChunk(stream, 0, chunk_words, &chunk);
                } else if (choice == 7 || choice == ui::kMenuBack) {
                    break;
                }
            }
        }
    }
    settings::SetBookPosition(path, position);
    ui::SetPowerOffHook(nullptr);
    return result;
}
