#include "cards/cards_store.h"

#include <cstdio>
#include <cstring>
#include <ctime>

#include "cJSON.h"
#include "esp_log.h"
#include "esp_random.h"

namespace cards::store {
namespace {

constexpr char kTag[] = "cards_store";
constexpr char kSessionPath[] = "/books/cards_session.json";
constexpr char kSessionTmp[] = "/books/cards_session.tmp";
constexpr char kPendingPath[] = "/books/cards_pending.jsonl";
constexpr char kPendingTmp[] = "/books/cards_pending.tmp";

std::string AheadPath(int day) {
    return "/books/cards_ahead_" + std::to_string(day) + ".json";
}
std::string AheadTmp(int day) {
    return "/books/cards_ahead_" + std::to_string(day) + ".tmp";
}
std::string AheadStaged(int day) {
    return "/books/cards_ahead_" + std::to_string(day) + ".new";
}

bool Exists(const char* path) {
    FILE* file = std::fopen(path, "rb");
    if (file != nullptr) {
        std::fclose(file);
    }
    return file != nullptr;
}

// SPIFFS rename does not replace an existing file, so a replace is
// remove + rename. If power is cut in between, the finished temp file is
// still there: Recover() completes the swap the next time the file is read.
bool Replace(const char* path, const char* tmp) {
    std::remove(path);
    return std::rename(tmp, path) == 0;
}

void Recover(const char* path, const char* tmp) {
    if (!Exists(path) && Exists(tmp)) {
        std::rename(tmp, path);
    }
}

bool ReadAll(const char* path, std::string* out) {
    FILE* file = std::fopen(path, "rb");
    if (file == nullptr) {
        return false;
    }
    out->clear();
    char buffer[512];
    size_t n;
    while ((n = std::fread(buffer, 1, sizeof(buffer), file)) > 0) {
        out->append(buffer, n);
    }
    const bool ok = std::ferror(file) == 0;
    std::fclose(file);
    return ok;
}

// Writes `data` to `tmp` completely, then swaps it into `path`.
bool WriteReplacing(const char* path, const char* tmp, const std::string& data) {
    FILE* file = std::fopen(tmp, "wb");
    if (file == nullptr) {
        return false;
    }
    const bool wrote = std::fwrite(data.data(), 1, data.size(), file) == data.size();
    const bool closed = std::fclose(file) == 0;
    if (!wrote || !closed) {
        std::remove(tmp);
        return false;
    }
    return Replace(path, tmp);
}

// "YYYY-MM-DDTHH:MM:SSZ"
std::string IsoUtc(time_t at) {
    tm t;
    gmtime_r(&at, &t);
    char text[24];
    std::strftime(text, sizeof(text), "%Y-%m-%dT%H:%M:%SZ", &t);
    return text;
}

// The first day with a forecast left, 0 if none.
int NextAheadDay() {
    for (int day = 1; day <= kAheadDays; ++day) {
        if (Exists(AheadPath(day).c_str())) {
            return day;
        }
    }
    return 0;
}

std::vector<std::string> ReadPendingLines() {
    Recover(kPendingPath, kPendingTmp);
    std::vector<std::string> lines;
    std::string all;
    if (!ReadAll(kPendingPath, &all)) {
        return lines;
    }
    size_t start = 0;
    while (start < all.size()) {
        size_t end = all.find('\n', start);
        if (end == std::string::npos) {
            end = all.size();
        }
        if (end > start) {
            lines.push_back(all.substr(start, end - start));
        }
        start = end + 1;
    }
    return lines;
}

}  // namespace

bool ClockPlausible() {
    return time(nullptr) >= kMinPlausibleEpoch;
}

bool SaveSession(const std::string& raw_body) {
    return WriteReplacing(kSessionPath, kSessionTmp, raw_body);
}

bool LoadSession(std::string* raw_body) {
    Recover(kSessionPath, kSessionTmp);
    return ReadAll(kSessionPath, raw_body);
}

bool DropCardsFromSession(const std::vector<std::string>& card_ids) {
    if (card_ids.empty()) {
        return true;
    }
    std::string raw;
    if (!LoadSession(&raw)) {
        return true;  // nothing saved, nothing to drop
    }
    cJSON* json = cJSON_Parse(raw.c_str());
    cJSON* list = json != nullptr ? cJSON_GetObjectItemCaseSensitive(json, "cards") : nullptr;
    if (!cJSON_IsArray(list)) {
        cJSON_Delete(json);
        return true;  // unreadable copy: it is replaced by the next fetch
    }
    for (int i = cJSON_GetArraySize(list) - 1; i >= 0; --i) {
        const cJSON* id = cJSON_GetObjectItemCaseSensitive(cJSON_GetArrayItem(list, i), "id");
        if (!cJSON_IsString(id)) {
            continue;
        }
        for (const std::string& dropped : card_ids) {
            if (dropped == id->valuestring) {
                cJSON_Delete(cJSON_DetachItemFromArray(list, i));
                break;
            }
        }
    }
    char* text = cJSON_PrintUnformatted(json);
    cJSON_Delete(json);
    if (text == nullptr) {
        return false;
    }
    const bool saved = SaveSession(text);
    if (!saved) {
        ESP_LOGW(kTag, "could not rewrite the saved session");
    }
    cJSON_free(text);
    return saved;
}

bool StageAhead(int day, const std::string& raw_body) {
    return WriteReplacing(AheadStaged(day).c_str(), AheadTmp(day).c_str(), raw_body);
}

bool CommitAhead() {
    bool ok = true;
    for (int day = 1; day <= kAheadDays; ++day) {
        ok = Replace(AheadPath(day).c_str(), AheadStaged(day).c_str()) && ok;
    }
    return ok;
}

int AheadLeft() {
    int left = 0;
    for (int day = 1; day <= kAheadDays; ++day) {
        left += Exists(AheadPath(day).c_str()) ? 1 : 0;
    }
    return left;
}

bool LoadNextAhead(std::string* raw_body) {
    const int day = NextAheadDay();
    return day > 0 && ReadAll(AheadPath(day).c_str(), raw_body);
}

bool PromoteAhead(time_t ends_at) {
    const int day = NextAheadDay();
    std::string raw;
    if (day == 0 || !ReadAll(AheadPath(day).c_str(), &raw)) {
        return false;
    }
    cJSON* next = cJSON_Parse(raw.c_str());
    cJSON* list = next != nullptr ? cJSON_GetObjectItemCaseSensitive(next, "cards") : nullptr;
    if (!cJSON_IsArray(list)) {
        cJSON_Delete(next);
        std::remove(AheadPath(day).c_str());  // unreadable: skip to the next day
        return PromoteAhead(ends_at);
    }
    // The old session's leftovers first, then the day's cards it doesn't hold.
    cJSON* merged = cJSON_CreateArray();
    cJSON* old = LoadSession(&raw) ? cJSON_Parse(raw.c_str()) : nullptr;
    const cJSON* old_list = old != nullptr ? cJSON_GetObjectItemCaseSensitive(old, "cards") : nullptr;
    const cJSON* item = nullptr;
    if (cJSON_IsArray(old_list)) {
        cJSON_ArrayForEach(item, old_list) {
            cJSON_AddItemToArray(merged, cJSON_Duplicate(item, true));
        }
    }
    cJSON_ArrayForEach(item, list) {
        const cJSON* id = cJSON_GetObjectItemCaseSensitive(item, "id");
        bool held = false;
        const cJSON* kept = nullptr;
        cJSON_ArrayForEach(kept, merged) {
            const cJSON* kept_id = cJSON_GetObjectItemCaseSensitive(kept, "id");
            if (cJSON_IsString(id) && cJSON_IsString(kept_id) &&
                std::strcmp(id->valuestring, kept_id->valuestring) == 0) {
                held = true;
                break;
            }
        }
        if (!held) {
            cJSON_AddItemToArray(merged, cJSON_Duplicate(item, true));
        }
    }
    cJSON_Delete(old);
    cJSON_ReplaceItemInObjectCaseSensitive(next, "cards", merged);
    cJSON_DeleteItemFromObjectCaseSensitive(next, "ends_at");
    cJSON_AddStringToObject(next, "ends_at", IsoUtc(ends_at).c_str());
    char* text = cJSON_PrintUnformatted(next);
    cJSON_Delete(next);
    if (text == nullptr) {
        return false;
    }
    const bool saved = SaveSession(text);
    cJSON_free(text);
    if (saved) {
        std::remove(AheadPath(day).c_str());
    }
    return saved;
}

bool AppendPending(const Pending& p) {
    cJSON* o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "id", p.id.c_str());
    cJSON_AddStringToObject(o, "card_id", p.card_id.c_str());
    cJSON_AddStringToObject(o, "rating", p.good ? "good" : "again");
    cJSON_AddStringToObject(o, "reviewed_at", p.reviewed_at.c_str());
    char* text = cJSON_PrintUnformatted(o);
    cJSON_Delete(o);
    if (text == nullptr) {
        return false;
    }
    // A leading newline ends any half-written line a power cut left behind, so
    // it can't swallow this answer; blank lines are skipped when reading.
    const std::string line = std::string("\n") + text + "\n";
    cJSON_free(text);
    Recover(kPendingPath, kPendingTmp);
    FILE* file = std::fopen(kPendingPath, "ab");
    if (file == nullptr) {
        return false;
    }
    const bool wrote = std::fwrite(line.data(), 1, line.size(), file) == line.size();
    const bool flushed = std::fflush(file) == 0;
    const bool closed = std::fclose(file) == 0;
    return wrote && flushed && closed;
}

