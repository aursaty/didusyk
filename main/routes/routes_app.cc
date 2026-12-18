// Routes: live arrival estimates for the buses and trolleybuses between home
// and the office, from Kyiv's open GTFS-Realtime vehicle positions.
//
// The feed has positions but no arrival predictions, so each vehicle on one
// of our routes is projected onto that route's line (routes_data.h, made by
// tools/generate_routes.py) and the distance left to the stop is divided by
// the route's typical speed.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <string>
#include <vector>

#include "apps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "routes_data.h"
#include "ui.h"
#include "wifi_manager.h"

namespace {

constexpr char kTag[] = "routes";
constexpr char kFeedUrl[] = "http://193.23.225.214:732/api/realtime";
constexpr int64_t kRefreshUs = 30LL * 1000 * 1000;
constexpr float kMaxOffsetM = 60;    // vehicle must be this close to the route line
constexpr float kNoBearingOffsetM = 25;  // tighter when the feed has no heading
constexpr float kMaxHeadingDiff = 75;    // degrees between vehicle and line heading
constexpr int kMaxEtaSec = 60 * 60;
constexpr int kShownEtas = 3;
// The board refreshes itself, so only keys count as use.
constexpr TickType_t kIdlePowerOff = pdMS_TO_TICKS(30 * 60 * 1000);

struct Vehicle {
    char route[12];
    float x, y;       // metres, same projection as routes_data.h
    float bearing;    // degrees clockwise from north; 0 = unknown
    uint32_t timestamp;
};

struct Feed {
    std::vector<Vehicle> vehicles;
    uint32_t timestamp = 0;  // feed header time (UTC seconds)
    int64_t fetched_us = 0;  // esp_timer time of the fetch
    bool ok = false;
};

// ---------- protobuf (GTFS-Realtime subset) ----------

struct Reader {
    const uint8_t* p;
    const uint8_t* end;

