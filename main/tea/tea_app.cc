// Tea timer: a gongfu brewing timer for TeaDB teas, ported from the TeaDB
// Cardputer timer to three buttons and e-paper.
#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "apps.h"
#include "art.h"
#include "esp_timer.h"
#include "text_input.h"
#include "tea/sound.h"
#include "tea/tea_api.h"
#include "tea/timing.h"
#include "ui.h"
#include "wifi_manager.h"

namespace {

using tea::ApiErr;
using tea::TeaInfo;

constexpr int kIdleMinutes = 90;  // a session can idle long between steeps
constexpr int32_t kAutoNextMs = 10 * 1000;  // after a steep ends, move on to the next
constexpr int64_t kCacheTtlUs = 10LL * 60 * 1000 * 1000;
constexpr char kDegree[] = "\xB0";  // Windows-1251 degree sign

// ---------- tea families (frontend/src/utils/tea.ts) ----------

struct Family {
    TeaIcon icon;
    const char* label;
    const char* match[2];
};

// Order matters: more specific families are matched first.
constexpr Family kFamilies[] = {
    {TeaIcon::kShu, "Shu puerh", {"SHOU", "RIPE"}},
    {TeaIcon::kSheng, "Sheng puerh", {"SHENG", "RAW"}},
    {TeaIcon::kPuerh, "Puerh", {"PUERH", "PU-ERH"}},
    {TeaIcon::kDark, "Dark", {"DARK", "HEI"}},
    {TeaIcon::kRed, "Red", {"RED", "HONG"}},
    {TeaIcon::kBlack, "Black", {"BLACK", nullptr}},
    {TeaIcon::kOolong, "Oolong", {"OOLONG", nullptr}},
    {TeaIcon::kYellow, "Yellow", {"YELLOW", nullptr}},
    {TeaIcon::kWhite, "White", {"WHITE", nullptr}},
    {TeaIcon::kGreen, "Green", {"GREEN", nullptr}},
    {TeaIcon::kHerbal, "Herbal", {"HERBAL", "TISANE"}},
};

std::string Upper(const std::string& s) {
    std::string out = s;
    for (char& c : out) {
        c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    }
    return out;
}

const Family* FamilyOf(const std::string& type) {
    const std::string s = Upper(type);
    for (const Family& f : kFamilies) {
        for (const char* m : f.match) {
            if (m != nullptr && s.find(m) != std::string::npos) {
                return &f;
            }
        }
    }
    return nullptr;
}

const ArtImage& IconFor(const TeaInfo& tea, const ArtImage* const* table) {
    const Family* f = FamilyOf(tea.type);
    return *table[static_cast<int>(f != nullptr ? f->icon : TeaIcon::kOther)];
}

std::string TypeLabel(const TeaInfo& tea) {
    std::string label;
    if (const Family* f = FamilyOf(tea.type)) {
        label = f->label;
    } else if (!tea.type.empty()) {
        label = tea.type;
        for (char& c : label) {
            c = c == '_' ? ' ' : static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        }
        label[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(label[0])));
    }
    return tea.gaba ? "GABA " + label : label;
}

// Browse filter chips, as on the web list.
struct Filter {
    const char* label;
    const char* match[3];
    bool gaba;
};

constexpr Filter kFilters[] = {
    {"Any type", {nullptr}, false},
    {"Green", {"GREEN"}, false},
    {"White", {"WHITE"}, false},
    {"Yellow", {"YELLOW"}, false},
    {"Oolong", {"OOLONG"}, false},
    {"Red", {"RED", "HONG"}, false},
    {"Black", {"BLACK"}, false},
    {"Puerh", {"PUERH", "SHENG", "SHOU"}, false},
    {"Dark", {"DARK", "HEI"}, false},
    {"Herbal", {"HERBAL", "TISANE"}, false},
    {"GABA", {nullptr}, true},
};

// Case folding for the font's one-byte glyphs: ASCII plus Windows-1251 Cyrillic.
char Fold(char c) {
    const unsigned char u = static_cast<unsigned char>(c);
    if (u >= 'A' && u <= 'Z') {
        return static_cast<char>(u + 32);
    }
    if (u >= 0xC0 && u <= 0xDF) {
        return static_cast<char>(u + 32);
    }
    switch (u) {
        case 0xA5:  // Ґ
            return '\xB4';
        case 0xAA:  // Є
            return '\xBA';
        case 0xB2:  // І
            return '\xB3';
        case 0xAF:  // Ї
            return '\xBF';
        case 0xA8:  // Ё
            return '\xB8';
        default:
            return c;
    }
}

std::string FoldAll(const std::string& s) {
    std::string out = s;
    for (char& c : out) {
        c = Fold(c);
    }
    return out;
}

