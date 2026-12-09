#ifndef READER_CARDS_CARDS_STORE_H_
#define READER_CARDS_CARDS_STORE_H_

#include <cstddef>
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
