#include <algorithm>
#include <cstdio>
#include <memory>
#include <vector>

#include "apps.h"
#include "library.h"
#include "settings.h"
#include "text_source.h"
#include "ui.h"

namespace {

constexpr char kFontScaleKey[] = "font_scale";
constexpr char kSpacingKey[] = "line_space";
constexpr int kTextTop = 10;
constexpr int kStatusHeight = 18;
constexpr size_t kWindowBytes = 8192;

struct Line {
    std::string text;
    int y = 0;
    bool justify = false;
};

struct Page {
    size_t start = 0;
    size_t end = 0;
    std::vector<Line> lines;
};

class Paginator {
public:
    Paginator(TextSource& source, FontSize font, int spacing)
        : source_(source), font_(font) {
        font_height_ = Canvas::LineHeight(font);
        line_height_ = font_height_ + spacing * font_height_ / 18;
        paragraph_gap_ = line_height_ / 3;
        width_ = Canvas::kWidth - 2 * ui::kMargin;
        bottom_ = Canvas::kHeight - kStatusHeight - 4;
    }

    Page Layout(size_t start) {
        Page page;
        page.start = start;
        source_.Read(start, kWindowBytes, &buffer_);
        const size_t length = buffer_.size();
        const bool eof = start + length >= source_.size();
        const uint8_t* data = buffer_.data();
        size_t pos = 0;
        int y = kTextTop;
        bool last_empty = true;  // suppresses blank lines at the page top

        while (y + font_height_ <= bottom_) {
            // Lines never start with whitespace.
            while (pos < length) {
                const DecodedChar d = DecodeChar(data + pos, length - pos);
                if (d.kind != CharKind::kSpace && d.kind != CharKind::kIgnore) {
                    break;
                }
                pos += d.bytes;
            }
            if (pos >= length) {
                break;
            }

            const size_t line_start = pos;
            std::string line;
            int line_width = 0;
            int space_index = -1;
            size_t resume = 0;
            bool paragraph_end = false;

            while (true) {
                if (pos >= length) {
                    paragraph_end = true;
                    break;
                }
                DecodedChar d = DecodeChar(data + pos, length - pos);
                if (d.kind == CharKind::kIgnore) {
                    pos += d.bytes;
                    continue;
                }
                if (d.kind == CharKind::kNewline) {
                    if (!source_.reflow()) {
                        pos += d.bytes;
                        paragraph_end = true;
                        break;
                    }
                    // Soft-wrapped text: a blank line or an indented line
                    // starts a new paragraph; a lone newline is a space.
                    size_t scan = pos + d.bytes;
                    int newlines = 1;
                    bool indented = false;
                    while (scan < length) {
                        const DecodedChar next = DecodeChar(data + scan, length - scan);
                        if (next.kind == CharKind::kNewline) {
                            ++newlines;
                            indented = false;
                        } else if (next.kind == CharKind::kSpace) {
                            indented = true;
                        } else if (next.kind != CharKind::kIgnore) {
                            break;
                        }
                        scan += next.bytes;
                    }
                    if (newlines >= 2 || indented) {
                        pos = scan;
                        paragraph_end = true;
                        break;
                    }
                    d.kind = CharKind::kSpace;
                }
                if (d.kind == CharKind::kSpace) {
                    if (!line.empty() && line.back() != ' ') {
                        space_index = static_cast<int>(line.size());
                        resume = pos + d.bytes;
                        line.push_back(' ');
                        line_width += Canvas::CharWidth(' ', font_);
                    }
                    pos += d.bytes;
                    continue;
                }
                const int char_width = Canvas::TextWidth(d.glyphs, d.length, font_);
                if (line_width + char_width > width_) {
                    if (space_index > 0) {
                        line.resize(space_index);
                        pos = resume;
                    } else if (line.empty()) {
                        line.append(d.glyphs, d.length);
                        pos += d.bytes;
                    }
                    break;
                }
                line.append(d.glyphs, d.length);
                line_width += char_width;
                pos += d.bytes;
            }

            if (!eof && pos >= length && !page.lines.empty()) {
                pos = line_start;  // incomplete line at window end: next page
                break;
            }
            while (!line.empty() && line.back() == ' ') {
                line.pop_back();
            }
            if (line.empty() && last_empty) {
                continue;
            }
            last_empty = line.empty();
            page.lines.push_back({line, y, !paragraph_end});
            y += line_height_ + (paragraph_end ? paragraph_gap_ : 0);
        }
        page.end = std::min(source_.size(), start + pos);
        if (page.end <= start && start < source_.size()) {
            page.end = start + 1;  // always make progress
        }
        return page;
    }