// Name search over the cached tea: title, English name, vendor, origin, number.
bool MatchesQuery(const TeaInfo& tea, const std::string& folded_query) {
    if (folded_query.empty()) {
        return true;
    }
    for (const std::string* field : {&tea.title, &tea.title_en, &tea.vendor, &tea.origin}) {
        if (FoldAll(*field).find(folded_query) != std::string::npos) {
            return true;
        }
    }
    return std::to_string(tea.number) == folded_query;
}

bool Matches(const TeaInfo& tea, int filter, int min_rating) {
    if (tea.rating + 0.01f < min_rating) {
        return false;
    }
    const Filter& f = kFilters[filter];
    if (f.gaba) {
        return tea.gaba;
    }
    if (f.match[0] == nullptr) {
        return true;
    }
    const std::string s = Upper(tea.type);
    for (const char* m : f.match) {
        if (m != nullptr && s.find(m) != std::string::npos) {
            return true;
        }
    }
    return false;
}

// ---------- helpers ----------

uint32_t NowMs() {
    return static_cast<uint32_t>(esp_timer_get_time() / 1000);
}

std::string Fit(const std::string& text, int width, FontSize size = FontSize::kSmall) {
    if (Canvas::TextWidth(text.c_str(), size) <= width) {
        return text;
    }
    std::string out = text;
    while (!out.empty() && Canvas::TextWidth((out + "...").c_str(), size) > width) {
        out.pop_back();
    }
    return out + "...";
}

std::string Duration(int sec) {
    char text[16];
    std::snprintf(text, sizeof(text), "%d:%02d", sec / 60, sec % 60);
    return text;
}

std::string Rating(float r) {
    char text[16];
    std::snprintf(text, sizeof(text), "%.1f/5", r);
    return text;
}

std::string Grams(float g) {
    char text[16];
    std::snprintf(text, sizeof(text), g == std::floor(g) ? "%.0f g" : "%.1f g", g);
    return text;
}

void Busy(const char* title, const char* line) {
    ui::Message(title, {line}, false);
}

// Shows an API error; returns true if it was a revoked key (caller re-pairs).
bool ShowError(const char* title, ApiErr e) {
    ui::Message(title, {tea::ErrText(e)});
    return e == ApiErr::kUnauthorized;
}

// ---------- collection cache ----------

struct Cache {
    std::vector<TeaInfo> teas;
    std::string db;
    int64_t loaded_at = 0;
    bool valid() const {
        return db == tea::DbId() && esp_timer_get_time() - loaded_at < kCacheTtlUs;
    }
    void Clear() {
        teas.clear();
        db.clear();
    }
} g_cache;

ApiErr EnsureLoaded(bool force) {
    if (!force && g_cache.valid()) {
        return ApiErr::kOk;
    }
    Busy("Tea timer", "Loading teas from TeaDB...");
    std::vector<TeaInfo> teas;
    const ApiErr e = tea::LoadTeas(&teas);
    if (e == ApiErr::kOk) {
        std::sort(teas.begin(), teas.end(),
                  [](const TeaInfo& a, const TeaInfo& b) { return a.number < b.number; });
        g_cache.teas = std::move(teas);
        g_cache.db = tea::DbId();
        g_cache.loaded_at = esp_timer_get_time();
    }
    return e;
}

// ---------- setup screens ----------

bool PairScreen() {
    while (true) {
        Busy("Pair device", "Asking TeaDB for a code...");
        std::string code;
        std::string token;
        ApiErr e = tea::StartPairing(&code, &token);
        if (e != ApiErr::kOk) {
            ShowError("Pair device", e);
            return false;
        }
        const std::string shown =
            code.size() == 6 ? code.substr(0, 3) + "-" + code.substr(3) : code;
        std::string note = "Waiting for approval...";
        Board::Get().DrainButtons();
        while (true) {
            Canvas& canvas = Display::Get().canvas();
            canvas.Clear();
            ui::DrawHeader(canvas, "Pair device");
            canvas.TextCentered(44, "On the web, open Settings -> API keys");
            canvas.TextCentered(64, "-> Pair a device, and enter this code:");
            canvas.TextCentered(104, shown.c_str(), FontSize::kHuge);
            canvas.TextCentered(160, tea::kHost);
            canvas.TextCentered(200, note.c_str());
            ui::DrawFooter(canvas, "hold UP cancel");
            Display::Get().Show(Refresh::kAuto);

            ButtonEvent event;
            if (ui::WaitButton(&event, pdMS_TO_TICKS(3000)) &&
                event.action == ButtonAction::kLongPress && event.button == Button::kUp) {
                return false;
            }
            e = tea::PollPairing(token);
            if (e == ApiErr::kOk) {
                ui::Message("Pair device", {"Paired. This device can now use your TeaDB teas."});
                return true;
            }
            if (e == ApiErr::kPending) {
                note = "Waiting for approval...";
            } else if (e == ApiErr::kNetwork) {
                note = "Network problem, still trying...";
            } else {
                break;  // expired or refused: offer a new code
            }
        }
        if (ui::Menu("Code expired", {{"New code", ""}, {"Cancel", ""}}) != 0) {
            return false;
        }
    }
}

