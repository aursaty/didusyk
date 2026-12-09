#include <cstdio>
#include <string>

#include "apps.h"
#include "art.h"
#include "board.h"
#include "display.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "library.h"
#include "settings.h"
#include "ui.h"
#include "wallclock.h"
#include "wifi_manager.h"

namespace {

constexpr char kTag[] = "main";
constexpr char kLastBookKey[] = "last_book";
constexpr char kVersion[] = "1.6.0";

void OpenBook(const std::string& path, ReadMode mode) {
    settings::SetString(kLastBookKey, path);
    while (mode != ReadMode::kExit) {
        mode = mode == ReadMode::kPages ? RunReaderApp(path) : RunRsvpApp(path);
    }
}

void ShowDeviceInfo() {
    const PowerInfo power = Board::Get().ReadPower();
    size_t used = 0;
    size_t total = 0;
    library::Usage(&used, &total);
    WifiManager& wifi = WifiManager::Get();
    char battery[64];
    if (power.valid) {
        std::snprintf(battery, sizeof(battery), "Battery: %u mV, %u%%%s", power.battery_mv,
                      power.percent, power.charging ? " (charging)" : "");
    } else {
        std::snprintf(battery, sizeof(battery), "Battery: not measured");
    }
    char storage[64];
    std::snprintf(storage, sizeof(storage), "Book storage: %u of %u KB used",
                  static_cast<unsigned>(used / 1024), static_cast<unsigned>(total / 1024));
    char memory[64];
    std::snprintf(memory, sizeof(memory), "Free memory: %u KB internal, %u KB PSRAM",
                  static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024),
                  static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024));
    const std::string network = wifi.IsConnected()
                                    ? "Wi-Fi: " + wifi.ConnectedSsid() + " (" + wifi.Ip() + ")"
                                    : "Wi-Fi: offline";
    ui::Message("Device info", {std::string("DidUsyk ") + kVersion, battery, storage, memory,
                                network, "",
                                "Buttons: UP/DOWN move, OK select, hold UP = back, hold OK = more.",
                                "Hold DOWN 1.5 s anywhere to power off; DOWN turns it on."});
}

bool LastBookExists(const std::string& path) {
    if (path.empty()) {
        return false;
    }
    FILE* file = std::fopen(path.c_str(), "rb");
    if (file != nullptr) {
        std::fclose(file);
    }
    return file != nullptr;
}

void ReaderMenu() {
    int selected = 0;
    while (true) {
        const std::string last_book = settings::GetString(kLastBookKey);
        const bool has_last = LastBookExists(last_book);
        const int choice = ui::Menu(
            "Reader",
            {{"Continue reading", has_last ? library::DisplayName(last_book) : "-"},
             {"Library - page reading", ""},
             {"Speed reading", "running words"},
             {"Upload books", "via Wi-Fi"}},
            selected);
        if (choice < 0) {
            return;
        }
        selected = choice;
        if (choice == 0) {
            if (has_last) {
                OpenBook(last_book, ReadMode::kPages);
            } else {
                ui::Message("Continue reading", {"No book opened yet."});
            }
        } else if (choice == 1 || choice == 2) {
            const std::string path =
                library::Choose(choice == 1 ? "Library" : "Speed reading - pick a book");
            if (!path.empty()) {
                OpenBook(path, choice == 1 ? ReadMode::kPages : ReadMode::kSpeed);
            }
        } else {
            RunUploadApp();
        }
    }
}

void SettingsMenu() {
    int selected = 0;
    while (true) {
        WifiManager& wifi = WifiManager::Get();
        const int choice = ui::Menu(
            "Settings",
            {{"Wi-Fi", wifi.IsConnected() ? wifi.ConnectedSsid() : "offline"},
             {"Device info", ""},
             {"Power off", "or hold DOWN"}},
            selected);
        if (choice < 0) {
            return;
        }
        selected = choice;
        if (choice == 0) {
            RunWifiApp();
        } else if (choice == 1) {
            ShowDeviceInfo();
        } else {
            ui::PowerOff();
        }
    }
}

