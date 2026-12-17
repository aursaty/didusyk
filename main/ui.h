#ifndef READER_UI_H_
#define READER_UI_H_

#include <functional>
#include <string>
#include <vector>

#include "board.h"
#include "canvas.h"
#include "display.h"

namespace ui {

constexpr int kHeaderHeight = 24;
constexpr int kFooterHeight = 20;
constexpr int kMargin = 12;

// Waits for a button. Handles the global DOWN-hold power-off gesture, and
// keeps the clock drawn by DrawClock() current while waiting.
bool WaitButton(ButtonEvent* event, TickType_t timeout = portMAX_DELAY);

// Untimed waits power off after this long without a key: 20 minutes, unless
// an IdleMinutes is alive.
TickType_t IdlePowerOff();

// Changes the idle power-off delay for as long as it lives (an app that is
// left on for longer, like a tea timer between steeps).
class IdleMinutes {
public:
    explicit IdleMinutes(int minutes);
    ~IdleMinutes();
    IdleMinutes(const IdleMinutes&) = delete;
    IdleMinutes& operator=(const IdleMinutes&) = delete;

private:
    TickType_t saved_;
};

// Called before powering off so apps can persist state.
void SetPowerOffHook(std::function<void()> hook);
[[noreturn]] void PowerOff();

// Title bar with Wi-Fi and battery status.
void DrawHeader(Canvas& canvas, const char* title);
// Draws "HH:MM" at (x, y) in the small font and registers it so waits can
// refresh it each minute. Returns its width (0 while the time is unknown).
int DrawClock(Canvas& canvas, int x, int y, bool inverted = false);
// Width DrawClock() takes.
int ClockWidth();

// Hint line at the bottom of the screen.
void DrawFooter(Canvas& canvas, const char* hint);

struct MenuItem {
    std::string label;
    std::string detail;  // right-aligned, optional
};

constexpr int kMenuBack = -1;
constexpr int kMenuContext = -2;

// Scrollable list. Returns the selected index, kMenuBack on a long UP, or
// kMenuContext on a long OK when `context_index` is given (it receives the
// highlighted index).
int Menu(const char* title, const std::vector<MenuItem>& items, int selected = 0,
         const char* hint = "UP/DN move  OK select  hold UP back",
         int* context_index = nullptr);

// Full-screen message; waits for any key when `wait` is set.
void Message(const char* title, const std::vector<std::string>& lines, bool wait = true);

// Yes/No dialog.
bool Confirm(const char* title, const char* question);

// Splits `text` into lines that fit `width` pixels in `size`.
std::vector<std::string> WrapText(const std::string& text, int width,
                                  FontSize size = FontSize::kSmall);

}  // namespace ui

#endif  // READER_UI_H_