bool CollectionScreen() {
    Busy("Collection", "Loading collections...");
    std::vector<tea::Named> dbs;
    const ApiErr e = tea::ListDatabases(&dbs);
    if (e != ApiErr::kOk) {
        ShowError("Collection", e);
        return false;
    }
    if (dbs.empty()) {
        ui::Message("Collection", {"Your TeaDB account has no collections yet."});
        return false;
    }
    int choice = 0;
    if (dbs.size() > 1) {
        std::vector<ui::MenuItem> items;
        int current = 0;
        for (size_t i = 0; i < dbs.size(); ++i) {
            items.push_back({dbs[i].name, dbs[i].id == tea::DbId() ? "active" : ""});
            if (dbs[i].id == tea::DbId()) {
                current = static_cast<int>(i);
            }
        }
        choice = ui::Menu("Collection", items, current);
        if (choice < 0) {
            return !tea::DbId().empty();
        }
    }
    if (dbs[choice].id != tea::DbId()) {
        g_cache.Clear();
    }
    tea::SetCollection(dbs[choice]);
    return true;
}

// Wi-Fi, pairing and collection; false if the user backed out.
bool EnsureReady() {
    WifiManager& wifi = WifiManager::Get();
    if (!wifi.IsConnected() && wifi.HasSaved()) {
        Busy("Tea timer", "Connecting to Wi-Fi...");
        wifi.ConnectSaved(10000);
    }
    if (!wifi.IsConnected()) {
        if (!ui::Confirm("Tea timer", "No Wi-Fi. Open Wi-Fi settings?")) {
            return false;
        }
        RunWifiApp();
        if (!wifi.IsConnected()) {
            return false;
        }
    }
    if (!tea::Paired() && !PairScreen()) {
        return false;
    }
    return !tea::DbId().empty() || CollectionScreen();
}

void SettingsScreen() {
    int selected = 0;
    while (true) {
        char volume[8];
        std::snprintf(volume, sizeof(volume), "%d%%", tea::Volume());
        const std::string db = tea::DbName();
        const int choice = ui::Menu("Tea timer settings",
                                    {{"Pair device", tea::Paired() ? "paired" : "not paired"},
                                     {"Collection", db.empty() ? "-" : db},
                                     {"Volume", volume},
                                     {"Test sounds", ""}},
                                    selected);
        if (choice < 0) {
            return;
        }
        selected = choice;
        if (choice == 0) {
            PairScreen();
        } else if (choice == 1) {
            CollectionScreen();
        } else if (choice == 2) {
            const int next = tea::Volume() >= 100 ? 0 : tea::Volume() + 10;
            tea::SetVolume(next);
            sound::SetVolume(next);
            sound::Play(sound::Sfx::kNextSteep);
        } else if (choice == 3) {
            int test = 0;
            while ((test = ui::Menu("Test sounds",
                                    {{"Steep done", ""},
                                     {"Session done", ""},
                                     {"Next steep", ""},
                                     {"Clock ticks", ""},
                                     {"Startup", ""}},
                                    test)) >= 0) {
                if (test == 0) {
                    sound::Play(sound::Sfx::kDone);
                } else if (test == 1) {
                    sound::Play(sound::Sfx::kSessionDone);
                } else if (test == 2) {
                    sound::Play(sound::Sfx::kNextSteep);
                } else if (test == 3) {
                    for (int i = 0; i < 5; ++i) {
                        sound::Play(i % 2 ? sound::Sfx::kTick : sound::Sfx::kTock);
                        vTaskDelay(pdMS_TO_TICKS(1000));
                    }
                } else {
                    sound::Play(sound::Sfx::kStartup);
                }
            }
        }
    }
}

// ---------- brewing ----------

// Steep-end chime and last-seconds ticks run off esp_timer, so they ring on
// time even while the panel is busy with a refresh.
struct Alarms {
    esp_timer_handle_t end = nullptr;
    esp_timer_handle_t tick = nullptr;
    std::atomic<bool> session_end{false};
    std::atomic<int> next_tick{0};

    static void OnEnd(void* arg) {
        sound::Play(static_cast<Alarms*>(arg)->session_end ? sound::Sfx::kSessionDone
                                                           : sound::Sfx::kDone);
    }
    static void OnTick(void* arg) {
        Alarms* self = static_cast<Alarms*>(arg);
        const int k = self->next_tick--;
        sound::Play(k % 2 ? sound::Sfx::kTick : sound::Sfx::kTock);
        if (k > 1) {
            esp_timer_start_once(self->tick, 1000 * 1000);
        }
    }

