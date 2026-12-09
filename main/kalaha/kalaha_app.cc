// Kalaha (Kalah, classic rules) against the device or a second player.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "apps.h"
#include "kalaha/kalaha.h"
#include "settings.h"
#include "tea/sound.h"
#include "ui.h"

namespace {

using kalaha::Game;
using kalaha::kNorth;
using kalaha::kSouth;
using kalaha::Player;

constexpr char kPitsKey[] = "kal_pits";
constexpr char kStonesKey[] = "kal_stones";
constexpr char kModeKey[] = "kal_mode";
constexpr char kNumbersKey[] = "kal_nums";

enum Mode { kEasy = 0, kHard, kTwoPlayers };
constexpr const char* kModeNames[] = {"Device, easy", "Device, hard", "Two players"};

struct Options {
    int pits = 6;
    int stones = 4;
    int mode = kEasy;
    bool numbers = false;
};

Options LoadOptions() {
    Options o;
    o.pits = std::clamp<int>(settings::GetInt(kPitsKey, 6), kalaha::kMinPits, kalaha::kMaxPits);
    o.stones = std::clamp<int>(settings::GetInt(kStonesKey, 4), kalaha::kMinStones,
                               kalaha::kMaxStones);
    o.mode = std::clamp<int>(settings::GetInt(kModeKey, kEasy), kEasy, kTwoPlayers);
    o.numbers = settings::GetInt(kNumbersKey, 0) != 0;
    return o;
}

// Kept while the device is on, so leaving and coming back resumes the game.
Game g_game;
bool g_started = false;

// ---------- layout ----------

constexpr int kBoardX = 6;
constexpr int kBoardY = 52;
constexpr int kBoardW = Canvas::kWidth - 12;
constexpr int kBoardH = 202;
constexpr int kStoreW = 46;
constexpr int kStoreRadius = 22;
constexpr int kTopRowY = kBoardY + 52;
constexpr int kBottomRowY = kBoardY + kBoardH - 52;

struct Geometry {
    int n;
    int pit_w;
    int radius;
    int stone;  // stone radius

