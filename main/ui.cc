#include "ui.h"

#include <algorithm>
#include <cstdio>
#include <ctime>
#include <string>
#include <sys/time.h>

#include "art.h"
#include "wallclock.h"
#include "wifi_manager.h"

namespace ui {
namespace {

std::function<void()> g_power_off_hook;

// The clock currently on the canvas, if any.
struct ClockSpot {
    int x = 0;
    int y = 0;
    bool inverted = false;
    bool valid = false;
    uint32_t generation = 0;  // canvas generation it was drawn in
    long minute = -1;
} g_clock;

// Redraws the registered clock in place if the screen under it is unchanged.
void RefreshClock() {
    Canvas& canvas = Display::Get().canvas();
    if (!g_clock.valid || g_clock.generation != canvas.generation()) {
        return;
    }
    const long minute = wallclock::Minute();
    if (minute == g_clock.minute) {
        return;
    }
    canvas.FillRect(g_clock.x - 2, g_clock.y, ClockWidth() + 4, Canvas::LineHeight(),
                    g_clock.inverted);
    DrawClock(canvas, g_clock.x, g_clock.y, g_clock.inverted);
    Display::Get().Show(Refresh::kFast);
}

// Ticks until a little after the next minute starts.
TickType_t UntilNextMinute() {
    timeval tv;
    gettimeofday(&tv, nullptr);
    const int ms_into_minute = static_cast<int>(tv.tv_sec % 60) * 1000 + tv.tv_usec / 1000;
    return pdMS_TO_TICKS(60000 - ms_into_minute + 200);
}
constexpr int kRowHeight = 26;
TickType_t g_idle_power_off = pdMS_TO_TICKS(20 * 60 * 1000);

void DrawBattery(Canvas& canvas, int right, int y) {
    const PowerInfo power = Board::Get().ReadPower();
    char text[12];
    if (power.valid) {
        std::snprintf(text, sizeof(text), "%s%d%%", power.charging ? "+" : "", power.percent);
    } else {
        std::snprintf(text, sizeof(text), "USB");
    }
    // Header is drawn inverted (black bar), so the icon is white.
    const int icon_width = 22;
    const int icon_x = right - icon_width;
    canvas.Rect(icon_x, y + 4, icon_width - 2, 10, false);
    canvas.FillRect(icon_x + icon_width - 2, y + 7, 2, 4, false);
    if (power.valid) {
        canvas.FillRect(icon_x + 2, y + 6, (icon_width - 6) * power.percent / 100, 6, false);
    }
    canvas.Text(icon_x - 4 - Canvas::TextWidth(text), y + 1, text, FontSize::kSmall, true);
}

void DrawWifi(Canvas& canvas, int x, int y) {
    WifiManager& wifi = WifiManager::Get();
    if (!wifi.IsConnected()) {
        canvas.Text(x, y, "no wifi", FontSize::kSmall, true);
        return;
    }
    const int rssi = wifi.Rssi();
    const int bars = rssi > -60 ? 3 : rssi > -72 ? 2 : 1;
    for (int i = 0; i < 3; ++i) {
        const int h = 4 + i * 4;
        if (i < bars) {
            canvas.FillRect(x + i * 6, y + 16 - h, 4, h, false);
        } else {
            canvas.Rect(x + i * 6, y + 16 - h, 4, h, false);
        }
    }
}

}  // namespace

bool WaitButton(ButtonEvent* event, TickType_t timeout) {
    // Untimed waits double as the idle timer: power off after a while.
    const bool untimed = timeout == portMAX_DELAY;
    const TickType_t limit = untimed ? g_idle_power_off : timeout;
    const TickType_t start = xTaskGetTickCount();
    while (true) {
        const TickType_t elapsed = xTaskGetTickCount() - start;
        if (elapsed >= limit) {
            if (untimed) {
                PowerOff();
            }
            return false;
        }
        TickType_t slice = limit - elapsed;
        const bool clock_shown = g_clock.valid;
        if (clock_shown) {
            slice = std::min(slice, UntilNextMinute());
        }
        if (Board::Get().WaitButton(event, slice)) {
            break;
        }
        if (clock_shown) {
            RefreshClock();
        }
    }
    if (event->action == ButtonAction::kPowerHold) {
        PowerOff();
    }
    return true;
}

int ClockWidth() {
    return Canvas::TextWidth("00:00");
}

int DrawClock(Canvas& canvas, int x, int y, bool inverted) {
    char text[8];
    if (!wallclock::Format(text, sizeof(text))) {
        g_clock.valid = false;
        return 0;
    }
    canvas.Text(x, y, text, FontSize::kSmall, inverted);
    g_clock = {x, y, inverted, true, canvas.generation(), wallclock::Minute()};
    return ClockWidth();
}

TickType_t IdlePowerOff() {
    return g_idle_power_off;
}

IdleMinutes::IdleMinutes(int minutes) : saved_(g_idle_power_off) {
    g_idle_power_off = static_cast<TickType_t>(minutes) * 60 * configTICK_RATE_HZ;
}

IdleMinutes::~IdleMinutes() {
    g_idle_power_off = saved_;
}

void SetPowerOffHook(std::function<void()> hook) {
    g_power_off_hook = std::move(hook);
}

void PowerOff() {
    if (g_power_off_hook) {
        g_power_off_hook();
    }
    WifiManager::Get().Disconnect();
    Canvas& canvas = Display::Get().canvas();
    canvas.Clear();
    canvas.Bitmap(0, 16, kPowerOffArt);
    canvas.TextCentered(268, "Hold DOWN to turn on");
    Display::Get().Show(Refresh::kFull);
    Display::Get().Sleep();
    Board::Get().PowerOff();
    while (true) {
        vTaskDelay(portMAX_DELAY);
    }
}

void DrawHeader(Canvas& canvas, const char* title) {
    canvas.FillRect(0, 0, Canvas::kWidth, kHeaderHeight, true);
    const int wifi_x = Canvas::kWidth - 140;
    const int clock_x = wifi_x - 14 - ClockWidth();
    std::string shown = title;
    const int max_width = clock_x - kMargin - 8;
    if (Canvas::TextWidth(shown.c_str()) > max_width) {
        while (!shown.empty() && Canvas::TextWidth((shown + "...").c_str()) > max_width) {
            shown.pop_back();
        }
        shown += "...";
    }
    canvas.Text(kMargin - 4, 4, shown.c_str(), FontSize::kSmall, true);
    DrawClock(canvas, clock_x, 4, true);
    DrawWifi(canvas, wifi_x, 4);
    DrawBattery(canvas, Canvas::kWidth - 6, 3);
}

void DrawFooter(Canvas& canvas, const char* hint) {
    const int y = Canvas::kHeight - kFooterHeight;
    canvas.HLine(0, y, Canvas::kWidth);
    canvas.TextCentered(y + 2, hint);
}

int Menu(const char* title, const std::vector<MenuItem>& items, int selected,
         const char* hint, int* context_index) {
    Canvas& canvas = Display::Get().canvas();
    const int list_top = kHeaderHeight + 6;
    const int visible = (Canvas::kHeight - kFooterHeight - list_top) / kRowHeight;
    const int count = static_cast<int>(items.size());
    selected = std::clamp(selected, 0, std::max(0, count - 1));
    bool first = true;
    Board::Get().DrainButtons();

    while (true) {
        const int first_row =
            std::clamp(selected - visible / 2, 0, std::max(0, count - visible));
        canvas.Clear();
        DrawHeader(canvas, title);
        if (count == 0) {
            canvas.TextCentered(130, "(empty)");
        }
        for (int row = 0; row < visible && first_row + row < count; ++row) {
            const int index = first_row + row;
            const int y = list_top + row * kRowHeight;
            const bool active = index == selected;
            if (active) {
                canvas.FillRect(4, y, Canvas::kWidth - 8, kRowHeight - 2, true);
            }
            const MenuItem& item = items[index];
            int detail_width = 0;
            if (!item.detail.empty()) {
                detail_width = Canvas::TextWidth(item.detail.c_str()) + 10;
                canvas.Text(Canvas::kWidth - kMargin - detail_width + 10, y + 4,
                            item.detail.c_str(), FontSize::kSmall, active);
            }
            std::string label = item.label;
            const int max_width = Canvas::kWidth - 2 * kMargin - detail_width;
            if (Canvas::TextWidth(label.c_str()) > max_width) {
                while (!label.empty() &&
                       Canvas::TextWidth((label + "...").c_str()) > max_width) {
                    label.pop_back();
                }
                label += "...";
            }
            canvas.Text(kMargin, y + 4, label.c_str(), FontSize::kSmall, active);
        }
        if (first_row > 0) {
            canvas.Text(Canvas::kWidth - 10, list_top - 4, "^");
        }
        if (first_row + visible < count) {
            canvas.Text(Canvas::kWidth - 10, Canvas::kHeight - kFooterHeight - 14, "v");
        }
        DrawFooter(canvas, hint);
        Display::Get().Show(first ? Refresh::kAuto : Refresh::kFast);
        first = false;

        ButtonEvent event;
        WaitButton(&event);
        if (event.action == ButtonAction::kClick) {
            if (event.button == Button::kUp && count > 0) {
                selected = (selected + count - 1) % count;
            } else if (event.button == Button::kDown && count > 0) {
                selected = (selected + 1) % count;
            } else if (event.button == Button::kOk && count > 0) {
                return selected;
            }
        } else if (event.action == ButtonAction::kLongPress) {
            if (event.button == Button::kUp) {
                return kMenuBack;
            }
            if (event.button == Button::kOk && context_index != nullptr && count > 0) {
                *context_index = selected;
                return kMenuContext;
            }
        }
    }
}

void Message(const char* title, const std::vector<std::string>& lines, bool wait) {
    Canvas& canvas = Display::Get().canvas();
    canvas.Clear();
    DrawHeader(canvas, title);
    int y = kHeaderHeight + 14;
    for (const std::string& line : lines) {
        for (const std::string& wrapped : WrapText(line, Canvas::kWidth - 2 * kMargin)) {
            canvas.Text(kMargin, y, wrapped.c_str());
            y += 20;
        }
    }
    if (wait) {
        DrawFooter(canvas, "Press any key");
    }
    Display::Get().Show();
    if (wait) {
        Board::Get().DrainButtons();
        ButtonEvent event;
        WaitButton(&event);
    }
}

bool Confirm(const char* title, const char* question) {
    return Menu(title, {{"No", ""}, {"Yes", ""}}, 0, question) == 1;
}

std::vector<std::string> WrapText(const std::string& text, int width, FontSize size) {
    std::vector<std::string> lines;
    std::string line;
    std::string word;
    auto flush_word = [&]() {
        if (word.empty()) {
            return;
        }
        const std::string candidate = line.empty() ? word : line + " " + word;
        if (!line.empty() && Canvas::TextWidth(candidate.c_str(), size) > width) {
            lines.push_back(line);
            line = word;
        } else {
            line = candidate;
        }
        word.clear();
    };
    for (char c : text) {
        if (c == ' ') {
            flush_word();
        } else if (c == '\n') {
            flush_word();
            lines.push_back(line);
            line.clear();
        } else {
            word += c;
        }
    }
    flush_word();
    if (!line.empty() || lines.empty()) {
        lines.push_back(line);
    }
    return lines;
}

}  // namespace ui