    Alarms() {
        esp_timer_create_args_t args = {};
        args.arg = this;
        args.callback = OnEnd;
        args.name = "steep_end";
        esp_timer_create(&args, &end);
        args.callback = OnTick;
        args.name = "steep_tick";
        esp_timer_create(&args, &tick);
    }
    ~Alarms() {
        Stop();
        esp_timer_delete(end);
        esp_timer_delete(tick);
    }
    void Stop() {
        esp_timer_stop(end);
        esp_timer_stop(tick);
    }
    // Re-arms for the session's current state.
    void Arm(const Session& s, uint32_t now) {
        Stop();
        if (s.phase != Phase::Running) {
            return;
        }
        const int64_t left = static_cast<int32_t>(s.endMs - now);
        if (left <= 0) {
            return;
        }
        session_end = s.lastOne;
        esp_timer_start_once(end, left * 1000);
        // The display shows k seconds once at most k*1000 ms are left.
        int k = std::min<int64_t>(5, (left - 1) / 1000);
        if (k >= 1) {
            next_tick = k;
            esp_timer_start_once(tick, (left - k * 1000) * 1000);
        }
    }
};

const char* StatusText(const Session& s) {
    switch (s.phase) {
        case Phase::Running:
            return "Steeping";
        case Phase::Paused:
            return "Paused";
        case Phase::Done:
            return "Pour now";
        case Phase::SessionDone:
            return "Session done";
        default:
            return "Ready";
    }
}

void DrawTimer(const TeaInfo& tea, const Session& s, uint32_t now) {
    Canvas& canvas = Display::Get().canvas();
    canvas.Clear();
    ui::DrawHeader(canvas, Fit(tea.title, 200).c_str());
    canvas.Bitmap(12, 34, IconFor(tea, kTeaIcons64));

    char step[48];
    if (s.extra()) {
        std::snprintf(step, sizeof(step), "Steep %d  extra", s.step);
    } else {
        std::snprintf(step, sizeof(step), "Steep %d / %d", s.step, s.t.maxSteps);
    }
    canvas.Text(90, 38, step, FontSize::kLarge);
    canvas.Text(90, 68, StatusText(s), FontSize::kLarge);
    if (s.lastOne) {
        const int w = Canvas::TextWidth("LAST", FontSize::kLarge) + 12;
        canvas.FillRect(Canvas::kWidth - ui::kMargin - w, 36, w, 28, true);
        canvas.Text(Canvas::kWidth - ui::kMargin - w + 6, 38, "LAST", FontSize::kLarge, true);
    }

    const int left = s.displaySec(now);
    char mmss[24];
    std::snprintf(mmss, sizeof(mmss), "%02d:%02d", left / 60, left % 60);
    canvas.TextCentered(108, mmss, FontSize::kTimer);

    const int bar_x = 20;
    const int bar_w = Canvas::kWidth - 40;
    const uint32_t full = s.durationSec() * 1000U;
    const uint32_t rem = s.phase == Phase::Running ? static_cast<uint32_t>(left) * 1000U
                                                   : s.remainingMs;
    const int filled =
        full ? static_cast<int>((bar_w - 4) * (1.0f - static_cast<float>(std::min(rem, full)) /
                                                          full))
             : 0;
    canvas.Rect(bar_x, 200, bar_w, 14);
    canvas.FillRect(bar_x + 2, 202, filled, 10, true);

    std::string info = Duration(s.durationSec());
    if (tea.water_c > 0) {
        info += "   " + std::to_string(tea.water_c) + kDegree + "C";
    }
    if (tea.weight_g > 0) {
        info += "   " + Grams(tea.weight_g);
    }
    canvas.TextCentered(226, info.c_str(), FontSize::kLarge);
    ui::DrawFooter(canvas, "OK start/pause  UP/DN steep  hold OK more  hold UP end");
}

