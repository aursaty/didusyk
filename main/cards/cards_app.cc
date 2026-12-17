// Cards: BlaBlaCards flashcard review, offline with sync to cards.heritage.red.
#include <cstdint>
#include <ctime>
#include <string>
#include <vector>

#include "apps.h"
#include "cards/cards_api.h"
#include "cards/cards_store.h"
#include "ui.h"
#include "wifi_manager.h"

namespace {

using cards::ApiErr;

// Answers reached the server since the offline forecast was last refreshed.
bool g_uploaded = false;

void Busy(const char* line) {
    ui::Message("Cards", {line}, false);
}

// ---------- setup screens ----------

bool PairScreen() {
    while (true) {
        Busy("Asking Cards for a code...");
        std::string code;
        std::string token;
        ApiErr e = cards::StartPairing(&code, &token);
        if (e != ApiErr::kOk) {
            ui::Message("Pair device", {cards::ErrText(e)});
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
            canvas.TextCentered(44, "On the web, open Settings");
            canvas.TextCentered(64, "-> Pair a device, and enter this code:");
            canvas.TextCentered(104, shown.c_str(), FontSize::kHuge);
            canvas.TextCentered(160, cards::kHost);
            canvas.TextCentered(200, note.c_str());
            ui::DrawFooter(canvas, "hold UP cancel");
            Display::Get().Show(Refresh::kAuto);

            ButtonEvent event;
            if (ui::WaitButton(&event, pdMS_TO_TICKS(3000)) &&
                event.action == ButtonAction::kLongPress && event.button == Button::kUp) {
                return false;
            }
            e = cards::PollPairing(token);
            if (e == ApiErr::kOk) {
                ui::Message("Pair device", {"Paired. This device can now review your cards."});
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

// Waits for the saved Wi-Fi to come up (no prompt: Cards works offline).
bool TryConnect() {
    WifiManager& wifi = WifiManager::Get();
    if (!wifi.IsConnected() && !wifi.SavedSsid().empty()) {
        Busy("Connecting to Wi-Fi...");
        for (int i = 0; i < 100 && !wifi.IsConnected(); ++i) {
            vTaskDelay(pdMS_TO_TICKS(100));
        }
    }
    return wifi.IsConnected();
}

// NTP sets the clock shortly after Wi-Fi comes up; give it a moment so the
// first answer isn't refused.
void WaitForClock() {
    for (int i = 0; i < 50 && !cards::store::ClockPlausible(); ++i) {
        if (i == 5) {
            Busy("Setting the clock...");
        }
        vTaskDelay(pdMS_TO_TICKS(100));
    }
}

// ---------- session ----------

// Sends the waiting answers in batches of at most 1000. A batch is dropped
// from flash only after a 2xx; its "knew it" cards also leave the saved
// session, so they don't come back offline if the next fetch fails.
ApiErr UploadPending() {
    while (true) {
        // Smaller than the server's 1000 cap: the batch's strings sit in
        // internal RAM, which the TLS handshake also needs.
        const std::vector<cards::Pending> batch = cards::store::LoadPending(200);
        if (batch.empty()) {
            return ApiErr::kOk;
        }
        const ApiErr e = cards::PostReviews(batch);
        if (e != ApiErr::kOk) {
            return e;
        }
        std::vector<std::string> ids;
        std::vector<std::string> known;
        for (const cards::Pending& p : batch) {
            ids.push_back(p.id);
            if (p.good) {
                known.push_back(p.card_id);
            }
        }
        g_uploaded = true;
        // If the session can't be rewritten keep the batch: it is re-sent
        // later (the server ignores known ids) instead of "knew it" cards
        // coming back offline with nothing to filter them.
        if (!cards::store::DropCardsFromSession(known) || !cards::store::RemovePending(ids)) {
            return ApiErr::kOther;
        }
    }
}

// Uploads, pairing again once if the key was revoked.
ApiErr SyncPending() {
    ApiErr e = UploadPending();
    if (e == ApiErr::kUnauthorized && PairScreen()) {
        e = UploadPending();
    }
    return e;
}

// Leaves out cards already answered "knew it" here but not yet uploaded.
void DropKnown(std::vector<cards::Card>* queue) {
    for (const cards::Pending& p : cards::store::LoadPending(SIZE_MAX)) {
        if (!p.good) {
            continue;
        }
        for (size_t i = 0; i < queue->size(); ++i) {
            if ((*queue)[i].id == p.card_id) {
                queue->erase(queue->begin() + i);
                break;
            }
        }
    }
}

// Uploads the waiting answers, then fetches a session (an extra one if
// asked), pairing again once if the key was refused. kOk only with a
// session body that parsed.
ApiErr Fetch(bool extra, std::string* raw, std::vector<cards::Card>* queue, time_t* ends_at) {
    // A refused key that wasn't renewed means no fetch either.
    if (SyncPending() == ApiErr::kUnauthorized) {
        return ApiErr::kUnauthorized;
    }
    ApiErr e = cards::FetchSession(raw, extra);
    if (e == ApiErr::kUnauthorized && PairScreen()) {
        e = cards::FetchSession(raw, extra);
    }
    if (e == ApiErr::kOk && !cards::ParseSession(*raw, queue, ends_at)) {
        e = ApiErr::kOther;
    }
    return e;
}

struct Session {
    std::vector<cards::Card> queue;
    bool online = false;  // fetched just now, not the copy saved in flash
    time_t ends_at = 0;   // end of the study day it is for; 0 if unknown
};

// The saved copy is from an earlier study day (or doesn't say which).
bool Stale(const Session& s) {
    return s.ends_at == 0 || !cards::store::ClockPlausible() || time(nullptr) >= s.ends_at;
}

// Local midnight ending today: the study day the server would give.
time_t EndOfToday() {
    const time_t now = time(nullptr);
    tm t;
    localtime_r(&now, &t);
    t.tm_hour = t.tm_min = t.tm_sec = 0;
    t.tm_mday += 1;
    t.tm_isdst = -1;
    return mktime(&t);
}

// Today's cards: fresh from the server when online, else the copy saved in
// flash, or offline on a new day, the next forecast day. False (after
// telling the user) when there is nothing to review with.
bool OpenSession(Session* s) {
    if (WifiManager::Get().IsConnected()) {
        WaitForClock();
        Busy("Getting today's cards...");
        std::string raw;
        if (Fetch(false, &raw, &s->queue, &s->ends_at) == ApiErr::kOk) {
            cards::store::SaveSession(raw);
            s->online = true;
        }
    }
    if (!s->online) {
        std::string raw;
        bool saved = cards::store::LoadSession(&raw) &&
                     cards::ParseSession(raw, &s->queue, &s->ends_at);
        // Each new study day offline uses up one forecast day.
        if ((!saved || Stale(*s)) && cards::store::ClockPlausible() &&
            cards::store::PromoteAhead(EndOfToday())) {
            saved = cards::store::LoadSession(&raw) &&
                    cards::ParseSession(raw, &s->queue, &s->ends_at);
        }
        if (!saved) {
            ui::Message("Cards", {"No cards yet.", "Connect to Wi-Fi once."});
            return false;
        }
    }
    DropKnown(&s->queue);
    return true;
}

// The forecast covers all the days after `today_ends`, made since the last
// answers were sent.
bool AheadCurrent(time_t today_ends) {
    if (g_uploaded || cards::store::AheadLeft() < cards::store::kAheadDays) {
        return false;
    }
    std::string raw;
    std::vector<cards::Card> unused;
    time_t ends_at = 0;
    return cards::store::LoadNextAhead(&raw) && cards::ParseSession(raw, &unused, &ends_at) &&
           ends_at > today_ends;
}

// Online: fetches the forecast for the next study days, so the app keeps
// working that many days without Wi-Fi.
void KeepForOffline(time_t today_ends) {
    if (!WifiManager::Get().IsConnected() || !cards::Paired() || AheadCurrent(today_ends)) {
        return;
    }
    Busy("Saving cards for offline...");
    time_t previous = today_ends;
    for (int day = 1; day <= cards::store::kAheadDays; ++day) {
        std::string raw;
        std::vector<cards::Card> unused;
        time_t ends_at = 0;
        // Each day must end after the one before: a server that doesn't know
        // ?ahead sends today's session.
        if (cards::FetchAhead(day, &raw) != ApiErr::kOk ||
            !cards::ParseSession(raw, &unused, &ends_at) || ends_at <= previous ||
            !cards::store::StageAhead(day, raw)) {
            return;
        }
        previous = ends_at;
    }
    if (cards::store::CommitAhead()) {
        g_uploaded = false;
    }
}

// ---------- review screens ----------

constexpr int kContentW = Canvas::kWidth - 2 * ui::kMargin;
constexpr int kTopY = 4;          // counter and clock row
constexpr int kCaptionY = 30;     // headword on the back
constexpr int kDefTop = 56;       // definition zone starts here
constexpr int kDefBottomWithTranslation = 246;
constexpr int kDefBottomAlone = 290;
constexpr int kRuleY = 250;
constexpr int kTranslationY = 256;
constexpr int kDefMaxLines = 7;
constexpr int kTranslationMaxLines = 2;
constexpr int kFrontMaxLines = 3;

// Text trimmed to `width`, ending in "..." if something was cut.
std::string Fit(const std::string& text, int width, FontSize size) {
    if (Canvas::TextWidth(text.c_str(), size) <= width) {
        return text;
    }
    std::string out = text;
    while (!out.empty() && Canvas::TextWidth((out + "...").c_str(), size) > width) {
        out.pop_back();
    }
    return out + "...";
}

// Wraps `text` to at most `max_lines` lines; the last one ends in "..." if
// there was more.
std::vector<std::string> FitLines(const std::string& text, int width, FontSize size,
                                  size_t max_lines) {
    std::vector<std::string> lines = ui::WrapText(text, width, size);
    for (std::string& line : lines) {
        line = Fit(line, width, size);  // WrapText never breaks a single over-wide word
    }
    if (lines.size() > max_lines) {
        lines.resize(max_lines);
        lines.back() = Fit(lines.back() + "...", width, size);
    }
    return lines;
}

// Draws `lines` centred horizontally, as a block centred in [top, bottom).
void DrawBlock(Canvas& canvas, const std::vector<std::string>& lines, FontSize size, int top,
               int bottom) {
    const int line_h = Canvas::LineHeight(size);
    const int block_h = static_cast<int>(lines.size()) * line_h;
    int y = top + (bottom - top - block_h) / 2;
    for (const std::string& line : lines) {
        canvas.TextCentered(y, line.c_str(), size);
        y += line_h;
    }
}

void DrawCard(const cards::Card& card, size_t left, bool flipped) {
    Canvas& canvas = Display::Get().canvas();
    canvas.Clear();
    canvas.Text(ui::kMargin, kTopY, std::to_string(left).c_str());
    ui::DrawClock(canvas, Canvas::kWidth - ui::kMargin - ui::ClockWidth(), kTopY);
    if (!flipped) {
        const int top = ui::kHeaderHeight;
        const int bottom = Canvas::kHeight;
        if (Canvas::TextWidth(card.front.c_str(), FontSize::kHuge) <= kContentW) {
            DrawBlock(canvas, {card.front}, FontSize::kHuge, top, bottom);
        } else {
            DrawBlock(canvas, FitLines(card.front, kContentW, FontSize::kLarge, kFrontMaxLines),
                      FontSize::kLarge, top, bottom);
        }
        return;
    }
    canvas.Text(ui::kMargin, kCaptionY, Fit(card.front, kContentW, FontSize::kSmall).c_str());
    if (card.definition.empty()) {
        // The translation takes the definition's place, large.
        DrawBlock(canvas, FitLines(card.translation, kContentW, FontSize::kLarge, kDefMaxLines),
                  FontSize::kLarge, kDefTop, kDefBottomAlone);
        return;
    }
    const bool has_translation = !card.translation.empty();
    DrawBlock(canvas, FitLines(card.definition, kContentW, FontSize::kLarge, kDefMaxLines),
              FontSize::kLarge, kDefTop, has_translation ? kDefBottomWithTranslation : kDefBottomAlone);
    if (has_translation) {
        canvas.HLine(ui::kMargin, kRuleY, kContentW);
        const int line_h = Canvas::LineHeight(FontSize::kSmall);
        int y = kTranslationY;
        for (const std::string& line :
             FitLines(card.translation, kContentW, FontSize::kSmall, kTranslationMaxLines)) {
            canvas.TextCentered(y, line.c_str(), FontSize::kSmall);
            y += line_h;
        }
    }
}

// Writes the answer to flash before the screen moves on. False (with the
// reason shown) means the answer was not recorded and the card stays.
bool Record(const cards::Card& card, bool good) {
    if (!cards::store::ClockPlausible()) {
        ui::Message("Cards", {"Clock not set.", "Connect to Wi-Fi once."});
        return false;
    }
    cards::Pending p;
    p.id = cards::store::NewUuid();
    p.card_id = card.id;
    p.good = good;
    p.reviewed_at = cards::store::NowIsoUtc();
    if (!cards::store::AppendPending(p)) {
        ui::Message("Cards", {"Can't save the answer.", "Is the storage full?"});
        return false;
    }
    return true;
}

// Sends what was answered so far, if online.
void SendAnswers() {
    if (WifiManager::Get().IsConnected()) {
        Busy("Sending your answers...");
        SyncPending();
    }
}

// False when the user left before the queue emptied.
bool RunReview(std::vector<cards::Card> queue) {
    bool flipped = false;
    Board::Get().DrainButtons();
    while (!queue.empty()) {
        DrawCard(queue.front(), queue.size(), flipped);
        Display::Get().Show(Refresh::kAuto);

        ButtonEvent event;
        ui::WaitButton(&event);
        if (event.action == ButtonAction::kLongPress && event.button == Button::kUp) {
            SendAnswers();
            return false;
        }
        if (event.action != ButtonAction::kClick) {
            continue;
        }
        if (!flipped) {
            flipped = event.button == Button::kOk;
            continue;
        }
        if (event.button != Button::kOk && event.button != Button::kUp) {
            continue;
        }
        const bool good = event.button == Button::kOk;
        if (!Record(queue.front(), good)) {
            continue;
        }
        cards::Card answered = std::move(queue.front());
        queue.erase(queue.begin());
        if (!good) {
            queue.push_back(std::move(answered));
        }
        flipped = false;
    }
    SendAnswers();
    return true;
}

}  // namespace

void RunCardsApp() {
    if (TryConnect() && !cards::Paired() && !PairScreen()) {
        return;
    }
    Session session;
    if (!OpenSession(&session)) {
        return;
    }
    const bool finished = RunReview(std::move(session.queue));
    if (session.online) {
        KeepForOffline(session.ends_at);
    }
    if (!finished) {
        return;
    }
    if (!session.online) {
        // An emptied copy from an earlier day says nothing about today.
        if (Stale(session)) {
            ui::Message("Cards", {"Offline.", "Connect to Wi-Fi for today's cards."});
        } else {
            ui::Message("Cards", {"Done for today."});
        }
        return;
    }
    // Extra sessions, as many as wanted: studied cards mixed with new ones.
    while (ui::Menu("Done for today", {{"Extra session", ""}}, 0, "OK start  hold UP exit") == 0) {
        Busy("Getting more cards...");
        std::string raw;
        std::vector<cards::Card> queue;
        const ApiErr e = Fetch(true, &raw, &queue, nullptr);
        if (e != ApiErr::kOk) {
            ui::Message("Cards", {cards::ErrText(e)});
            return;
        }
        DropKnown(&queue);
        if (queue.empty()) {
            ui::Message("Cards", {"No more cards."});
            return;
        }
        const bool more = RunReview(std::move(queue));
        KeepForOffline(session.ends_at);
        if (!more) {
            return;
        }
    }
}
