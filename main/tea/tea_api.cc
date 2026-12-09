#include "tea/tea_api.h"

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

namespace tea {
namespace {

constexpr char kTag[] = "tea_api";
constexpr char kKeyApiKey[] = "tea_api_key";
constexpr char kKeyDbId[] = "tea_db_id";
constexpr char kKeyDbName[] = "tea_db_name";
constexpr char kKeyVolume[] = "tea_volume";
constexpr int kParseFailed = -2;

// A collection with reviews parses into many small nodes; keep them out of
// internal RAM, which Wi-Fi and TLS need.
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

double Num(const cJSON* o, const char* key, double fallback) {
    const cJSON* v = cJSON_GetObjectItemCaseSensitive(o, key);
    return cJSON_IsNumber(v) ? v->valuedouble : fallback;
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
    esp_http_client_method_t m = HTTP_METHOD_GET;
    if (std::strcmp(method, "POST") == 0) {
        m = HTTP_METHOD_POST;
    } else if (std::strcmp(method, "PUT") == 0) {
        m = HTTP_METHOD_PUT;
    }
    esp_http_client_set_method(client, m);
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
    if (code == 403) {
        return ApiErr::kForbidden;
    }
    if (code == 404) {
        return ApiErr::kNotFound;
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

void ParseTea(const cJSON* o, TeaInfo* t) {
    *t = TeaInfo();
    const char* id = Str(o, "id");
    t->id = id != nullptr ? id : "";
    t->number = static_cast<int>(Num(o, "number", 0));
    t->title = Glyphs(Str(o, "title"));
    t->title_en = Glyphs(Str(o, "title_en"));
    const char* type = Str(o, "tea_type");
    t->type = type != nullptr ? type : "";
    t->vendor = Glyphs(Str(o, "vendor"));
    t->origin = Glyphs(Str(o, "origin"));
    t->year = static_cast<int>(Num(o, "harvest_year", 0));
    t->gaba = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(o, "gaba"));
    t->rating = static_cast<float>(Num(o, "rating", 0));
    t->water_c = static_cast<int>(Num(o, "water_temp_c", 0));
    t->weight_g = static_cast<float>(Num(o, "weight_g", 0));
    const cJSON* ts = cJSON_GetObjectItemCaseSensitive(o, "timing_strategy");
    t->timing.start = static_cast<int>(Num(ts, "start_sec", 20));
    t->timing.base = static_cast<int>(Num(ts, "base_increment_sec", 5));
    t->timing.accel = static_cast<int>(Num(ts, "acceleration_sec", 0));
    t->timing.maxSteps = static_cast<int>(Num(ts, "max_steps", 8));
    const cJSON* overrides = cJSON_GetObjectItemCaseSensitive(ts, "overrides");
    const cJSON* kv = nullptr;
    cJSON_ArrayForEach(kv, overrides) {
        if (cJSON_IsNumber(kv) && kv->string != nullptr) {
            applyOverride(t->timing, kv->string, kv->valueint);
        }
    }
}

}  // namespace

const char* ErrText(ApiErr e) {
    switch (e) {
        case ApiErr::kNetwork:
            return "Can't reach TeaDB. Check Wi-Fi.";
        case ApiErr::kUnauthorized:
            return "This device isn't paired (or its key was revoked). Pair it again.";
        case ApiErr::kForbidden:
            return "Your account isn't allowed to do that.";
        case ApiErr::kNotFound:
            return "Not found.";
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

std::string DbId() {
    return settings::GetString(kKeyDbId);
}

std::string DbName() {
    return settings::GetString(kKeyDbName);
}

void SetCollection(const Named& db) {
    settings::SetString(kKeyDbId, db.id);
    settings::SetString(kKeyDbName, db.name);
}

int Volume() {
    return settings::GetInt(kKeyVolume, 70);
}

void SetVolume(int percent) {
    settings::SetInt(kKeyVolume, percent);
}

ApiErr ListDatabases(std::vector<Named>* out) {
    cJSON* json = nullptr;
    const ApiErr e = RequestJson("GET", "/api/v1/databases/", "", true, &json);
    if (e != ApiErr::kOk) {
        return e;
    }
    out->clear();
    const cJSON* d = nullptr;
    cJSON_ArrayForEach(d, json) {
        const char* id = Str(d, "id");
        if (id != nullptr) {
            out->push_back({id, Glyphs(Str(d, "name"))});
        }
    }
    cJSON_Delete(json);
    return ApiErr::kOk;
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

ApiErr LoadTeas(std::vector<TeaInfo>* out) {
    cJSON* json = nullptr;
    const ApiErr e = RequestJson("GET", "/api/v1/databases/" + DbId() + "/teas", "", true, &json);
    if (e != ApiErr::kOk) {
        return e;
    }
    out->clear();
    out->reserve(cJSON_GetArraySize(json));
    const cJSON* o = nullptr;
    cJSON_ArrayForEach(o, json) {
        out->emplace_back();
        ParseTea(o, &out->back());
    }
    cJSON_Delete(json);
    return ApiErr::kOk;
}

ApiErr TeaByNumber(int number, TeaInfo* out) {
    cJSON* json = nullptr;
    const ApiErr e = RequestJson(
        "GET", "/api/v1/databases/" + DbId() + "/teas/by-number/" + std::to_string(number), "",
        true, &json);
    if (e != ApiErr::kOk) {
        return e;
    }
    ParseTea(json, out);
    cJSON_Delete(json);
    return ApiErr::kOk;
}

ApiErr RateTea(const std::string& id, float rating) {
    char body[32];
    std::snprintf(body, sizeof(body), "{\"rating\":%.1f}", rating);
    std::string resp;
    return ToErr(Request("PUT", "/api/v1/teas/" + id, body, true, &resp));
}

}  // namespace tea
