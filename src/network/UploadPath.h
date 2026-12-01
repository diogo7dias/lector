#pragma once

#include <FsHelpers.h>

#include <cstdint>
#include <string>
#include <string_view>

#include "ProtectedPaths.h"

// Pure path and size validation for file and folder uploads (HTTP and WebSocket).
// Every directory segment and filename must pass FsHelpers::isSafePathComponent()
// and protected_paths checks before any folder or .part file is created on SD.
namespace upload_path {

inline constexpr size_t MAX_UPLOAD_DEPTH = 16;
// Leaves room for the ".part" staging suffix well under SdFat's 255-byte path limit.
inline constexpr size_t MAX_UPLOAD_PATH_LEN = 240;
// FAT32 maximum file size is 4 GiB - 1.
inline constexpr uint64_t MAX_UPLOAD_BYTES = 0xFFFFFFFFull;

enum class Status : uint8_t {
  Ok,
  EmptyName,
  UnsafeComponent,
  ProtectedPath,
  PartialExtension,
  TooDeep,
  TooLong,
};

struct ResolvedUpload {
  Status status = Status::Ok;
  std::string dir;
  std::string finalPath;
  std::string partialPath;
};

inline const char* errorMessage(const Status status) {
  switch (status) {
    case Status::Ok:
      return "";
    case Status::EmptyName:
      return "Invalid file name";
    case Status::UnsafeComponent:
      return "Invalid upload path";
    case Status::ProtectedPath:
      return "Cannot write to a protected folder";
    case Status::PartialExtension:
      return "Cannot upload .part files";
    case Status::TooDeep:
      return "Folder nesting too deep";
    case Status::TooLong:
      return "Upload path too long";
  }
  return "Invalid upload path";
}

// Validates every component of a directory path without silently collapsing ".."
// or ".". Accepts "" or "/" as root, and strips at most one leading and one
// trailing slash.
inline Status validateUploadDir(std::string_view rawDir, std::string& outDir) {
  outDir.clear();
  if (rawDir.empty() || rawDir == "/") {
    outDir = "/";
    return Status::Ok;
  }
  if (rawDir.find('\\') != std::string_view::npos) return Status::UnsafeComponent;

  if (rawDir.front() == '/') rawDir.remove_prefix(1);
  if (!rawDir.empty() && rawDir.back() == '/') rawDir.remove_suffix(1);
  if (rawDir.empty()) return Status::UnsafeComponent;

  outDir.reserve(rawDir.size() + 1);
  size_t depth = 0;
  size_t pos = 0;
  while (pos <= rawDir.size()) {
    const size_t slash = rawDir.find('/', pos);
    const size_t end = (slash == std::string_view::npos) ? rawDir.size() : slash;
    const std::string_view segment = rawDir.substr(pos, end - pos);

    if (!FsHelpers::isSafePathComponent(segment)) return Status::UnsafeComponent;
    if (protected_paths::isProtectedName(segment)) return Status::ProtectedPath;
    if (++depth > MAX_UPLOAD_DEPTH) return Status::TooDeep;

    outDir.push_back('/');
    outDir.append(segment.data(), segment.size());
    if (outDir.size() > MAX_UPLOAD_PATH_LEN) return Status::TooLong;

    if (slash == std::string_view::npos) break;
    pos = slash + 1;
  }

  if (protected_paths::isProtectedPath(outDir)) return Status::ProtectedPath;
  return Status::Ok;
}

inline ResolvedUpload resolveUploadTarget(const std::string_view rawDir, const std::string_view fileName) {
  ResolvedUpload result;
  if (fileName.empty()) {
    result.status = Status::EmptyName;
    return result;
  }
  if (!FsHelpers::isSafePathComponent(fileName)) {
    result.status = Status::UnsafeComponent;
    return result;
  }
  if (FsHelpers::hasPartialExtension(fileName)) {
    result.status = Status::PartialExtension;
    return result;
  }
  if (protected_paths::isProtectedName(fileName)) {
    result.status = Status::ProtectedPath;
    return result;
  }

  result.status = validateUploadDir(rawDir, result.dir);
  if (result.status != Status::Ok) return result;

  result.finalPath.reserve(result.dir.size() + 1 + fileName.size());
  result.finalPath = result.dir;
  if (result.finalPath.back() != '/') result.finalPath.push_back('/');
  result.finalPath.append(fileName.data(), fileName.size());

  if (protected_paths::isProtectedPath(result.finalPath)) {
    result.status = Status::ProtectedPath;
    return result;
  }

  result.partialPath = FsHelpers::partialPathFor(result.finalPath);
  if (result.partialPath.size() > MAX_UPLOAD_PATH_LEN) {
    result.status = Status::TooLong;
    return result;
  }

  result.status = Status::Ok;
  return result;
}

// Strict unsigned integer parse bounded by FAT32 max file size (4 GiB - 1).
inline bool parseExpectedSize(std::string_view token, size_t& outSize) {
  if (token.empty()) return false;
  if (token.front() == '+') {
    token.remove_prefix(1);
    if (token.empty()) return false;
  }
  uint64_t value = 0;
  for (const char c : token) {
    if (c < '0' || c > '9') return false;
    value = value * 10ull + static_cast<uint64_t>(c - '0');
    if (value > MAX_UPLOAD_BYTES) return false;
  }
  outSize = static_cast<size_t>(value);
  return true;
}

}  // namespace upload_path