    bool Varint(uint64_t* v) {
        *v = 0;
        for (int shift = 0; p < end && shift < 64; shift += 7) {
            const uint8_t b = *p++;
            *v |= static_cast<uint64_t>(b & 0x7f) << shift;
            if (b < 0x80) {
                return true;
            }
        }
        return false;
    }
    // Reads one field header; false at the end or on malformed data.
    bool Next(uint32_t* field, uint32_t* type) {
        uint64_t key;
        if (p >= end || !Varint(&key)) {
            return false;
        }
        *field = static_cast<uint32_t>(key >> 3);
        *type = static_cast<uint32_t>(key & 7);
        return true;
    }
    bool Bytes(Reader* sub) {
        uint64_t n;
        if (!Varint(&n) || n > static_cast<uint64_t>(end - p)) {
            return false;
        }
        *sub = {p, p + n};
        p += n;
        return true;
    }
    bool Fixed32(float* f) {
        if (end - p < 4) {
            return false;
        }
        std::memcpy(f, p, 4);
        p += 4;
        return true;
    }
    bool Skip(uint32_t type) {
        uint64_t v;
        Reader sub;
        switch (type) {
            case 0:
                return Varint(&v);
            case 1:
                if (end - p < 8) {
                    return false;
                }
                p += 8;
                return true;
            case 2:
                return Bytes(&sub);
            case 5:
                if (end - p < 4) {
                    return false;
                }
                p += 4;
                return true;
            default:
                return false;
        }
    }
};

bool WantedRoute(const char* route) {
    for (const routes::Leg& leg : routes::kLegs) {
        if (std::strcmp(leg.route_id, route) == 0) {
            return true;
        }
    }
    return false;
}

void ToXY(float lat, float lon, float* x, float* y) {
    *x = static_cast<float>(lon * routes::kMetresPerDegree *
                            std::cos(routes::kLat0 * M_PI / 180.0));
    *y = static_cast<float>(lat * routes::kMetresPerDegree);
}

// VehiclePosition: 1 trip {5 route_id}, 2 position {1 lat, 2 lon, 3 bearing}, 5 timestamp.
bool ParseVehicle(Reader r, Vehicle* v) {
    *v = {};
    float lat = 0;
    float lon = 0;
    uint32_t field;
    uint32_t type;
    while (r.Next(&field, &type)) {
        Reader sub;
        uint64_t value;
        if (field == 1 && type == 2) {
            if (!r.Bytes(&sub)) {
                return false;
            }
            while (sub.Next(&field, &type)) {
                Reader s;
                if (field == 5 && type == 2 && sub.Bytes(&s)) {
                    const size_t n = std::min<size_t>(s.end - s.p, sizeof(v->route) - 1);
                    std::memcpy(v->route, s.p, n);
                    v->route[n] = '\0';
                } else if (!sub.Skip(type)) {
                    break;
                }
            }
        } else if (field == 2 && type == 2) {
            if (!r.Bytes(&sub)) {
                return false;
            }
            while (sub.Next(&field, &type)) {
                if (field == 1 && type == 5) {
                    sub.Fixed32(&lat);
                } else if (field == 2 && type == 5) {
                    sub.Fixed32(&lon);
                } else if (field == 3 && type == 5) {
                    sub.Fixed32(&v->bearing);
                } else if (!sub.Skip(type)) {
                    break;
                }
            }
        } else if (field == 5 && type == 0) {
            if (!r.Varint(&value)) {
                return false;
            }
            v->timestamp = static_cast<uint32_t>(value);
        } else if (!r.Skip(type)) {
            return false;
        }
    }
    if (lat == 0 || lon == 0 || v->route[0] == '\0') {
        return false;
    }
    ToXY(lat, lon, &v->x, &v->y);
    return true;
}

bool ParseFeed(const std::string& data, Feed* feed) {
    Reader r{reinterpret_cast<const uint8_t*>(data.data()),
             reinterpret_cast<const uint8_t*>(data.data()) + data.size()};
    feed->vehicles.clear();
    uint32_t field;
    uint32_t type;
    while (r.Next(&field, &type)) {
        Reader sub;
        if (type == 2 && (field == 1 || field == 2)) {
            if (!r.Bytes(&sub)) {
                return false;
            }
            uint32_t f2;
            uint32_t t2;
            while (sub.Next(&f2, &t2)) {
                Reader s;
                uint64_t value;
                if (field == 1 && f2 == 3 && t2 == 0 && sub.Varint(&value)) {
                    feed->timestamp = static_cast<uint32_t>(value);  // header timestamp
                } else if (field == 2 && f2 == 4 && t2 == 2 && sub.Bytes(&s)) {
                    Vehicle v;
                    if (ParseVehicle(s, &v) && WantedRoute(v.route)) {
                        feed->vehicles.push_back(v);
                    }
                } else if (!sub.Skip(t2)) {
                    break;
                }
            }
        } else if (!r.Skip(type)) {
            return false;
        }
    }
    return feed->timestamp != 0;
}

// Plain HTTP; the feed is about 20 KB.
bool Fetch(Feed* feed) {
    if (!WifiManager::Get().IsConnected()) {
        return false;
    }
    esp_http_client_config_t config = {};
    config.url = kFeedUrl;
    config.timeout_ms = 8000;
    config.buffer_size = 2048;
    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (client == nullptr) {
        return false;
    }
    std::string body;
    bool ok = false;
    if (esp_http_client_open(client, 0) == ESP_OK && esp_http_client_fetch_headers(client) >= 0 &&
        esp_http_client_get_status_code(client) == 200) {
        char buffer[2048];
        int n;
        while ((n = esp_http_client_read(client, buffer, sizeof(buffer))) > 0) {
            body.append(buffer, n);
            if (body.size() > 512 * 1024) {
                break;
            }
        }
        ok = n == 0;
    }
    esp_http_client_close(client);
    esp_http_client_cleanup(client);
    if (!ok || !ParseFeed(body, feed)) {
        ESP_LOGW(kTag, "feed failed (%u bytes)", static_cast<unsigned>(body.size()));
        return false;
    }
    feed->fetched_us = esp_timer_get_time();
    feed->ok = true;
    ESP_LOGI(kTag, "%u vehicles on our routes", static_cast<unsigned>(feed->vehicles.size()));
    return true;
}

// ---------- arrival estimates ----------

float HeadingDiff(float a, float b) {
    float d = std::fabs(a - b);
    while (d > 360) {
        d -= 360;
    }
    return d > 180 ? 360 - d : d;
}

// Seconds until the vehicle reaches the leg's stop, or -1 if it is not on
// the way there.
int EtaSeconds(const routes::Leg& leg, const Vehicle& v, uint32_t now) {
    float best_offset = 1e9f;
    float best_along = -1;
    float along = 0;
    for (int i = 0; i + 1 < leg.points; ++i) {
        const routes::Point a = leg.shape[i];
        const routes::Point b = leg.shape[i + 1];
        const float dx = b.x - a.x;
        const float dy = b.y - a.y;
        const float len = std::sqrt(dx * dx + dy * dy);
        if (len > 0) {
            const float t = std::clamp(((v.x - a.x) * dx + (v.y - a.y) * dy) / (len * len), 0.0f, 1.0f);
            const float px = a.x + t * dx - v.x;
            const float py = a.y + t * dy - v.y;
            const float offset = std::sqrt(px * px + py * py);
            const bool heading_known = v.bearing > 0.5f;
            const float heading = std::atan2(dx, dy) * 180.0f / static_cast<float>(M_PI);
            const bool heading_ok = heading_known
                                        ? HeadingDiff(heading < 0 ? heading + 360 : heading,
                                                      v.bearing) < kMaxHeadingDiff
                                        : offset < kNoBearingOffsetM;
            if (offset < kMaxOffsetM && heading_ok && offset < best_offset) {
                best_offset = offset;
                best_along = along + t * len;
            }
        }
        along += len;
    }
    if (best_along < 0 || best_along > leg.stop_along + 30) {
        return -1;  // not on this line, or already past the stop
    }
    // The position is a little old: the vehicle has kept moving since.
    const int age = std::clamp(static_cast<int>(now) - static_cast<int>(v.timestamp), 0, 300);
    const int eta = static_cast<int>((leg.stop_along - best_along) / leg.speed) - age;
    if (eta < -60 || eta > kMaxEtaSec) {
        return -1;
    }
    return std::max(eta, 0);
}

struct Row {
    const routes::Leg* leg;
    std::vector<int> etas;  // seconds, ascending
};

std::vector<Row> Estimate(const Feed& feed, int group) {
    // "Now" in feed time: the header stamp plus the time since the fetch.
    const uint32_t now = feed.timestamp + static_cast<uint32_t>(
                                              (esp_timer_get_time() - feed.fetched_us) / 1000000);
    std::vector<Row> rows;
    for (const routes::Leg& leg : routes::kLegs) {
        if (leg.group != group) {
            continue;
        }
        Row row{&leg, {}};
        for (const Vehicle& v : feed.vehicles) {
            if (std::strcmp(v.route, leg.route_id) == 0) {
                const int eta = EtaSeconds(leg, v, now);
                if (eta >= 0) {
                    row.etas.push_back(eta);
                }
            }
        }
        std::sort(row.etas.begin(), row.etas.end());
        rows.push_back(std::move(row));
    }
    // Soonest first; routes with nothing on the way go last.
    std::stable_sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) {
        if (a.etas.empty() != b.etas.empty()) {
            return !a.etas.empty();
        }
        return !a.etas.empty() && a.etas[0] < b.etas[0];
    });
    return rows;
}

