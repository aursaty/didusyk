#include "cards/cards_api.h"

#include <cstdio>
#include <cstring>

#include "cJSON.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "settings.h"
#include "text_source.h"
#include "wifi_manager.h"

namespace cards {
namespace {

constexpr char kTag[] = "cards_api";
constexpr char kKeyApiKey[] = "cards_api_key";
constexpr int kParseFailed = -2;

// Parsed JSON has many small nodes; keep them out of internal RAM, which
// Wi-Fi and TLS need.
void* JsonMalloc(size_t size) {
    void* p = heap_caps_malloc(size, MALLOC_CAP_SPIRAM);
    return p != nullptr ? p : malloc(size);
}

void UseSpiramForJson() {
    static bool done = false;
    if (!done) {
        cJSON_Hooks hooks = {JsonMalloc, free};
        cJSON_InitHooks(&hooks);
        done = true;
    }
}

// UTF-8 to the font's one-byte glyphs; line breaks become spaces.
std::string Glyphs(const char* utf8) {
    std::string out;
    if (utf8 == nullptr) {
        return out;
    }
    const uint8_t* p = reinterpret_cast<const uint8_t*>(utf8);
    size_t left = std::strlen(utf8);
    while (left > 0) {
        const DecodedChar c = DecodeChar(p, left);
        if (c.kind == CharKind::kText) {
            out.append(c.glyphs, c.length);
        } else if (c.kind == CharKind::kSpace || c.kind == CharKind::kNewline) {
            out.push_back(' ');
        }
        p += c.bytes;
        left -= c.bytes;
    }
    return out;
}

const char* Str(const cJSON* o, const char* key) {
    const cJSON* v = cJSON_GetObjectItemCaseSensitive(o, key);
    return cJSON_IsString(v) ? v->valuestring : nullptr;
}

// "YYYY-MM-DDTHH:MM:SS" plus "Z" or "+00:00" (the server sends UTC) as
// seconds since the epoch; 0 if it doesn't parse.
time_t ParseUtc(const char* iso) {
    int y, mo, d, h, mi, s;
    if (iso == nullptr || std::sscanf(iso, "%4d-%2d-%2dT%2d:%2d:%2d", &y, &mo, &d, &h, &mi, &s) != 6) {
        return 0;
    }
    // Days from 1970-01-01 to y-mo-d in the proleptic Gregorian calendar.
    y -= mo <= 2;
    const int era = (y >= 0 ? y : y - 399) / 400;
    const int yoe = y - era * 400;
    const int doy = (153 * (mo + (mo > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const int doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    const long days = era * 146097L + doe - 719468;
    return static_cast<time_t>(days * 86400L + h * 3600L + mi * 60L + s);
}

// One HTTPS round trip; returns the status code, -1 when no answer came back.
int Request(const char* method, const std::string& path, const std::string& body, bool auth,
            std::string* resp) {
    if (!WifiManager::Get().IsConnected()) {
        return -1;
    }
    const std::string url = std::string("https://") + kHost + path;
    esp_http_client_config_t config = {};
    config.url = url.c_str();
    config.crt_bundle_attach = esp_crt_bundle_attach;
    config.timeout_ms = 8000;
    config.buffer_size = 2048;
    config.buffer_size_tx = 1024;
    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (client == nullptr) {
        return -1;
    }
    esp_http_client_set_method(client,
                               std::strcmp(method, "POST") == 0 ? HTTP_METHOD_POST : HTTP_METHOD_GET);
    esp_http_client_set_header(client, "Accept", "application/json");
    if (auth) {
        esp_http_client_set_header(client, "X-API-Key",
                                   settings::GetString(kKeyApiKey).c_str());
    }
    if (!body.empty()) {
        esp_http_client_set_header(client, "Content-Type", "application/json");
    }
    int status = -1;
    if (esp_http_client_open(client, static_cast<int>(body.size())) == ESP_OK) {
        if (body.empty() ||
            esp_http_client_write(client, body.data(), static_cast<int>(body.size())) ==
                static_cast<int>(body.size())) {
            if (esp_http_client_fetch_headers(client) >= 0) {
                status = esp_http_client_get_status_code(client);
                resp->clear();
                char buffer[1024];
                int n;
                while ((n = esp_http_client_read(client, buffer, sizeof(buffer))) > 0) {
                    resp->append(buffer, n);
                }
                if (n < 0) {
                    status = -1;
                }
            }
        }
    }
    esp_http_client_close(client);
    esp_http_client_cleanup(client);
    ESP_LOGI(kTag, "%s %s -> %d (%u bytes)", method, path.c_str(), status,
             static_cast<unsigned>(resp->size()));
    return status;
}

ApiErr ToErr(int code) {
    if (code == kParseFailed) {
        return ApiErr::kOther;
    }
    if (code < 0) {
        return ApiErr::kNetwork;
    }
    if (code == 202) {
        return ApiErr::kPending;
    }
    if (code >= 200 && code < 300) {
        return ApiErr::kOk;
    }
    if (code == 401) {
        settings::Erase(kKeyApiKey);
        return ApiErr::kUnauthorized;
    }
    if (code == 410) {
        return ApiErr::kExpired;
    }
    return ApiErr::kOther;
}

// Runs a request and parses a 2xx JSON body into *json (caller deletes).
ApiErr RequestJson(const char* method, const std::string& path, const std::string& body,
                   bool auth, cJSON** json) {
    UseSpiramForJson();
    std::string resp;
    int code = Request(method, path, body, auth, &resp);
    *json = nullptr;
    if (code >= 200 && code < 300 && code != 202) {
        *json = cJSON_Parse(resp.c_str());
        if (*json == nullptr) {
            code = kParseFailed;
        }
    }
    return ToErr(code);
}

}  // namespace

const char* ErrText(ApiErr e) {
    switch (e) {
        case ApiErr::kNetwork:
            return "Can't reach Cards. Check Wi-Fi.";
        case ApiErr::kUnauthorized:
            return "This device isn't paired (or its key was revoked). Pair it again.";
        case ApiErr::kExpired:
            return "That code expired. Start again for a new one.";
        case ApiErr::kPending:
            return "Waiting for approval.";
        case ApiErr::kOther:
            return "The server returned an error.";
        default:
            return "";
    }
}

bool Paired() {
    return !settings::GetString(kKeyApiKey).empty();
}

ApiErr StartPairing(std::string* code, std::string* poll_token) {
    cJSON* json = nullptr;
    const ApiErr e =
        RequestJson("POST", "/api/v1/device-pairings/", "{\"name\":\"DidUsyk\"}", false, &json);
    if (e != ApiErr::kOk) {
        return e;
    }
    const char* c = Str(json, "code");
    const char* t = Str(json, "poll_token");
    *code = c != nullptr ? c : "";
    *poll_token = t != nullptr ? t : "";
    cJSON_Delete(json);
    return code->empty() || poll_token->empty() ? ApiErr::kOther : ApiErr::kOk;
}

ApiErr PollPairing(const std::string& poll_token) {
    cJSON* req = cJSON_CreateObject();
    cJSON_AddStringToObject(req, "poll_token", poll_token.c_str());
    char* body = cJSON_PrintUnformatted(req);
    cJSON_Delete(req);
    cJSON* json = nullptr;
    const ApiErr e = RequestJson("POST", "/api/v1/device-pairings/poll", body, false, &json);
    cJSON_free(body);
    if (e != ApiErr::kOk) {
        return e;
    }
    const char* key = Str(json, "api_key");
    const bool ok = key != nullptr && key[0] != '\0';
    if (ok) {
        settings::SetString(kKeyApiKey, key);
    }
    cJSON_Delete(json);
    return ok ? ApiErr::kOk : ApiErr::kOther;
}

ApiErr FetchSession(std::string* raw_body, bool extra) {
    std::string resp;
    const int code =
        Request("GET", extra ? "/api/v1/session?extra=true" : "/api/v1/session", "", true, &resp);
    const ApiErr e = ToErr(code);
    if (e == ApiErr::kOk) {
        *raw_body = std::move(resp);
    }
    return e;
}

ApiErr FetchAhead(int days, std::string* raw_body) {
    std::string resp;
    const int code = Request("GET", "/api/v1/session?ahead=" + std::to_string(days), "", true, &resp);
    const ApiErr e = ToErr(code);
    if (e == ApiErr::kOk) {
        *raw_body = std::move(resp);
    }
    return e;
}

ApiErr PostReviews(const std::vector<Pending>& batch) {
    UseSpiramForJson();
    cJSON* req = cJSON_CreateObject();
    cJSON* list = cJSON_AddArrayToObject(req, "reviews");
    for (const Pending& p : batch) {
        cJSON* o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "id", p.id.c_str());
        cJSON_AddStringToObject(o, "card_id", p.card_id.c_str());
        cJSON_AddStringToObject(o, "rating", p.good ? "good" : "again");
        cJSON_AddStringToObject(o, "reviewed_at", p.reviewed_at.c_str());
        cJSON_AddItemToArray(list, o);
    }
    char* body = cJSON_PrintUnformatted(req);
    cJSON_Delete(req);
    if (body == nullptr) {
        return ApiErr::kOther;
    }
    std::string resp;
    const int code = Request("POST", "/api/v1/reviews", body, true, &resp);
    cJSON_free(body);
    return ToErr(code);
}

bool ParseSession(const std::string& raw, std::vector<Card>* out, time_t* ends_at) {
    UseSpiramForJson();
    cJSON* json = cJSON_Parse(raw.c_str());
    if (json == nullptr) {
        return false;
    }
    const cJSON* list = cJSON_GetObjectItemCaseSensitive(json, "cards");
    if (!cJSON_IsArray(list)) {
        cJSON_Delete(json);
        return false;
    }
    if (ends_at != nullptr) {
        *ends_at = ParseUtc(Str(json, "ends_at"));
    }
    out->clear();
    const cJSON* item = nullptr;
    cJSON_ArrayForEach(item, list) {
        const char* id = Str(item, "id");
        const char* front = Str(item, "front");
        if (id == nullptr || front == nullptr) {
            continue;
        }
        Card card;
        card.id = id;
        card.front = Glyphs(front);
        card.translation = Glyphs(Str(item, "translation"));
        card.definition = Glyphs(Str(item, "definition"));
        if (!card.front.empty()) {
            out->push_back(std::move(card));
        }
    }
    cJSON_Delete(json);
    return true;
}

}  // namespace cards