void RateScreen(const TeaInfo& tea) {
    float r = std::round(tea.rating * 2) / 2;
    std::string note;
    Board::Get().DrainButtons();
    while (true) {
        Canvas& canvas = Display::Get().canvas();
        canvas.Clear();
        ui::DrawHeader(canvas, "Rate");
        canvas.TextCentered(40, Fit(tea.title, Canvas::kWidth - 24, FontSize::kLarge).c_str(),
                            FontSize::kLarge);
        // Five cups, filled by the rating.
        const int cup = 48;
        const int gap = 14;
        const int x0 = (Canvas::kWidth - 5 * cup - 4 * gap) / 2;
        for (int i = 0; i < 5; ++i) {
            const int x = x0 + i * (cup + gap);
            const float fill = std::clamp(r - i, 0.0f, 1.0f);
            canvas.Rect(x, 96, cup, cup);
            canvas.Rect(x + 1, 97, cup - 2, cup - 2);
            if (fill > 0) {
                canvas.FillRect(x + 4, 100, static_cast<int>((cup - 8) * fill), cup - 8, true);
            }
        }
        char value[16];
        std::snprintf(value, sizeof(value), "%.1f / 5", r);
        canvas.TextCentered(164, value, FontSize::kHuge);
        if (!note.empty()) {
            canvas.TextCentered(218, note.c_str());
        }
        ui::DrawFooter(canvas, "UP/DN rating  OK save  hold UP skip");
        Display::Get().Show(Refresh::kFast);

        ButtonEvent event;
        ui::WaitButton(&event);
        if (event.action == ButtonAction::kLongPress && event.button == Button::kUp) {
            return;
        }
        if (event.action != ButtonAction::kClick) {
            continue;
        }
        if (event.button == Button::kUp) {
            r = std::min(5.0f, r + 0.5f);
        } else if (event.button == Button::kDown) {
            r = std::max(0.0f, r - 0.5f);
        } else {
            Busy("Rate", "Saving...");
            ApiErr e = tea::RateTea(tea.id, r);
            if (e == ApiErr::kNetwork) {
                e = tea::RateTea(tea.id, r);  // one retry for a Wi-Fi blip
            }
            if (e == ApiErr::kOk) {
                for (TeaInfo& t : g_cache.teas) {
                    if (t.id == tea.id) {
                        t.rating = r;
                    }
                }
                Busy("Rate", "Saved.");
                vTaskDelay(pdMS_TO_TICKS(800));
                return;
            }
            if (e == ApiErr::kForbidden) {
                ui::Message("Rate", {"Viewers can't rate teas in this collection."});
                return;
            }
            if (e == ApiErr::kUnauthorized) {
                ShowError("Rate", e);
                return;
            }
            note = "Couldn't save. OK retry, hold UP skip.";
        }
    }
}

void TimerScreen(const TeaInfo& tea) {
    Session s(tea.timing);
    Alarms alarms;
    uint32_t done_at = 0;
    uint32_t pour_at = 0;  // when the current steep ended
    TickType_t last_input = xTaskGetTickCount();
    Refresh refresh = Refresh::kFull;
    int drawn_sec = -1;
    int drawn_step = -1;
    Phase drawn_phase = Phase::Ready;
    bool drawn_last = false;
    Board::Get().DrainButtons();

    while (true) {
        uint32_t now = NowMs();
        if (s.tick(now)) {
            refresh = Refresh::kFull;  // clears ghosting at the end of every steep
            if (s.phase == Phase::SessionDone) {
                done_at = now;
            } else {
                pour_at = now;
            }
        }
        // The chime rings on over the rating screen.
        if (done_at != 0 && now - done_at > 1500) {
            alarms.Stop();
            return RateScreen(tea);
        }
        // Tea poured: the next steep comes up by itself, ready to start with OK.
        if (s.phase == Phase::Done && static_cast<int32_t>(now - pour_at) >= kAutoNextMs) {
            s.enter(now);
            sound::Play(sound::Sfx::kNextSteep);
            alarms.Arm(s, now);
        }
        const int sec = s.displaySec(now);
        if (refresh != Refresh::kFast || sec != drawn_sec || s.step != drawn_step ||
            s.phase != drawn_phase || s.lastOne != drawn_last) {
            DrawTimer(tea, s, now);
            Display::Get().Show(refresh);
            refresh = Refresh::kFast;
            drawn_sec = sec;
            drawn_step = s.step;
            drawn_phase = s.phase;
            drawn_last = s.lastOne;
        }

        // Wake at the next whole second while running; otherwise just for keys.
        now = NowMs();
        TickType_t wait = pdMS_TO_TICKS(1000);
        if (s.phase == Phase::Running) {
            const int32_t left = static_cast<int32_t>(s.endMs - now);
            wait = pdMS_TO_TICKS(left <= 0 ? 1 : (left - 1) % 1000 + 1);
        } else if (done_at != 0) {
            wait = pdMS_TO_TICKS(200);
        } else if (s.phase == Phase::Done) {
            const int32_t until = kAutoNextMs - static_cast<int32_t>(now - pour_at);
            wait = pdMS_TO_TICKS(std::clamp<int32_t>(until, 1, 1000));
        }
        ButtonEvent event;
        if (!ui::WaitButton(&event, std::max<TickType_t>(wait, 1))) {
            // No auto power-off while a steep runs or is paused.
            if ((s.phase == Phase::Ready || s.phase == Phase::Done) &&
                xTaskGetTickCount() - last_input > ui::IdlePowerOff()) {
                ui::PowerOff();
            }
            continue;
        }
        last_input = xTaskGetTickCount();
        if (done_at != 0) {
            continue;  // session over, the rating screen is coming
        }
        const int step_before = s.step;
        if (event.action == ButtonAction::kClick) {
            if (event.button == Button::kOk) {
                s.enter(NowMs());
            } else if (event.button == Button::kUp) {
                s.goTo(s.step + 1);
            } else {
                s.goTo(s.step - 1);
            }
        } else if (event.action == ButtonAction::kLongPress) {
            if (event.button == Button::kUp) {
                alarms.Stop();
                return RateScreen(tea);
            }
            if (event.button == Button::kOk) {
                std::vector<ui::MenuItem> items = {{"Back to timer", ""}, {"Restart steep", ""}};
                if (s.t.last > 0) {
                    items.push_back({"Do the last one", s.lastOne ? "on" : "off"});
                }
                items.push_back({"End session", ""});
                const int choice = ui::Menu("Steep", items);
                const bool has_last = s.t.last > 0;
                if (choice == 1) {
                    s.restart();
                } else if (choice == 2 && has_last) {
                    s.toggleLast();
                } else if (choice == (has_last ? 3 : 2)) {
                    alarms.Stop();
                    return RateScreen(tea);
                }
                refresh = Refresh::kFull;
            }
        }
        if (s.step > step_before) {
            sound::Play(sound::Sfx::kNextSteep);
        } else if (s.step < step_before) {
            sound::Play(sound::Sfx::kPrevSteep);
        }
        alarms.Arm(s, NowMs());
    }
}

