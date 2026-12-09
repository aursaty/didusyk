#include "text_input.h"

#include <array>
#include <cstring>
#include <vector>

#include "ui.h"

namespace {

enum class Special : uint8_t { kNone = 0, kShift, kSymbols, kLanguage, kSpace, kDelete, kDone, kCancel };

struct Key {
    char c;
    Special special;
    const char* label;
};

constexpr int kColumns = 10;
constexpr int kControlKeys = 7;
constexpr int kKeyWidth = 38;
constexpr int kKeyHeight = 30;
constexpr int kGridLeft = (Canvas::kWidth - kColumns * kKeyWidth) / 2;
constexpr int kGridTop = 104;

enum Layout { kLatin = 0, kLatinUpper, kSymbols, kCyrillic, kCyrillicUpper };

// Cyrillic is Ukrainian in Windows-1251, the font's encoding (see fonts.h).
constexpr const char* kLayouts[5] = {
    "1234567890qwertyuiopasdfghjkl-zxcvbnm._@",
    "1234567890QWERTYUIOPASDFGHJKL-ZXCVBNM._@",
    "!\"#$%&'()*+,/:;<=>?[\\]^`{|}~         ",
    "\xE0\xE1\xE2\xE3\xB4\xE4\xE5\xBA\xE6\xE7\xE8\xB3\xBF\xE9\xEA\xEB\xEC\xED\xEE\xEF"
    "\xF0\xF1\xF2\xF3\xF4\xF5\xF6\xF7\xF8\xF9\xFC\xFE\xFF" "'-.,!?",
    "\xC0\xC1\xC2\xC3\xA5\xC4\xC5\xAA\xC6\xC7\xC8\xB2\xAF\xC9\xCA\xCB\xCC\xCD\xCE\xCF"
    "\xD0\xD1\xD2\xD3\xD4\xD5\xD6\xD7\xD8\xD9\xDC\xDE\xDF" "'-.,!?",
};

bool IsCyrillic(int layout) {
    return layout == kCyrillic || layout == kCyrillicUpper;
}

// Builds the key list for a layout: 4 rows of characters plus a control row.
std::vector<Key> BuildKeys(int layout) {
    std::vector<Key> keys;
    const char* chars = kLayouts[layout];
    for (size_t i = 0; i < 40; ++i) {
        const char c = i < std::strlen(chars) ? chars[i] : ' ';
        keys.push_back({c, Special::kNone, nullptr});
    }
    const char* shift = layout == kLatinUpper       ? "abc"
                        : layout == kCyrillic      ? "\xC0\xC1\xC2"
                        : layout == kCyrillicUpper ? "\xE0\xE1\xE2"
                                                   : "ABC";
    keys.push_back({0, Special::kShift, shift});
    keys.push_back({0, Special::kSymbols, layout == kSymbols ? "abc" : "#+="});
    keys.push_back({0, Special::kLanguage, IsCyrillic(layout) ? "abc" : "\xE0\xE1\xE2"});
    keys.push_back({0, Special::kSpace, "space"});
    keys.push_back({0, Special::kDelete, "del"});
    keys.push_back({0, Special::kDone, "OK"});
    keys.push_back({0, Special::kCancel, "esc"});
    return keys;
}

// Control row keys are wider: seven keys span the ten columns.
void KeyRect(int index, int* x, int* y, int* w) {
    if (index < 40) {
        *x = kGridLeft + (index % kColumns) * kKeyWidth;
        *y = kGridTop + (index / kColumns) * kKeyHeight;
        *w = kKeyWidth;
        return;
    }
    const int slot = index - 40;
    const int total = kColumns * kKeyWidth;
    *x = kGridLeft + slot * total / kControlKeys;
    *y = kGridTop + 4 * kKeyHeight;
    *w = (slot + 1) * total / kControlKeys - slot * total / kControlKeys;
}

}  // namespace