    explicit Geometry(int pits) : n(pits) {
        const int area = kBoardW - 2 * (kStoreW + 14);
        pit_w = area / n;
        radius = std::min(pit_w / 2 - 3, 40);
        stone = radius >= 30 ? 3 : 2;
    }
    // Screen column 0..n-1 (left to right) of a board index, or -1 for stores.
    int Column(int index) const {
        if (index < n) {
            return index;
        }
        if (index > n && index < 2 * n + 1) {
            return 2 * n - index;
        }
        return -1;
    }
    int ColumnX(int column) const {
        return kBoardX + kStoreW + 14 + column * pit_w + pit_w / 2;
    }
    int StoreX(Player p) const {
        return p == kSouth ? kBoardX + kBoardW - 6 - kStoreW : kBoardX + 6;
    }
    // Pit k of the player whose row this is, for a screen column.
    int PitForColumn(Player p, int column) const {
        return p == kSouth ? column : n - 1 - column;
    }
};

// Stones scattered in a pit: a sunflower (phyllotaxis) spiral from the centre.
void DrawPitStones(Canvas& canvas, int cx, int cy, int r, int count, int stone, bool black) {
    const float step = stone * 1.75f;
    for (int i = 0; i < count; ++i) {
        const float rr = step * std::sqrt(i + 0.35f);
        if (rr > r - stone - 2) {
            break;  // more than fit: the rest are hidden under the pile
        }
        const float a = i * 2.39996f;
        canvas.FillCircle(cx + static_cast<int>(std::lround(rr * std::cos(a))),
                          cy + static_cast<int>(std::lround(rr * std::sin(a))), stone, black);
    }
}

// Stones in a store pile up from the bottom in staggered rows.
// Rows are fitted inside the store's rounded outline (corner radius
// `radius`), so the bottom rows narrow along the curve instead of spilling
// over it. `top_reserve` keeps room for the count label.
void DrawStoreStones(Canvas& canvas, int x, int y, int w, int h, int radius, int count,
                     int top_reserve) {
    constexpr int kStone = 2;
    constexpr int kPitch = 7;   // between stone centres in a row
    constexpr int kRowStep = 6;
    constexpr int kInset = 6;   // clear of the (up to 4 px) outline
    const float cx = x + w / 2.0f;
    const float inner_r = radius - kInset;
    const float straight_half = w / 2.0f - radius;  // flat part of the top/bottom edge
    const int bottom = y + h - kInset - kStone;
    const int top = y + kInset + kStone + top_reserve;
    int left = count;
    for (int row = 0; left > 0; ++row) {
        const int sy = bottom - row * kRowStep;
        if (sy < top) {
            break;  // more than fit: the rest are hidden under the pile
        }
        // Half-width available at this height, following the corner arcs.
        float half = w / 2.0f - kInset;
        const float bottom_arc = (y + h - radius) - sy;  // < 0 inside the bottom corners
        const float top_arc = sy - (y + radius);         // < 0 inside the top corners
        const float arc = std::min(bottom_arc, top_arc);
        if (arc < 0) {
            const float dy = std::min(-arc, inner_r);
            half = straight_half + std::sqrt(std::max(0.0f, inner_r * inner_r - dy * dy));
        }
        half -= kStone;
        if (half < 0) {
            continue;
        }
        const int fit = static_cast<int>(2 * half) / kPitch + 1;
        const int n = std::min(fit, left);
        // Centre the row; odd rows shift half a pitch when there is room.
        float start = cx - (n - 1) * kPitch / 2.0f;
        if (row % 2 && n < fit) {
            start += kPitch / 2.0f;
        }
        for (int i = 0; i < n; ++i) {
            canvas.FillCircle(static_cast<int>(std::lround(start + i * kPitch)), sy, kStone, true);
        }
        left -= n;
    }
}

// Stone counts per board index; the animation draws in-between states.
using Counts = std::array<int, 2 * kalaha::kMaxPits + 2>;

Counts CountsOf(const Game& g) {
    Counts c = {};
    for (int i = 0; i < g.size(); ++i) {
        c[i] = g.at(i);
    }
    return c;
}

void DrawBoard(Canvas& canvas, int n, const Counts& counts, const Options& o, int cursor_column,
               Player cursor_row, int highlight, const char* status) {
    const Geometry geo(n);
    canvas.Clear();
    ui::DrawHeader(canvas, "Kalaha");
    canvas.TextCentered(ui::kHeaderHeight + 4, status, FontSize::kLarge);

    canvas.RoundRect(kBoardX, kBoardY, kBoardW, kBoardH, 40, true, 2);
    for (Player p : {kNorth, kSouth}) {
        const int sx = geo.StoreX(p);
        const int sy = kBoardY + 14;
        const int sh = kBoardH - 28;
        const int store = p == kSouth ? n : 2 * n + 1;
        canvas.RoundRect(sx, sy, kStoreW, sh, kStoreRadius, true, store == highlight ? 4 : 2);
        DrawStoreStones(canvas, sx, sy, kStoreW, sh, kStoreRadius, counts[store],
                        o.numbers ? 28 : 0);
        if (o.numbers) {
            const std::string text = std::to_string(counts[store]);
            const int w = Canvas::TextWidth(text.c_str(), FontSize::kLarge) + 8;
            canvas.FillRect(sx + (kStoreW - w) / 2, sy + 6, w, 26, false);
            canvas.Text(sx + (kStoreW - w) / 2 + 4, sy + 7, text.c_str(), FontSize::kLarge);
        }
    }
    for (int index = 0; index < 2 * n + 2; ++index) {
        const int column = geo.Column(index);
        if (column < 0) {
            continue;
        }
        const Player row = index < n ? kSouth : kNorth;
        const int cx = geo.ColumnX(column);
        const int cy = row == kSouth ? kBottomRowY : kTopRowY;
        const bool selected = column == cursor_column && row == cursor_row;
        if (selected) {
            canvas.FillCircle(cx, cy, geo.radius, true);
        } else {
            canvas.Circle(cx, cy, geo.radius, true, index == highlight ? 4 : 2);
        }
        DrawPitStones(canvas, cx, cy, geo.radius, counts[index], geo.stone, !selected);
        if (o.numbers) {
            const std::string text = std::to_string(counts[index]);
            const int ty = row == kSouth ? cy + geo.radius + 2 : cy - geo.radius - 19;
            const int w = Canvas::TextWidth(text.c_str());
            canvas.Text(cx - w / 2, ty, text.c_str());
        }
    }
}


const char* Footer(bool human) {
    return human ? "UP/DN pit  OK sow  hold OK menu  hold UP back"
                 : "hold OK menu  hold UP back";
}

std::string Who(Player p, const Options& o) {
    if (o.mode == kTwoPlayers) {
        return p == kSouth ? "Bottom player" : "Top player";
    }
    return p == kSouth ? "You" : "Device";
}

// Moves the cursor to the nearest legal column in `direction` (wrapping).
int StepCursor(const Game& g, const Geometry& geo, int column, int direction) {
    for (int i = 1; i <= geo.n; ++i) {
        const int c = ((column + direction * i) % geo.n + geo.n) % geo.n;
        if (g.Legal(geo.PitForColumn(g.turn(), c))) {
            return c;
        }
    }
    return column;
}

int FirstLegalColumn(const Game& g, const Geometry& geo) {
    for (int c = 0; c < geo.n; ++c) {
        if (g.Legal(geo.PitForColumn(g.turn(), c))) {
            return c;
        }
    }
    return 0;
}

// Plays pit k with a pit-by-pit animation, then reports what happened.
std::string AnimateMove(const Options& o, int k) {
    const Game before = g_game;
    const Player mover = g_game.turn();
    std::vector<int> path;
    const kalaha::MoveResult result = g_game.Play(k, &path);

    // Replay the sowing: lift the stones, then drop them one pit at a time.
    // Big moves drop several stones per frame so they stay quick.
    Counts counts = CountsOf(before);
    counts[before.Pit(mover, k)] = 0;
    const int steps = static_cast<int>(path.size());
    const int per_frame = steps > 12 ? (steps + 11) / 12 : 1;
    const std::string status = Who(mover, o) + (o.mode != kTwoPlayers && mover == kSouth
                                                    ? " sow..."
                                                    : " sows...");
    Canvas& canvas = Display::Get().canvas();
    for (int i = 0; i < steps; ++i) {
        ++counts[path[i]];
        if ((i + 1) % per_frame != 0 && i + 1 != steps) {
            continue;
        }
        sound::Play(i % 2 ? sound::Sfx::kTick : sound::Sfx::kTock);
        DrawBoard(canvas, before.pits(), counts, o, -1, kSouth, path[i], status.c_str());
        ui::DrawFooter(canvas, Footer(false));
        Display::Get().Show(Refresh::kFast);
    }

    if (result.captured > 0) {
        sound::Play(sound::Sfx::kPrevSteep);
        return Who(mover, o) + (o.mode != kTwoPlayers && mover == kSouth ? " capture "
                                                                         : " captures ") +
               std::to_string(result.captured);
    }
    if (result.extra) {
        sound::Play(sound::Sfx::kNextSteep);
        return o.mode != kTwoPlayers && mover == kSouth ? "Extra turn: move again"
                                                        : Who(mover, o) + ": extra turn";
    }
    return "";
}

void SettingsScreen(Options* o) {
    int selected = 0;
    while (true) {
        const int choice = ui::Menu(
            "Kalaha settings",
            {{"Opponent", kModeNames[o->mode]},
             {"Pits per side", std::to_string(o->pits)},
             {"Stones per pit", std::to_string(o->stones)},
             {"Show numbers", o->numbers ? "on" : "off"}},
            selected, "OK change  hold UP back");
        if (choice < 0) {
            return;
        }
        selected = choice;
        if (choice == 0) {
            o->mode = (o->mode + 1) % 3;
            settings::SetInt(kModeKey, o->mode);
        } else if (choice == 1) {
            o->pits = o->pits >= kalaha::kMaxPits ? kalaha::kMinPits : o->pits + 1;
            settings::SetInt(kPitsKey, o->pits);
        } else if (choice == 2) {
            o->stones = o->stones >= kalaha::kMaxStones ? kalaha::kMinStones : o->stones + 1;
            settings::SetInt(kStonesKey, o->stones);
        } else {
            o->numbers = !o->numbers;
            settings::SetInt(kNumbersKey, o->numbers ? 1 : 0);
        }
    }
}

std::string ResultText(const Options& o) {
    const int south = g_game.at(g_game.Store(kSouth));
    const int north = g_game.at(g_game.Store(kNorth));
    char score[24];
    std::snprintf(score, sizeof(score), "  %d : %d", south, north);
    if (south == north) {
        return std::string("Draw") + score;
    }
    const Player winner = south > north ? kSouth : kNorth;
    if (o.mode == kTwoPlayers) {
        return Who(winner, o) + " wins" + score;
    }
    return (winner == kSouth ? "You win!" : "Device wins") + std::string(score);
}

}  // namespace

