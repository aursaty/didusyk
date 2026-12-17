#ifndef READER_CARDS_CARDS_API_H_
#define READER_CARDS_CARDS_API_H_

#include <ctime>
#include <string>
#include <vector>

// BlaBlaCards HTTP client. Calls block; each makes one HTTPS round trip with
// X-API-Key auth (pairing calls are unauthenticated).
namespace cards {

// The one BlaBlaCards instance this app talks to.
constexpr char kHost[] = "cards.heritage.red";

enum class ApiErr { kOk, kPending, kNetwork, kUnauthorized, kExpired, kOther };
const char* ErrText(ApiErr e);

struct Card {
    std::string id;
    // Display strings, already converted to the font's one-byte glyphs.
    std::string front, translation, definition;
};

// One answer waiting to be uploaded.
struct Pending {
    std::string id, card_id;
    bool good = false;
    std::string reviewed_at;  // ISO-8601 UTC
};

// Persisted in NVS (settings::, key cards_api_key).
bool Paired();

// A 401 from any authenticated call clears the stored key (revoked) and
// returns kUnauthorized.
ApiErr StartPairing(std::string* code, std::string* poll_token);
ApiErr PollPairing(const std::string& poll_token);  // kOk once approved (key saved); kPending until then

// GET /api/v1/session; on kOk *raw_body is the response JSON, verbatim.
// `extra`: an extra session (studied cards mixed with new ones past the
// daily quota) instead of today's cards.
ApiErr FetchSession(std::string* raw_body, bool extra = false);
// GET /api/v1/session?ahead=N: the session forecast for the study day N
// days after today, as things stand now (kept for offline use).
ApiErr FetchAhead(int days, std::string* raw_body);
// Cards from a session body; false on malformed JSON. Entries without an id
// or a front are dropped. *ends_at (optional) gets the end of the study day
// the cards are for, 0 when the body doesn't say.
bool ParseSession(const std::string& raw, std::vector<Card>* out, time_t* ends_at = nullptr);

// POST /api/v1/reviews, at most 1000 answers; kOk on any 2xx. The server
// ignores ids it already has, so resending a batch is safe.
ApiErr PostReviews(const std::vector<Pending>& batch);

}  // namespace cards

#endif  // READER_CARDS_CARDS_API_H_
