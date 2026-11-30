#pragma once

#include <string>
#include <string_view>

// ASCII whitespace as defined by WHATWG (space, tab, LF, CR, FF), which is
// also the CSS whitespace set.
constexpr bool isAsciiWhitespace(const char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f'; }

// Returned view aliases s; it is not null-terminated unless s ends at a terminator.
constexpr std::string_view trimAsciiWhitespace(std::string_view s) {
  while (!s.empty() && isAsciiWhitespace(s.front())) s.remove_prefix(1);
  while (!s.empty() && isAsciiWhitespace(s.back())) s.remove_suffix(1);
  return s;
}

// Locale-free tolower: only 'A'-'Z' change, so UTF-8 bytes pass through untouched.
constexpr char asciiToLower(const char c) { return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c; }

// Value of one hex digit (either case), or -1 when c is not one.
constexpr int asciiHexValue(const char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

// Decodes %XX escapes. A '%' without two hex digits after it is kept as is, and
// '+' stays '+': that is a form-encoding convention, not a URL path one.
inline std::string percentDecode(const std::string_view text) {
  std::string out;
  out.reserve(text.size());
  for (size_t i = 0; i < text.size(); i++) {
    if (text[i] == '%' && i + 2 < text.size()) {
      const int hi = asciiHexValue(text[i + 1]);
      const int lo = asciiHexValue(text[i + 2]);
      if (hi >= 0 && lo >= 0) {
        out += static_cast<char>((hi << 4) | lo);
        i += 2;
        continue;
      }
    }
    out += text[i];
  }
  return out;
}