// Home: a 2x2 grid of app tiles and a Settings entry
// underneath. UP/DOWN walk through them in order.
enum HomeItem { kReader = 0, kTea, kKalaha, kRoutes, kCards, kSettings, kHomeItems };

int HomeScreen(int selected) {
    // 3 columns x 2 rows; the sixth slot is spare.
    constexpr int kTileW = 124;
    constexpr int kTileGap = 6;
    constexpr int kTileH = 110;
    constexpr int kGridTop = ui::kHeaderHeight + 6;
    constexpr int kRowY = kGridTop + 2 * kTileH + 10;
    constexpr int kTiles = 5;
    struct Tile {
        const char* label;
        const ArtImage* icon;
    };
    const Tile tiles[kTiles] = {{"Reader", &kAppReader},
                                {"Tea timer", &kAppTea},
                                {"Kalaha", &kAppKalaha},
                                {"Routes", &kAppRoutes},
                                {"Cards", &kAppCards}};
    bool first = true;
    Board::Get().DrainButtons();
    while (true) {
        Canvas& canvas = Display::Get().canvas();
        canvas.Clear();
        ui::DrawHeader(canvas, "DidUsyk");
        for (int i = 0; i < kTiles; ++i) {
            const int x = 8 + (i % 3) * (kTileW + kTileGap);
            const int y = kGridTop + (i / 3) * (kTileH + 4);
            const bool active = selected == i;
            canvas.RoundRect(x, y, kTileW, kTileH, 14, true, active ? 0 : 2);
            canvas.Bitmap(x + (kTileW - 72) / 2, y + 6, *tiles[i].icon, active);
            const int w = Canvas::TextWidth(tiles[i].label, FontSize::kLarge);
            canvas.Text(x + (kTileW - w) / 2, y + 80, tiles[i].label, FontSize::kLarge, active);
        }
        {
            const char* label = "Settings";
            const int w = Canvas::TextWidth(label);
            const bool active = selected == kSettings;
            if (active) {
                canvas.RoundRect((Canvas::kWidth - w) / 2 - 14, kRowY, w + 28, 24, 12, true, 0);
            }
            canvas.Text((Canvas::kWidth - w) / 2, kRowY + 3, label, FontSize::kSmall, active);
        }
        Display::Get().Show(first ? Refresh::kAuto : Refresh::kFast);
        first = false;

        ButtonEvent event;
        ui::WaitButton(&event);
        if (event.action != ButtonAction::kClick) {
            continue;
        }
        if (event.button == Button::kUp) {
            selected = (selected + kHomeItems - 1) % kHomeItems;
        } else if (event.button == Button::kDown) {
            selected = (selected + 1) % kHomeItems;
        } else {
            return selected;
        }
    }
}

}  // namespace

extern "C" void app_main() {
    Board& board = Board::Get();
    ESP_ERROR_CHECK(board.Init());
    ESP_ERROR_CHECK(settings::Init());

    esp_err_t err = Display::Get().Init();
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "display init failed: %s", esp_err_to_name(err));
    }

    if (library::Init() != ESP_OK) {
        ui::Message("Storage", {"Book storage could not be mounted."});
    }
    if (WifiManager::Get().Init() == ESP_OK) {
        WifiManager::Get().AutoConnect();
    }
    wallclock::Init();

    int selected = kReader;
    while (true) {
        selected = HomeScreen(selected);
        switch (selected) {
            case kReader:
                ReaderMenu();
                break;
            case kTea:
                RunTeaApp();
                break;
            case kKalaha:
                RunKalahaApp();
                break;
            case kRoutes:
                RunRoutesApp();
                break;
            case kCards:
                RunCardsApp();
                break;
            case kSettings:
                SettingsMenu();
                break;
            default:
                break;
        }
    }
}
