#ifndef READER_TEA_TEA_API_H_
#define READER_TEA_TEA_API_H_

#include <string>
#include <vector>

#include "tea/timing.h"

// TeaDB HTTP client (same API surface as the Cardputer timer's api.h).
// Calls block; each makes one HTTPS round trip with X-API-Key auth.
namespace tea {

// The one TeaDB instance this timer talks to.
constexpr char kHost[] = "teadb.s1ngle.xyz";

enum class ApiErr { kOk, kPending, kNetwork, kUnauthorized, kForbidden, kNotFound, kExpired, kOther };
const char* ErrText(ApiErr e);

struct Named {
    std::string id;
    std::string name;  // display glyphs (Windows-1251, see fonts.h)
};

struct TeaInfo {
    std::string id;
    int number = 0;
    // Display strings are already converted to the font's one-byte glyphs.
    std::string title, title_en, type, vendor, origin;
    int year = 0;
    bool gaba = false;
    float rating = 0;
    int water_c = 0;
    float weight_g = 0;
    Timing timing;
};

// Persisted in NVS (settings::, keys tea_*).
bool Paired();
std::string DbId();
std::string DbName();
void SetCollection(const Named& db);
int Volume();
void SetVolume(int percent);

// A 401 from any call clears the stored key (revoked) and returns kUnauthorized.
ApiErr ListDatabases(std::vector<Named>* out);
ApiErr StartPairing(std::string* code, std::string* poll_token);
ApiErr PollPairing(const std::string& poll_token);  // kOk once approved (key saved); kPending until then
ApiErr LoadTeas(std::vector<TeaInfo>* out);         // whole active collection
ApiErr TeaByNumber(int number, TeaInfo* out);
ApiErr RateTea(const std::string& id, float rating);  // VIEWERs get kForbidden

}  // namespace tea

#endif  // READER_TEA_TEA_API_H_