// Tea card: the "Brew this?" step for both ways of picking a tea.
void ReadyScreen(const TeaInfo& tea) {
    Board::Get().DrainButtons();
    while (true) {
        Canvas& canvas = Display::Get().canvas();
        canvas.Clear();
        char title[24];
        std::snprintf(title, sizeof(title), "Tea #%d", tea.number);
        ui::DrawHeader(canvas, title);
        canvas.Bitmap(10, 36, IconFor(tea, kTeaIcons128));

        const int x = 152;
        const int width = Canvas::kWidth - x - ui::kMargin;
        int y = 34;
        const std::vector<std::string> lines = ui::WrapText(tea.title, width, FontSize::kLarge);
        for (size_t i = 0; i < lines.size() && i < 3; ++i) {
            const std::string line = i == 2 && lines.size() > 3 ? Fit(lines[i] + " ...", width,
                                                                      FontSize::kLarge)
                                                                : lines[i];
            canvas.Text(x, y, line.c_str(), FontSize::kLarge);
            y += 25;
        }
        y += 4;
        std::string kind = TypeLabel(tea);
        if (tea.year > 0) {
            kind += "  " + std::to_string(tea.year);
        }
        canvas.Text(x, y, Fit(kind, width).c_str());
        y += 20;
        if (!tea.vendor.empty()) {
            canvas.Text(x, y, Fit(tea.vendor, width).c_str());
            y += 20;
        }
        y += 6;
        std::string brew;
        if (tea.water_c > 0) {
            brew = std::to_string(tea.water_c) + kDegree + "C";
        }
        if (tea.weight_g > 0) {
            brew += (brew.empty() ? "" : "   ") + Grams(tea.weight_g);
        }
        if (!brew.empty()) {
            canvas.Text(x, y, brew.c_str(), FontSize::kLarge);
            y += 28;
        }
        const std::string first = "Steep 1: " + Duration(durationForStep(tea.timing, 1)) + "  (" +
                                  std::to_string(tea.timing.maxSteps) + " planned)";
        canvas.Text(x, y, Fit(first, width).c_str());
        y += 20;
        if (tea.timing.last > 0) {
            canvas.Text(x, y, ("Last steep: " + Duration(tea.timing.last)).c_str());
            y += 20;
        }
        if (tea.rating > 0) {
            canvas.Text(x, y, ("Rating " + Rating(tea.rating)).c_str());
        }
        ui::DrawFooter(canvas, "OK brew  hold UP back");
        Display::Get().Show(Refresh::kAuto);

        ButtonEvent event;
        ui::WaitButton(&event);
        if (event.action == ButtonAction::kLongPress && event.button == Button::kUp) {
            return;
        }
        if (event.action == ButtonAction::kClick && event.button == Button::kOk) {
            TimerScreen(tea);
            return;
        }
    }
}

// ---------- picking a tea ----------

void FilterScreen(int* filter, int* min_rating, bool* reload) {
    int selected = 0;
    while (true) {
        const std::string rating = *min_rating == 0 ? "any" : std::to_string(*min_rating) + "+";
        const int choice = ui::Menu("Filter",
                                    {{"Type", kFilters[*filter].label},
                                     {"Minimum rating", rating},
                                     {"Reload from TeaDB", ""},
                                     {"Done", ""}},
                                    selected);
        if (choice < 0 || choice == 3) {
            return;
        }
        selected = choice;
        if (choice == 0) {
            std::vector<ui::MenuItem> items;
            for (const Filter& f : kFilters) {
                items.push_back({f.label, ""});
            }
            const int pick = ui::Menu("Tea type", items, *filter);
            if (pick >= 0) {
                *filter = pick;
            }
        } else if (choice == 1) {
            const int pick = ui::Menu(
                "Minimum rating",
                {{"Any", ""}, {"1+", ""}, {"2+", ""}, {"3+", ""}, {"4+", ""}, {"5", ""}},
                *min_rating);
            if (pick >= 0) {
                *min_rating = pick;
            }
        } else {
            *reload = true;
            return;
        }
    }
}

