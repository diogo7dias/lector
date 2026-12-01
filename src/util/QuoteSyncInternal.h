#pragma once

#include <ArduinoJson.h>
#include <Epub.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

namespace quote_sync_detail {

inline constexpr size_t MAX_PER_REQUEST = 50;    // BookOrbit server cap
inline constexpr size_t FLUSH_AT_BYTES = 12000;  // keeps one request body small on the C3
inline constexpr int MAX_PULL_ROUNDS = 4;        // bounds work per sync pass
#if defined(BOARD_HAS_PSRAM)
inline constexpr size_t MAX_SYNC_RESPONSE_BYTES = 64 * 1024;
#else
inline constexpr size_t MAX_SYNC_RESPONSE_BYTES = 24 * 1024;
#endif

std::string md5Hex(const std::string& input);
void addDevice(JsonDocument& doc);
std::unique_ptr<Epub> openBook(const std::string& bookPath);
bool readSentHash(const std::string& path, uint32_t& out);
void writeSentHash(const std::string& path, uint32_t hash);
bool syncBookmarks(const std::string& bookPath, const std::string& documentHash, const std::string& baseUrl,
                   const std::string& cachePath);

}  // namespace quote_sync_detail