std::vector<Pending> LoadPending(size_t max) {
    std::vector<Pending> out;
    for (const std::string& line : ReadPendingLines()) {
        if (out.size() >= max) {
            break;
        }
        cJSON* o = cJSON_Parse(line.c_str());
        const cJSON* id = cJSON_GetObjectItemCaseSensitive(o, "id");
        const cJSON* card = cJSON_GetObjectItemCaseSensitive(o, "card_id");
        const cJSON* rating = cJSON_GetObjectItemCaseSensitive(o, "rating");
        const cJSON* at = cJSON_GetObjectItemCaseSensitive(o, "reviewed_at");
        if (cJSON_IsString(id) && cJSON_IsString(card) && cJSON_IsString(rating) &&
            cJSON_IsString(at)) {
            Pending p;
            p.id = id->valuestring;
            p.card_id = card->valuestring;
            p.good = std::strcmp(rating->valuestring, "good") == 0;
            p.reviewed_at = at->valuestring;
            out.push_back(std::move(p));
        }
        cJSON_Delete(o);
    }
    return out;
}

bool RemovePending(const std::vector<std::string>& ids) {
    std::string rest;
    for (const std::string& line : ReadPendingLines()) {
        cJSON* o = cJSON_Parse(line.c_str());
        const cJSON* id = cJSON_GetObjectItemCaseSensitive(o, "id");
        bool keep = cJSON_IsString(id);  // unreadable lines are dropped
        for (size_t i = 0; keep && i < ids.size(); ++i) {
            keep = ids[i] != id->valuestring;
        }
        cJSON_Delete(o);
        if (keep) {
            rest += line;
            rest += '\n';
        }
    }
    if (rest.empty()) {
        return std::remove(kPendingPath) == 0 || !Exists(kPendingPath);
    }
    return WriteReplacing(kPendingPath, kPendingTmp, rest);
}

std::string NewUuid() {
    uint8_t b[16];
    esp_fill_random(b, sizeof(b));
    b[6] = (b[6] & 0x0f) | 0x40;
    b[8] = (b[8] & 0x3f) | 0x80;
    char text[37];
    std::snprintf(text, sizeof(text),
                  "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x", b[0],
                  b[1], b[2], b[3], b[4], b[5], b[6], b[7], b[8], b[9], b[10], b[11], b[12],
                  b[13], b[14], b[15]);
    return text;
}

std::string NowIsoUtc() {
    if (!ClockPlausible()) {
        return "";
    }
    return IsoUtc(time(nullptr));
}

}  // namespace cards::store
