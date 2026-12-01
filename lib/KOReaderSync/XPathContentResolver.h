#pragma once

#include <Epub.h>

#include <cstdint>
#include <string>

// Content-only KOReader XPath resolver (no GfxRenderer or section layout needed).
struct ResolvedXPath {
  int spineIndex = -1;
  uint32_t visibleTextOffset = 0;
  bool hasVisibleTextOffset = false;
  float intraSpineProgress = 0.0f;
};

class XPathContentResolver {
 public:
  // Resolve a KOReader XPath (e.g. /body/DocFragment[3]/body/p[4]/text()[1].12)
  // to its 0-based spine index, visible-codepoint offset, and intra-spine progress.
  // Returns false when the XPath does not name a valid spine in `epub`.
  static bool resolve(Epub& epub, const std::string& xpath, ResolvedXPath& out);
};
