#include "PageWords.h"

#include <GfxRenderer.h>

#include <algorithm>
#include <cctype>
#include <climits>
#include <cstdlib>
#include <string>

// The pickers hold one box per word on the page: 16 bytes on the 32-bit targets.
static_assert(sizeof(void*) != 4 || sizeof(PageWord) == 16, "PageWord grew");

namespace {

// A token is selectable when it has an ASCII alphanumeric or a non-ASCII
// codepoint outside U+2000-U+206F (dashes, bullets and other General
// Punctuation that appear as standalone tokens are not words).
bool isSelectableToken(const char* text) {
  for (const uint8_t* p = reinterpret_cast<const uint8_t*>(text); *p != 0; p++) {
    if (*p < 0x80) {
      if (std::isalnum(*p)) return true;
    } else if (*p == 0xE2 && (p[1] == 0x80 || p[1] == 0x81)) {
      if (p[2] == 0) break;  // truncated sequence: skipping would step past the NUL
      p += 2;                // skip the 3-byte General Punctuation codepoint
    } else {
      return true;
    }
  }
  return false;
}

}  // namespace

uint16_t extractPageWords(GfxRenderer& renderer, const Page& page, const int marginLeft, const int marginTop,
                          const int fontId, const bool selectableOnly, std::vector<PageWord>& words) {
  words.clear();
  words.reserve(128);
  uint16_t rowCount = 0;

  // Single walk: collect the words while accumulating their text and styles (~2KB
  // transient string, freed on return). Widths are measured afterwards: merging the
  // page's codepoints into the SD font's persistent advance table first keeps
  // getTextAdvanceX on the in-RAM path instead of loading glyphs from SD one overflow
  // slot at a time.
  std::string pageText;
  pageText.reserve(2048);
  uint8_t styleMask = 0;

  for (const auto& element : page.elements) {
    if (element->getTag() != TAG_PageLine) continue;
    const auto* line = static_cast<const PageLine*>(element.get());
    const auto& block = line->getBlock();
    if (!block || !block->valid()) continue;

    bool rowHasWords = false;
    for (uint16_t i = 0; i < block->wordCount(); i++) {
      const char* text = block->wordText(i);
      if (selectableOnly && !isSelectableToken(text)) continue;

      PageWord box;
      box.x = static_cast<int16_t>(line->xPos + block->wordXpos(i) + marginLeft);
      box.y = static_cast<int16_t>(line->yPos + marginTop + block->wordBoxTop(renderer, fontId, i));
      box.width = 0;   // measured below, once the advance table is ready
      box.height = 0;  // likewise, with the font resolved
      box.row = rowCount;
      box.index = i;
      box.block = block.get();
      words.push_back(box);
      rowHasWords = true;

      pageText.append(text);
      pageText.push_back(' ');
      styleMask |= static_cast<uint8_t>(1u << (static_cast<uint8_t>(block->wordStyle(i)) & 0x03));
    }
    if (rowHasWords) rowCount++;
  }

  if (styleMask == 0) styleMask = 0x01;  // REGULAR
  // ponytail: a page with more sizes than this measures the rest off the SD card, just slower.
  int readied[4];
  size_t readiedCount = 0;
  for (auto& word : words) {
    const int font = word.block->wordRenderFont(renderer, fontId, word.index);
    if (readiedCount < 4 && std::find(readied, readied + readiedCount, font) == readied + readiedCount) {
      renderer.ensureSdCardFontReady(font, pageText.c_str(), styleMask);
      readied[readiedCount++] = font;
    }
    word.width = static_cast<int16_t>(word.block->wordWidth(renderer, fontId, word.index));
    word.height = static_cast<int16_t>(renderer.getLineHeight(font));
  }
  return rowCount;
}

int closestInRow(const std::vector<PageWord>& words, const uint16_t row, const int centerX) {
  int best = -1;
  int bestDistance = INT_MAX;
  for (int i = 0; i < static_cast<int>(words.size()); i++) {
    if (words[i].row != row) continue;
    const int distance = std::abs(words[i].x + words[i].width / 2 - centerX);
    if (distance < bestDistance) {
      bestDistance = distance;
      best = i;
    }
  }
  return best;
}

uint16_t paragraphOrdinalOf(const Page& page, const TextBlock* block) {
  // Ordinals sit only on a paragraph's first line, so a page that begins mid-paragraph
  // carries none until the next paragraph starts: the one before that first ordinal is
  // the one the page opened in. A page wholly inside one long paragraph has no ordinal
  // at all; then it stays 0, meaning "unknown", and the underline search later falls
  // back to the whole chapter.
  uint16_t running = 0;
  for (const auto& element : page.elements) {
    if (element->getTag() != TAG_PageLine) continue;
    const uint16_t ordinal = static_cast<const PageLine*>(element.get())->getParagraphOrdinal();
    if (ordinal != 0) {
      running = static_cast<uint16_t>(ordinal - 1);
      break;
    }
  }
  for (const auto& element : page.elements) {
    if (element->getTag() != TAG_PageLine) continue;
    const auto* line = static_cast<const PageLine*>(element.get());
    if (line->getParagraphOrdinal() != 0) running = line->getParagraphOrdinal();
    if (line->getBlock().get() == block) return running;
  }
  return 0;
}