// ---------- screen ----------

constexpr char kArrow[] = "\xBB";  // » in Windows-1251

void Draw(const Feed& feed, int group, const char* note) {
    Canvas& canvas = Display::Get().canvas();
    canvas.Clear();
    ui::DrawHeader(canvas, group == 0 ? "Routes: to office" : "Routes: to home");

    auto fit = [](std::string s, int width) {
        while (!s.empty() && Canvas::TextWidth(s.c_str()) > width) {
            s.pop_back();
        }
        return s;
    };
    const int width = Canvas::kWidth - 2 * ui::kMargin;
    // The stops keep their lines (as in the first group, home above office);
    // the arrow marks the destination.
    const routes::Group& g0 = routes::kGroups[0];
    const int indent = Canvas::TextWidth(kArrow) + Canvas::TextWidth(" ");
    const int arrow_y = ui::kHeaderHeight + (group == 0 ? 22 : 4);
    canvas.Text(ui::kMargin, arrow_y, kArrow);
    canvas.Text(ui::kMargin + indent, ui::kHeaderHeight + 4, fit(g0.from, width - indent).c_str());
    canvas.Text(ui::kMargin + indent, ui::kHeaderHeight + 22, fit(g0.to, width - indent).c_str());
    canvas.HLine(ui::kMargin, ui::kHeaderHeight + 42, width);

    const int top = ui::kHeaderHeight + 48;
    const int row_h = 32;
    if (!feed.ok) {
        canvas.TextCentered(140, note[0] != '\0' ? note : "Loading live data...", FontSize::kLarge);
    } else {
        int y = top;
        for (const Row& row : Estimate(feed, group)) {
            canvas.Text(ui::kMargin, y + 3, row.leg->label, FontSize::kLarge);
            canvas.Text(ui::kMargin + 62, y + 8, row.leg->trolley ? "trolleybus" : "bus");
            std::string etas;
            bool minutes = false;
            for (size_t i = 0; i < row.etas.size() && i < kShownEtas; ++i) {
                const int min = row.etas[i] / 60;
                etas += i ? ",  " : "";
                if (min == 0) {
                    etas += "now";
                } else {
                    etas += std::to_string(min);
                    minutes = true;
                }
            }
            if (etas.empty()) {
                etas = "-";
            } else if (minutes) {
                etas += " min";
            }
            canvas.TextRight(Canvas::kWidth - ui::kMargin, y + 3, etas.c_str(), FontSize::kLarge);
            canvas.HLine(ui::kMargin, y + row_h - 2, width);
            y += row_h;
        }
    }
    char footer[96];
    if (feed.ok) {
        const int age = static_cast<int>((esp_timer_get_time() - feed.fetched_us) / 1000000);
        std::snprintf(footer, sizeof(footer), "%supdated %d s ago   UP/DN page  OK refresh", note,
                      age);
    } else {
        std::snprintf(footer, sizeof(footer), "UP/DN page  OK refresh  hold UP back");
    }
    ui::DrawFooter(canvas, footer);
}

}  // namespace