    // Finds the start of the page that ends at `start`. Lays out pages from
    // the nearest earlier paragraph boundary.
    size_t Previous(size_t start) {
        if (start == 0) {
            return 0;
        }
        constexpr size_t look_back = 4000;
        size_t from = start > look_back ? start - look_back : 0;
        if (from > 0) {
            source_.Read(from, start - from, &buffer_);
            size_t boundary = 0;
            // A paragraph boundary is one newline (or a blank line when the
            // text is soft-wrapped); CR bytes from CRLF files are skipped.
            int newlines = 0;
            for (size_t i = 0; i < buffer_.size(); ++i) {
                const uint8_t c = buffer_[i];
                if (c == '\n') {
                    ++newlines;
                } else if (c != '\r' && c != ' ' && c != '\t') {
                    if (newlines >= (source_.reflow() ? 2 : 1)) {
                        boundary = i;
                        break;
                    }
                    newlines = 0;
                }
            }
            from = source_.AlignToChar(from + boundary);
        }
        size_t candidate = from;
        while (candidate < start) {
            const Page page = Layout(candidate);
            if (page.end >= start) {
                return candidate;
            }
            candidate = page.end;
        }
        return from;
    }

    FontSize font() const { return font_; }

private:
    TextSource& source_;
    std::vector<uint8_t> buffer_;
    FontSize font_;
    int font_height_;
    int line_height_;
    int paragraph_gap_;
    int width_;
    int bottom_;
};

void DrawLine(Canvas& canvas, const Line& line, FontSize font) {
    const int width = Canvas::kWidth - 2 * ui::kMargin;
    int x = ui::kMargin;
    const int gaps = static_cast<int>(std::count(line.text.begin(), line.text.end(), ' '));
    const int extra = width - Canvas::TextWidth(line.text.c_str(), font);
    // Justify unless the line ends a paragraph or would look too stretched.
    const bool justify = line.justify && gaps > 0 && extra < width / 4;
    int gap_index = 0;
    for (char c : line.text) {
        if (c == ' ' && justify) {
            x += Canvas::CharWidth(' ', font);
            x += extra * (gap_index + 1) / gaps - extra * gap_index / gaps;
            ++gap_index;
            continue;
        }
        x = canvas.Char(x, line.y, c, font);
    }
}

void DrawPage(Canvas& canvas, const Page& page, const std::string& title, size_t size,
              FontSize font) {
    canvas.Clear();
    for (const Line& line : page.lines) {
        DrawLine(canvas, line, font);
    }
    const int y = Canvas::kHeight - kStatusHeight;
    const int percent = size > 0 ? static_cast<int>(page.start * 100 / size) : 0;
    char right[16];
    std::snprintf(right, sizeof(right), "%d%%", percent);
    canvas.HLine(ui::kMargin, y, (Canvas::kWidth - 2 * ui::kMargin) * percent / 100);
    canvas.HLine(ui::kMargin, y + 1, (Canvas::kWidth - 2 * ui::kMargin) * percent / 100);
    // Clock just left of the percentage.
    const int clock_x = Canvas::kWidth - ui::kMargin - Canvas::TextWidth(right) - 14 -
                        ui::ClockWidth();
    ui::DrawClock(canvas, clock_x, y + 2);
    std::string label = title;
    while (!label.empty() &&
           Canvas::TextWidth(label.c_str()) > clock_x - ui::kMargin - 12) {
        label.pop_back();
    }
    canvas.Text(ui::kMargin, y + 2, label.c_str());
    canvas.TextRight(Canvas::kWidth - ui::kMargin, y + 2, right);
}

}  // namespace

