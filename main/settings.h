#ifndef READER_SETTINGS_H_
#define READER_SETTINGS_H_

#include <cstddef>
#include <cstdint>
#include <string>

#include "esp_err.h"

// Persistent settings in NVS namespace "reader".
namespace settings {

esp_err_t Init();

std::string GetString(const char* key, const char* fallback = "");
void SetString(const char* key, const std::string& value);
int32_t GetInt(const char* key, int32_t fallback);
void SetInt(const char* key, int32_t value);
void Erase(const char* key);

// Reading position (byte offset) shared by page and speed reading.
size_t GetBookPosition(const std::string& path);
void SetBookPosition(const std::string& path, size_t offset);
void ForgetBook(const std::string& path);

}  // namespace settings

#endif  // READER_SETTINGS_H_
