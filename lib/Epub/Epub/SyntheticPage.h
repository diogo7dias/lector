#pragma once

#include <cstdint>

// Stable synthetic reference pages for EPUBs without a printed page-list.
// One reference page per 1,024 uncompressed spine bytes (Adobe / KOReader style),
// positioned within each spine by its visible Unicode codepoint offset so page
// numbers stay invariant across font size, margins, spacing, and orientation.
// Pure integer math: no heap, no Arduino, host-tested directly.
namespace synthetic_page {

constexpr uint32_t BYTES_PER_PAGE = 1024;

// Total synthetic pages in a book of `bookSize` uncompressed spine bytes (0 if empty).
constexpr uint32_t totalPages(const uint32_t bookSize) {
  if (bookSize == 0) return 0;
  return (bookSize - 1) / BYTES_PER_PAGE + 1;
}

// 1-based synthetic page number for a page starting at `pageVisibleOffset` codepoints
// within a spine of `spineBytes` uncompressed bytes (after `prevCumBytes` in a book of
// `bookSize`) whose total visible text length is `spineVisibleTotal`.
// Returns 0 only when `bookSize == 0`.
constexpr uint32_t pageNumber(const uint32_t prevCumBytes, const uint32_t spineBytes, const uint32_t bookSize,
                              const uint32_t pageVisibleOffset, const uint32_t spineVisibleTotal) {
  const uint32_t total = totalPages(bookSize);
  if (total == 0) return 0;

  uint32_t inSpine = 0;
  if (spineBytes > 0 && spineVisibleTotal > 0) {
    const uint32_t clamped = pageVisibleOffset > spineVisibleTotal ? spineVisibleTotal : pageVisibleOffset;
    inSpine = static_cast<uint32_t>((static_cast<uint64_t>(clamped) * spineBytes) / spineVisibleTotal);
    if (inSpine >= spineBytes) inSpine = spineBytes - 1;
  }

  const uint64_t bookPos = static_cast<uint64_t>(prevCumBytes) + inSpine;
  const uint32_t page = static_cast<uint32_t>(bookPos / BYTES_PER_PAGE) + 1;
  return page > total ? total : page;
}

// First book-wide byte offset belonging to 1-based synthetic page `page1Based`
// (clamped into [0, bookSize - 1]). Returns 0 when `bookSize == 0` or `page1Based <= 1`.
constexpr uint32_t byteOffsetForPage(const uint32_t page1Based, const uint32_t bookSize) {
  if (bookSize == 0 || page1Based <= 1) return 0;
  const uint64_t raw = static_cast<uint64_t>(page1Based - 1) * BYTES_PER_PAGE;
  return raw >= bookSize ? bookSize - 1 : static_cast<uint32_t>(raw);
}

// Visible Unicode codepoint offset inside a spine corresponding to `offsetInSpine` bytes
// out of `spineBytes` (ceiling-rounded so the landing offset maps back to the target page).
constexpr uint32_t visibleOffsetInSpine(const uint32_t offsetInSpine, const uint32_t spineBytes,
                                        const uint32_t spineVisibleTotal) {
  if (offsetInSpine == 0 || spineBytes == 0 || spineVisibleTotal == 0) return 0;
  const uint32_t clamped = offsetInSpine >= spineBytes ? spineBytes - 1 : offsetInSpine;
  const uint64_t num = static_cast<uint64_t>(clamped) * spineVisibleTotal + (spineBytes - 1);
  const uint32_t offset = static_cast<uint32_t>(num / spineBytes);
  return offset > spineVisibleTotal ? spineVisibleTotal : offset;
}

}  // namespace synthetic_page