ReadMode RunReaderApp(const std::string& path) {
    TextSource source;
    if (!source.Open(path)) {
        ui::Message("Reader", {"Cannot open " + path});
        return ReadMode::kExit;
    }
    const std::string title = library::DisplayName(path);
    size_t position = settings::GetBookPosition(path);
    if (position >= source.size()) {
        position = 0;
    }
    position = source.AlignToChar(position);

    ui::SetPowerOffHook([&]() { settings::SetBookPosition(path, position); });
    Display::Get().SetFullRefreshInterval(8);
    ReadMode result = ReadMode::kExit;
    bool relayout = true;
    std::unique_ptr<Paginator> paginator;
    std::vector<size_t> history;
    Refresh refresh = Refresh::kFull;
    Board::Get().DrainButtons();

    while (true) {
        if (relayout) {
            paginator = std::make_unique<Paginator>(
                source,
                settings::GetInt(kFontScaleKey, 1) == 2 ? FontSize::kLarge : FontSize::kSmall,
                settings::GetInt(kSpacingKey, 3));
            history.clear();
            relayout = false;
        }
        const Page page = paginator->Layout(position);
        DrawPage(Display::Get().canvas(), page, title, source.size(), paginator->font());
        Display::Get().Show(refresh);
        refresh = Refresh::kAuto;
        settings::SetBookPosition(path, position);

        ButtonEvent event;
        ui::WaitButton(&event);
        if (event.action == ButtonAction::kClick) {
            if (event.button == Button::kDown) {
                if (page.end < source.size()) {
                    history.push_back(position);
                    position = page.end;
                }
            } else if (event.button == Button::kUp) {
                if (!history.empty()) {
                    position = history.back();
                    history.pop_back();
                } else {
                    position = paginator->Previous(position);
                }
            } else {
                const int choice = ui::Menu(
                    "Book",
                    {{"Continue reading", ""},
                     {"Switch to speed reading", ""},
                     {"Font size", settings::GetInt(kFontScaleKey, 1) == 1 ? "small" : "large"},
                     {"Line spacing", settings::GetInt(kSpacingKey, 3) <= 1   ? "tight"
                                      : settings::GetInt(kSpacingKey, 3) <= 3 ? "normal"
                                                                              : "wide"},
                     {"Jump to 25%", ""},
                     {"Jump to 50%", ""},
                     {"Jump to 75%", ""},
                     {"Go to beginning", ""},
                     {"Close book", ""}});
                refresh = Refresh::kFull;
                if (choice == 1) {
                    result = ReadMode::kSpeed;
                    break;
                } else if (choice == 2) {
                    settings::SetInt(kFontScaleKey, settings::GetInt(kFontScaleKey, 1) == 1 ? 2 : 1);
                    relayout = true;
                } else if (choice == 3) {
                    const int spacing = settings::GetInt(kSpacingKey, 3);
                    settings::SetInt(kSpacingKey, spacing <= 1 ? 3 : spacing <= 3 ? 6 : 1);
                    relayout = true;
                } else if (choice >= 4 && choice <= 6) {
                    const size_t jump = source.size() * static_cast<size_t>(choice - 3) / 4;
                    // Start at the next paragraph after the target.
                    position = paginator->Previous(paginator->Layout(source.AlignToChar(jump)).end);
                    history.clear();
                } else if (choice == 7) {
                    position = 0;
                    history.clear();
                } else if (choice == 8 || choice == ui::kMenuBack) {
                    break;
                }
            }
        } else if (event.action == ButtonAction::kLongPress) {
            if (event.button == Button::kUp) {
                break;
            } else if (event.button == Button::kOk) {
                refresh = Refresh::kFull;  // clear ghosting
            }
        }
    }
    settings::SetBookPosition(path, position);
    ui::SetPowerOffHook(nullptr);
    return result;
}
