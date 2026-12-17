#ifndef READER_CARDS_CARDS_STORE_H_
#define READER_CARDS_CARDS_STORE_H_

#include <cstddef>
#include <ctime>
#include <string>
#include <vector>

#include "cards/cards_api.h"

// Flash store for the Cards app: the saved session (the server's JSON,
// verbatim) and the answers waiting to be uploaded, as files on the book
// storage mount. The library lists only .txt files, so these stay hidden.
namespace cards::store {

// Answers are refused before this instant: the clock is unset or wrong.
constexpr long kMinPlausibleEpoch = 1767225600;  // 2026-01-01 00:00:00 UTC
bool ClockPlausible();

bool SaveSession(const std::string& raw_body);
bool LoadSession(std::string* raw_body);
// Rewrites the saved session without these cards. False only when the
// rewrite failed; true also when there is no readable session to change.
bool DropCardsFromSession(const std::vector<std::string>& card_ids);

// Sessions forecast for the next study days (the server's JSON, verbatim),
// one file per day, so the app keeps working this many days offline.
constexpr int kAheadDays = 5;
// A new forecast is staged day by day (1..kAheadDays), then replaces the old
// one in a single commit, so a refresh that fails halfway changes nothing.
bool StageAhead(int day, const std::string& raw_body);
bool CommitAhead();
// Forecasts not yet used, and the next one (false when none is left).
int AheadLeft();
bool LoadNextAhead(std::string* raw_body);
// Makes the next forecast the saved session, for the study day that ends at
// `ends_at`; cards left unanswered in the old one come first. False when no
// forecast is left or it couldn't be saved.
bool PromoteAhead(time_t ends_at);

// Appends one line and flushes it to flash; false on any write error.
bool AppendPending(const Pending& p);
// The first `max` waiting answers, oldest first. Unreadable lines are skipped.
std::vector<Pending> LoadPending(size_t max = 1000);
// Drops the answers with these review ids (those just uploaded), and any
// unreadable lines.
bool RemovePending(const std::vector<std::string>& ids);

std::string NewUuid();  // random (v4)
// Now as "YYYY-MM-DDTHH:MM:SSZ"; empty while !ClockPlausible().
std::string NowIsoUtc();

}  // namespace cards::store

#endif  // READER_CARDS_CARDS_STORE_H_
