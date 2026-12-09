#ifndef READER_LIBRARY_H_
#define READER_LIBRARY_H_

#include <cstddef>
#include <string>
#include <vector>

#include "esp_err.h"

// Book storage on the SPIFFS "storage" partition.
namespace library {

constexpr char kBasePath[] = "/books";

struct Book {
    std::string name;  // file name, e.g. "alice.txt"
    std::string path;  // full VFS path
    size_t size = 0;
};

esp_err_t Init();
std::vector<Book> List();
std::string PathFor(const std::string& name);
bool Remove(const std::string& name);
void Usage(size_t* used, size_t* total);

// Book picker. Returns the chosen path or an empty string.
std::string Choose(const char* title);

// Title for display: file name without extension, underscores as spaces.
std::string DisplayName(const std::string& path);

}  // namespace library

#endif  // READER_LIBRARY_H_