void RunRoutesApp() {
    static Feed feed;  // kept between visits
    time_t now = time(nullptr);
    tm local;
    localtime_r(&now, &local);
    int group = now > 1735689600 && local.tm_hour >= 14 ? 1 : 0;
    std::string note;
    bool first = true;
    TickType_t last_input = xTaskGetTickCount();
    Board::Get().DrainButtons();

    while (true) {
        const bool stale = !feed.ok || esp_timer_get_time() - feed.fetched_us > kRefreshUs;
        if (stale) {
            if (!feed.ok) {
                Draw(feed, group, WifiManager::Get().IsConnected() ? "" : "No Wi-Fi");
                Display::Get().Show(first ? Refresh::kAuto : Refresh::kFast);
                first = false;
            }
            const bool fetched = Fetch(&feed);
            note = fetched ? "" : (WifiManager::Get().IsConnected() ? "feed offline, " : "no Wi-Fi, ");
            if (!fetched && feed.ok) {
                feed.fetched_us = esp_timer_get_time() - kRefreshUs + 10LL * 1000 * 1000;  // retry soon
            }
        }
        Draw(feed, group, note.c_str());
        Display::Get().Show(first ? Refresh::kAuto : Refresh::kFast);
        first = false;

        const int64_t wait_us = feed.ok ? kRefreshUs - (esp_timer_get_time() - feed.fetched_us)
                                        : 10LL * 1000 * 1000;
        ButtonEvent event;
        if (!ui::WaitButton(&event, pdMS_TO_TICKS(std::max<int64_t>(wait_us / 1000, 1000)))) {
            if (xTaskGetTickCount() - last_input > kIdlePowerOff) {
                ui::PowerOff();
            }
            continue;
        }
        last_input = xTaskGetTickCount();
        if (event.action == ButtonAction::kLongPress && event.button == Button::kUp) {
            return;
        }
        if (event.action != ButtonAction::kClick) {
            continue;
        }
        if (event.button == Button::kOk) {
            feed.fetched_us = esp_timer_get_time() - kRefreshUs - 1;  // refresh now
        } else {
            group = 1 - group;
        }
    }
}
