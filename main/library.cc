#include "library.h"

#include <dirent.h>
#include <sys/stat.h>

#include <algorithm>
#include <cstdio>
#include <cstring>

#include "esp_log.h"
#include "esp_spiffs.h"
#include "settings.h"
#include "text_source.h"
#include "ui.h"

extern const char sample_book_start[] asm("_binary_sample_book_txt_start");
extern const char sample_book_end[] asm("_binary_sample_book_txt_end");

namespace library {
namespace {

constexpr char kTag[] = "library";
constexpr char kSampleName[] = "Welcome_and_Fables.txt";
constexpr char kSampleInstalledKey[] = "sample_done";

void InstallSample() {
    if (settings::GetInt(kSampleInstalledKey, 0) != 0) {
        return;
    }
    const std::string path = PathFor(kSampleName);
    FILE* file = std::fopen(path.c_str(), "wb");
    if (file == nullptr) {
        return;
    }
    // EMBED_TXTFILES appends a NUL terminator; do not write it.
    const size_t size = static_cast<size_t>(sample_book_end - sample_book_start) - 1;
    std::fwrite(sample_book_start, 1, size, file);
    std::fclose(file);
    settings::SetInt(kSampleInstalledKey, 1);
}

bool IsBookFile(const char* name) {
    const size_t length = std::strlen(name);
    if (length < 5) {
        return false;
    }
    const char* ext = name + length - 4;
    return strcasecmp(ext, ".txt") == 0;
}

}  // namespace

esp_err_t Init() {
    esp_vfs_spiffs_conf_t config = {};
    config.base_path = kBasePath;
    config.partition_label = "storage";
    config.max_files = 6;
    config.format_if_mount_failed = true;
    const esp_err_t err = esp_vfs_spiffs_register(&config);
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "SPIFFS mount failed: %s", esp_err_to_name(err));
        return err;
    }
    InstallSample();
    return ESP_OK;
}

std::vector<Book> List() {
    std::vector<Book> books;
    DIR* dir = opendir(kBasePath);
    if (dir == nullptr) {
        return books;
    }
    while (dirent* entry = readdir(dir)) {
        if (!IsBookFile(entry->d_name)) {
            continue;
        }
        Book book;
        book.name = entry->d_name;
        book.path = PathFor(book.name);
        struct stat info = {};
        if (stat(book.path.c_str(), &info) == 0) {
            book.size = static_cast<size_t>(info.st_size);
        }
        books.push_back(book);
    }
    closedir(dir);
    std::sort(books.begin(), books.end(),
              [](const Book& a, const Book& b) { return strcasecmp(a.name.c_str(), b.name.c_str()) < 0; });
    return books;
}

std::string PathFor(const std::string& name) {
    return std::string(kBasePath) + "/" + name;
}

bool Remove(const std::string& name) {
    const std::string path = PathFor(name);
    settings::ForgetBook(path);
    return std::remove(path.c_str()) == 0;
}

void Usage(size_t* used, size_t* total) {
    *used = 0;
    *total = 0;
    esp_spiffs_info("storage", total, used);
}

std::string DisplayName(const std::string& path) {
    std::string name = path.substr(path.find_last_of('/') + 1);
    const size_t dot = name.find_last_of('.');
    if (dot != std::string::npos) {
        name.resize(dot);
    }
    std::replace(name.begin(), name.end(), '_', ' ');
    // File names are UTF-8; convert to the font's glyph bytes.
    std::string glyphs;
    const uint8_t* data = reinterpret_cast<const uint8_t*>(name.data());
    for (size_t pos = 0; pos < name.size();) {
        const DecodedChar d = DecodeChar(data + pos, name.size() - pos);
        if (d.bytes == 0) {
            break;
        }
        if (d.kind == CharKind::kSpace) {
            glyphs.push_back(' ');
        } else {
            glyphs.append(d.glyphs, d.length);
        }
        pos += d.bytes;
    }
    return glyphs;
}

std::string Choose(const char* title) {
    int selected = 0;
    while (true) {
        const std::vector<Book> books = List();
        if (books.empty()) {
            ui::Message(title, {"No books yet.",
                                "Connect Wi-Fi, open 'Upload books' and send .txt files "
                                "from a browser."});
            return "";
        }
        std::vector<ui::MenuItem> items;
        for (const Book& book : books) {
            char detail[24];
            const size_t position = settings::GetBookPosition(book.path);
            const int percent = book.size > 0 ? static_cast<int>(position * 100 / book.size) : 0;
            std::snprintf(detail, sizeof(detail), "%d%%  %uK", percent,
                          static_cast<unsigned>((book.size + 1023) / 1024));
            items.push_back({DisplayName(book.name), detail});
        }
        int context = 0;
        selected = ui::Menu(title, items, selected, "OK open  hold OK delete  hold UP back",
                            &context);
        if (selected == ui::kMenuBack) {
            return "";
        }
        if (selected == ui::kMenuContext) {
            const std::string question = "Delete " + DisplayName(books[context].name) + "?";
            if (ui::Confirm("Delete book", question.c_str())) {
                Remove(books[context].name);
            }
            selected = context;
            continue;
        }
        return books[selected].path;
    }
}

}  // namespace library