std::string g_query;  // glyph bytes, kept between visits

// Opens the keyboard for the name search; false if cancelled.
bool AskQuery() {
    std::string query = g_query;
    if (!TextInput("Search teas", "Name, vendor or origin:", &query, true)) {
        return false;
    }
    g_query = query;
    return true;
}

// Returns false if the key was revoked (caller re-pairs).
bool BrowseScreen() {
    static int filter = 0;
    static int min_rating = 0;
    ApiErr e = EnsureLoaded(false);
    if (e != ApiErr::kOk) {
        return !ShowError("Browse teas", e);
    }
    constexpr int kFixedRows = 2;  // search, filter
    constexpr int kRow = 46;
    const int list_top = ui::kHeaderHeight + 4;
    const int visible = (Canvas::kHeight - ui::kFooterHeight - list_top) / kRow;
    int selected = 0;
    bool first = true;
    Board::Get().DrainButtons();

    while (true) {
        std::vector<const TeaInfo*> shown;
        const std::string folded = FoldAll(g_query);
        for (const TeaInfo& t : g_cache.teas) {
            if (Matches(t, filter, min_rating) && MatchesQuery(t, folded)) {
                shown.push_back(&t);
            }
        }
        const int count = static_cast<int>(shown.size()) + kFixedRows;
        selected = std::clamp(selected, 0, count - 1);
        const int first_row = std::clamp(selected - visible / 2, 0, std::max(0, count - visible));

        Canvas& canvas = Display::Get().canvas();
        canvas.Clear();
        const std::string db = tea::DbName();
        char title[64];
        std::snprintf(title, sizeof(title), "%s (%d)", db.empty() ? "Teas" : db.c_str(),
                      count - kFixedRows);
        ui::DrawHeader(canvas, Fit(title, 200).c_str());
        for (int row = 0; row < visible && first_row + row < count; ++row) {
            const int index = first_row + row;
            const int y = list_top + row * kRow;
            const bool active = index == selected;
            if (active) {
                canvas.FillRect(4, y, Canvas::kWidth - 8, kRow - 2, true);
            } else if (index >= kFixedRows) {
                canvas.HLine(56, y + kRow - 2, Canvas::kWidth - 64);
            }
            if (index < kFixedRows) {
                std::string label;
                if (index == 0) {
                    label = g_query.empty() ? "Search by name..." : "Search: " + g_query;
                } else {
                    label = std::string("Filter: ") + kFilters[filter].label;
                    label += min_rating > 0 ? ", rating " + std::to_string(min_rating) + "+" : "";
                }
                canvas.Text(ui::kMargin, y + 12,
                            Fit(label, Canvas::kWidth - 2 * ui::kMargin).c_str(),
                            FontSize::kSmall, active);
                if (index == 1 && !active) {
                    canvas.HLine(4, y + kRow - 2, Canvas::kWidth - 8);
                }
                continue;
            }
            const TeaInfo& t = *shown[index - kFixedRows];
            canvas.Bitmap(10, y + 2, IconFor(t, kTeaIcons40), active);
            const int text_x = 58;
            const int width = Canvas::kWidth - text_x - ui::kMargin;
            canvas.Text(text_x, y + 3, Fit(t.title, width).c_str(), FontSize::kSmall, active);
            // Second line: number, type, year and vendor; the rating keeps the right edge.
            std::string meta = "#" + std::to_string(t.number) + "  " + TypeLabel(t);
            if (t.year > 0) {
                meta += "  " + std::to_string(t.year);
            }
            if (!t.vendor.empty()) {
                meta += "  \x95  " + t.vendor;  // bullet in Windows-1251
            }
            int meta_width = width;
            if (t.rating > 0) {
                const std::string rating = Rating(t.rating);
                const int rating_width = Canvas::TextWidth(rating.c_str());
                canvas.Text(text_x + width - rating_width, y + 23, rating.c_str(),
                            FontSize::kSmall, active);
                meta_width -= rating_width + 10;
            }
            canvas.Text(text_x, y + 23, Fit(meta, meta_width).c_str(), FontSize::kSmall, active);
        }
        if (count == kFixedRows) {
            canvas.TextCentered(160, g_cache.teas.empty() ? "No teas in this collection."
                                                          : "No teas match.");
        }
        ui::DrawFooter(canvas, "UP/DN move  OK open  hold UP back");
        Display::Get().Show(first ? Refresh::kAuto : Refresh::kFast);
        first = false;

        ButtonEvent event;
        ui::WaitButton(&event);
        if (event.action == ButtonAction::kLongPress && event.button == Button::kUp) {
            return true;
        }
        if (event.action != ButtonAction::kClick) {
            continue;
        }
        if (event.button == Button::kUp) {
            selected = (selected + count - 1) % count;
        } else if (event.button == Button::kDown) {
            selected = (selected + 1) % count;
        } else if (selected == 0) {
            AskQuery();
            selected = kFixedRows;
            first = true;
        } else if (selected == 1) {
            bool reload = false;
            FilterScreen(&filter, &min_rating, &reload);
            if (reload && (e = EnsureLoaded(true)) != ApiErr::kOk && ShowError("Browse teas", e)) {
                return false;
            }
            first = true;
        } else {
            const TeaInfo picked = *shown[selected - kFixedRows];
            ReadyScreen(picked);
            first = true;
        }
    }
}