void RunKalahaApp() {
    sound::Init();
    Options o = LoadOptions();
    if (!g_started || g_game.pits() != o.pits) {
        g_game.Reset(o.pits, o.stones);
        g_started = true;
    }
    std::string note;
    int column = FirstLegalColumn(g_game, Geometry(g_game.pits()));
    Refresh refresh = Refresh::kFull;
    Board::Get().DrainButtons();

    while (true) {
        const Geometry geo(g_game.pits());
        const bool device_turn = !g_game.over() && o.mode != kTwoPlayers && g_game.turn() == kNorth;
        const bool human = !g_game.over() && !device_turn;
        std::string status;
        if (g_game.over()) {
            status = ResultText(o);
        } else if (!note.empty()) {
            status = note;
        } else if (device_turn) {
            status = "Device is thinking...";
        } else if (o.mode == kTwoPlayers) {
            status = Who(g_game.turn(), o) + "'s move";
        } else {
            status = "Your move";
        }
        if (human && !g_game.Legal(geo.PitForColumn(g_game.turn(), column))) {
            column = FirstLegalColumn(g_game, geo);
        }
        Canvas& canvas = Display::Get().canvas();
        DrawBoard(canvas, g_game.pits(), CountsOf(g_game), o, human ? column : -1, g_game.turn(),
                  -1, status.c_str());
        ui::DrawFooter(canvas, g_game.over() ? "OK new game  hold OK menu  hold UP back"
                                             : Footer(human));
        Display::Get().Show(refresh);
        refresh = Refresh::kFast;

        if (device_turn) {
            vTaskDelay(pdMS_TO_TICKS(note.empty() ? 300 : 900));
            note.clear();
            const int k = kalaha::ChooseMove(g_game, o.mode == kHard);
            note = AnimateMove(o, k);
            if (g_game.over()) {
                sound::Play(sound::Sfx::kSessionDone);
            }
            continue;
        }

        ButtonEvent event;
        ui::WaitButton(&event);
        if (event.action == ButtonAction::kLongPress) {
            if (event.button == Button::kUp) {
                return;
            }
            if (event.button != Button::kOk) {
                continue;
            }
            const int choice = ui::Menu(
                "Kalaha", {{"Resume", ""},
                           {"New game", ""},
                           {"Show numbers", o.numbers ? "on" : "off"},
                           {"Settings", ""}});
            refresh = Refresh::kFull;
            if (choice == 1) {
                g_game.Reset(o.pits, o.stones);
                note.clear();
            } else if (choice == 2) {
                o.numbers = !o.numbers;
                settings::SetInt(kNumbersKey, o.numbers ? 1 : 0);
            } else if (choice == 3) {
                const Options before = o;
                SettingsScreen(&o);
                if (o.pits != before.pits || o.stones != before.stones ||
                    o.mode != before.mode) {
                    g_game.Reset(o.pits, o.stones);
                    note.clear();
                }
            }
            continue;
        }
        if (event.action != ButtonAction::kClick) {
            continue;
        }
        if (g_game.over()) {
            if (event.button == Button::kOk) {
                g_game.Reset(o.pits, o.stones);
                note.clear();
                refresh = Refresh::kFull;
            }
            continue;
        }
        note.clear();
        if (event.button == Button::kUp) {
            column = StepCursor(g_game, geo, column, -1);
        } else if (event.button == Button::kDown) {
            column = StepCursor(g_game, geo, column, 1);
        } else {
            note = AnimateMove(o, geo.PitForColumn(g_game.turn(), column));
            if (g_game.over()) {
                sound::Play(sound::Sfx::kSessionDone);
            }
        }
    }
}