bool TextInput(const char* title, const char* prompt, std::string* text, bool cyrillic) {
    Canvas& canvas = Display::Get().canvas();
    int layout = cyrillic ? kCyrillic : kLatin;
    int alphabet = layout;  // layout the symbols key returns to
    int selected = 10;  // 'q'
    std::vector<Key> keys = BuildKeys(layout);
    bool first = true;
    Board::Get().DrainButtons();

    while (true) {
        canvas.Clear();
        ui::DrawHeader(canvas, title);
        canvas.Text(ui::kMargin, ui::kHeaderHeight + 8, prompt);

        // Text field showing the tail of the text if it is long.
        const int field_y = ui::kHeaderHeight + 32;
        canvas.Rect(ui::kMargin - 4, field_y, Canvas::kWidth - 2 * ui::kMargin + 8, 26);
        std::string shown = *text;
        const int field_width = Canvas::kWidth - 2 * ui::kMargin - 12;
        while (!shown.empty() && Canvas::TextWidth(shown.c_str()) > field_width) {
            shown.erase(0, 1);
        }
        const int cursor_x = canvas.Text(ui::kMargin, field_y + 5, shown.c_str());
        canvas.FillRect(cursor_x + 1, field_y + 4, 2, 18, true);

        for (int i = 0; i < static_cast<int>(keys.size()); ++i) {
            int x, y, w;
            KeyRect(i, &x, &y, &w);
            const bool active = i == selected;
            if (active) {
                canvas.FillRect(x + 1, y + 1, w - 2, kKeyHeight - 2, true);
            } else {
                canvas.Rect(x + 1, y + 1, w - 2, kKeyHeight - 2);
            }
            char label_buffer[2] = {keys[i].c, 0};
            const char* label = keys[i].label != nullptr ? keys[i].label : label_buffer;
            const int lw = Canvas::TextWidth(label);
            canvas.Text(x + (w - lw) / 2, y + 7, label, FontSize::kSmall, active);
        }
        ui::DrawFooter(canvas, "UP/DN key  OK type  hold OK row  hold UP back");
        Display::Get().Show(first ? Refresh::kAuto : Refresh::kFast);
        first = false;

        ButtonEvent event;
        ui::WaitButton(&event);
        const int count = static_cast<int>(keys.size());
        if (event.action == ButtonAction::kClick) {
            if (event.button == Button::kUp) {
                selected = (selected + count - 1) % count;
            } else if (event.button == Button::kDown) {
                selected = (selected + 1) % count;
            } else {
                const Key& key = keys[selected];
                switch (key.special) {
                    case Special::kNone:
                        if (key.c != ' ' || layout != kSymbols) {
                            text->push_back(key.c);
                        }
                        break;
                    case Special::kShift:
                        layout = layout == kLatin        ? kLatinUpper
                                 : layout == kCyrillic   ? kCyrillicUpper
                                 : layout == kCyrillicUpper ? kCyrillic
                                                            : kLatin;
                        keys = BuildKeys(layout);
                        break;
                    case Special::kSymbols:
                        layout = layout == kSymbols ? alphabet : kSymbols;
                        keys = BuildKeys(layout);
                        break;
                    case Special::kLanguage:
                        alphabet = IsCyrillic(layout) ? kLatin : kCyrillic;
                        layout = alphabet;
                        keys = BuildKeys(layout);
                        break;
                    case Special::kSpace:
                        text->push_back(' ');
                        break;
                    case Special::kDelete:
                        if (!text->empty()) {
                            text->pop_back();
                        }
                        break;
                    case Special::kDone:
                        return true;
                    case Special::kCancel:
                        return false;
                }
            }
        } else if (event.action == ButtonAction::kLongPress) {
            if (event.button == Button::kUp) {
                return false;
            }
            if (event.button != Button::kOk) {
                continue;
            }
            // Row jump; the control row counts as row 4.
            const int row = selected < 40 ? selected / kColumns : 4;
            const int column =
                selected < 40 ? selected % kColumns : (selected - 40) * kColumns / kControlKeys;
            const int new_row = (row + 1) % 5;
            selected =
                new_row < 4 ? new_row * kColumns + column : 40 + column * kControlKeys / kColumns;
        }
    }
}