// Digit picker; returns false if the key was revoked (caller re-pairs).
bool ByNumberScreen() {
    int digits = 3;
    if (g_cache.valid() && !g_cache.teas.empty()) {
        digits = static_cast<int>(std::to_string(g_cache.teas.back().number).size());
    }
    std::vector<int> value(digits, 0);
    int cursor = 0;
    Board::Get().DrainButtons();
    bool first = true;
    while (true) {
        Canvas& canvas = Display::Get().canvas();
        canvas.Clear();
        ui::DrawHeader(canvas, "Tea by number");
        canvas.TextCentered(44, "The number is shown as #12 on the web.");
        const int cell = 56;
        const int x0 = (Canvas::kWidth - digits * cell) / 2;
        canvas.Text(x0 - 40, 112, "#", FontSize::kHuge);
        for (int i = 0; i < digits; ++i) {
            const int x = x0 + i * cell;
            const char text[2] = {static_cast<char>('0' + value[i]), 0};
            const int w = Canvas::TextWidth(text, FontSize::kHuge);
            if (i == cursor) {
                canvas.FillRect(x + 2, 100, cell - 4, 64, true);
                canvas.Text(x + (cell - w) / 2, 112, text, FontSize::kHuge, true);
            } else {
                canvas.Rect(x + 2, 100, cell - 4, 64);
                canvas.Text(x + (cell - w) / 2, 112, text, FontSize::kHuge);
            }
        }
        canvas.TextCentered(190, cursor == digits - 1 ? "OK: find this tea" : "OK: next digit");
        ui::DrawFooter(canvas, "UP/DN digit  OK next  hold OK find  hold UP back");
        Display::Get().Show(first ? Refresh::kAuto : Refresh::kFast);
        first = false;

        ButtonEvent event;
        ui::WaitButton(&event);
        bool find = false;
        if (event.action == ButtonAction::kLongPress) {
            if (event.button == Button::kUp) {
                return true;
            }
            find = event.button == Button::kOk;
        } else if (event.button == Button::kUp) {
            value[cursor] = (value[cursor] + 1) % 10;
        } else if (event.button == Button::kDown) {
            value[cursor] = (value[cursor] + 9) % 10;
        } else if (cursor < digits - 1) {
            ++cursor;
        } else {
            find = true;
        }
        if (!find) {
            continue;
        }
        int number = 0;
        for (int d : value) {
            number = number * 10 + d;
        }
        TeaInfo found;
        bool ok = false;
        if (g_cache.valid()) {
            for (const TeaInfo& t : g_cache.teas) {
                if (t.number == number) {
                    found = t;
                    ok = true;
                }
            }
        }
        if (!ok) {
            Busy("Tea by number", "Looking it up...");
            const ApiErr e = tea::TeaByNumber(number, &found);
            if (e == ApiErr::kNotFound) {
                ui::Message("Tea by number", {"No tea #" + std::to_string(number) + "."});
            } else if (e != ApiErr::kOk) {
                if (ShowError("Tea by number", e)) {
                    return false;
                }
            } else {
                ok = true;
            }
        }
        if (ok) {
            ReadyScreen(found);
        }
        first = true;
    }
}

}  // namespace

void RunTeaApp() {
    const ui::IdleMinutes idle(kIdleMinutes);
    sound::Init();
    sound::SetVolume(tea::Volume());
    sound::Play(sound::Sfx::kStartup);
    if (!EnsureReady()) {
        return;
    }
    int selected = 0;
    while (true) {
        const std::string db = tea::DbName();
        const int choice = ui::Menu(
            "Tea timer",
            {{"Browse teas", db}, {"Search by name", ""}, {"Tea by number", ""}, {"Settings", ""}},
            selected);
        if (choice < 0) {
            return;
        }
        selected = choice;
        bool still_paired = true;
        if (choice == 0) {
            still_paired = BrowseScreen();
        } else if (choice == 1) {
            if (AskQuery()) {
                still_paired = BrowseScreen();
            }
        } else if (choice == 2) {
            still_paired = ByNumberScreen();
        } else {
            SettingsScreen();
        }
        if ((!still_paired || !tea::Paired()) && (!PairScreen() || !EnsureReady())) {
            return;
        }
    }
}
