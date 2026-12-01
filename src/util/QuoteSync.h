#pragma once

#include <cstdint>
#include <string>

// Two-way BookOrbit annotation (quote) and bookmark sync, run alongside KOReader
// position sync.
namespace quote_sync {

// Now as UTC seconds, 0 when the device has no clock it trusts.
uint32_t nowUtc();

// UTC seconds as local wall-clock seconds, in the zone the clock settings name.
int64_t toLocal(uint32_t utc);

// Exchanges this book's quotes (highlights + notes) and bookmarks two-way with
// BookOrbit over its KOReader plugin exchange endpoints. Falls back to one-way
// /plugin/annotations upload on older BookOrbit servers. No-op, returning true,
// when the KOSync server is not BookOrbit. Network failures leave local files
// untouched and retry on the next sync. Needs Wi-Fi up.
bool sync(const std::string& bookPath, const std::string& documentHash);

}  // namespace quote_sync
