#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

#include "HtmlTokenizer.h"

namespace footnote_extract {

constexpr size_t DEFAULT_MAX_BYTES = 2048;

// Splits an internal EPUB href ("notes.xhtml#fn1", "#fn1", "notes.xhtml") into
// file part and URL-decoded fragment id. Returns true when a non-empty fragment
// is present.
bool splitHref(std::string_view href, std::string& outFile, std::string& outFragment);

// True when `tagName` is <aside> with an `id`/`xml:id` and either epub:type
// containing footnote/endnote/rearnote or role containing doc-footnote/doc-endnote.
// When non-null, `outId` receives the matched id attribute value.
bool isFootnoteAsideElement(const char* tagName, const char* const* atts, const char** outId = nullptr);

// Streaming HTML/XHTML extractor for a single target `#id` element.
// Designed for ZipFile::readFileToStream(..., allowEarlyStop = true): zero
// full-chapter buffering, <256 bytes stack usage, UTF-8-safe byte cap.
class FootnoteTextExtractor : private HtmlTokenizer::Sink {
 public:
  explicit FootnoteTextExtractor(std::string targetId, size_t maxBytes = DEFAULT_MAX_BYTES);

  // Feed the next raw XHTML chunk. Returns false once the target element closes
  // or hits `maxBytes` so the caller can stop unzipping early.
  bool feed(const char* data, size_t len);

  bool found() const { return found_; }
  bool truncated() const { return truncated_; }
  bool isFootnoteAside() const { return isFootnoteAside_; }
  const std::string& text() const { return text_; }

 private:
  void onText(const char* s, size_t len, bool decoded) override;
  void onAttribute(std::string_view name, std::string_view value) override;
  void onTag(const HtmlTokenizer::Tag& tag) override;
  void finishStartTag(std::string_view tag, bool selfClosing);
  void finishEndTag(std::string_view tag);
  void appendTextByte(char c);
  void appendUtf8(const char* s, size_t len);
  void noteBlockBreak();

  std::string targetId_;
  size_t maxBytes_ = DEFAULT_MAX_BYTES;
  std::string text_;
  HtmlTokenizer tokenizer_{*this};

  bool found_ = false;
  bool capturing_ = false;
  bool done_ = false;
  bool truncated_ = false;
  bool isFootnoteAside_ = false;
  bool pendingSpace_ = false;
  bool pendingNewline_ = false;

  int tagDepth_ = 0;
  int captureEndDepth_ = -1;
  int enclosingBlockDepth_ = -1;
  int skipRawDepth_ = -1;
  static constexpr int MAX_BLOCK_STACK = 32;
  int blockDepthStack_[MAX_BLOCK_STACK] = {};
  int blockStackLen_ = 0;

  bool tagHasFootnoteRole_ = false;
  bool tagIsTarget_ = false;
  char utf8Buf_[4] = {};
  uint8_t utf8Len_ = 0;
  uint8_t utf8Need_ = 0;
};

}  // namespace footnote_extract
