#include "FootnoteExtractor.h"

namespace footnote_extract {

namespace {

char asciiLower(const char c) { return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c; }

bool asciiSpace(const char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f'; }

bool equalsIgnoreCase(std::string_view a, std::string_view b) {
  if (a.size() != b.size()) return false;
  for (size_t i = 0; i < a.size(); ++i) {
    if (asciiLower(a[i]) != asciiLower(b[i])) return false;
  }
  return true;
}

bool hasTokenIgnoreCase(std::string_view list, std::string_view token) {
  size_t pos = 0;
  while (pos < list.size()) {
    while (pos < list.size() && asciiSpace(list[pos])) ++pos;
    const size_t start = pos;
    while (pos < list.size() && !asciiSpace(list[pos])) ++pos;
    if (pos > start && equalsIgnoreCase(list.substr(start, pos - start), token)) return true;
  }
  return false;
}

bool isFootnoteTypeValue(std::string_view val) {
  return hasTokenIgnoreCase(val, "footnote") || hasTokenIgnoreCase(val, "endnote") ||
         hasTokenIgnoreCase(val, "rearnote");
}

bool isFootnoteRoleValue(std::string_view val) {
  return hasTokenIgnoreCase(val, "doc-footnote") || hasTokenIgnoreCase(val, "doc-endnote");
}

int hexDigit(const char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

std::string percentDecode(std::string_view input) {
  std::string out;
  out.reserve(input.size());
  for (size_t i = 0; i < input.size(); ++i) {
    if (input[i] == '%' && i + 2 < input.size()) {
      const int hi = hexDigit(input[i + 1]);
      const int lo = hexDigit(input[i + 2]);
      if (hi >= 0 && lo >= 0) {
        out.push_back(static_cast<char>((hi << 4) | lo));
        i += 2;
        continue;
      }
    }
    out.push_back(input[i]);
  }
  return out;
}

bool isVoidTag(std::string_view tag) {
  static constexpr const char* kVoid[] = {"area",  "base", "br",   "col",   "embed",  "hr",    "img",
                                          "input", "link", "meta", "param", "source", "track", "wbr"};
  for (const char* v : kVoid) {
    if (tag == v) return true;
  }
  return false;
}

bool isContainerBlockTag(std::string_view tag) {
  static constexpr const char* kBlocks[] = {"p", "li", "div", "aside", "dd", "blockquote", "section"};
  for (const char* b : kBlocks) {
    if (tag == b) return true;
  }
  return false;
}

bool isBreakTag(std::string_view tag) {
  static constexpr const char* kBreak[] = {"p",  "div", "li", "br", "blockquote", "tr", "dd",
                                           "dt", "h1",  "h2", "h3", "h4",         "h5", "h6"};
  for (const char* b : kBreak) {
    if (tag == b) return true;
  }
  return false;
}

bool isInlineAnchorTag(std::string_view tag) { return tag == "a" || tag == "span" || tag == "sup"; }

bool isRawSkipTag(std::string_view tag) { return tag == "style" || tag == "script" || tag == "svg"; }

}  // namespace

bool splitHref(const std::string_view href, std::string& outFile, std::string& outFragment) {
  const size_t hash = href.find('#');
  if (hash == std::string_view::npos) {
    outFile.assign(href);
    outFragment.clear();
    return false;
  }
  outFile.assign(href.substr(0, hash));
  outFragment = percentDecode(href.substr(hash + 1));
  return !outFragment.empty();
}

bool isFootnoteAsideElement(const char* tagName, const char* const* atts, const char** outId) {
  if (outId) *outId = nullptr;
  if (!tagName || !atts || !equalsIgnoreCase(tagName, "aside")) return false;
  const char* id = nullptr;
  bool isFootnote = false;
  for (int i = 0; atts[i] && atts[i + 1]; i += 2) {
    const std::string_view name(atts[i]);
    const std::string_view val(atts[i + 1]);
    if (name == "id" || name == "xml:id") {
      if (!val.empty()) id = atts[i + 1];
    } else if (equalsIgnoreCase(name, "epub:type") && isFootnoteTypeValue(val)) {
      isFootnote = true;
    } else if (equalsIgnoreCase(name, "role") && isFootnoteRoleValue(val)) {
      isFootnote = true;
    }
  }
  if (!isFootnote || !id) return false;
  if (outId) *outId = id;
  return true;
}

FootnoteTextExtractor::FootnoteTextExtractor(std::string targetId, const size_t maxBytes)
    : targetId_(std::move(targetId)), maxBytes_(maxBytes) {}

void FootnoteTextExtractor::onAttribute(const std::string_view name, const std::string_view val) {
  if (name == "id" || name == "xml:id") {
    tagIsTarget_ = !targetId_.empty() && val == targetId_;
  } else if (name == "epub:type" && isFootnoteTypeValue(val)) {
    tagHasFootnoteRole_ = true;
  } else if (name == "role" && isFootnoteRoleValue(val)) {
    tagHasFootnoteRole_ = true;
  }
}

void FootnoteTextExtractor::onTag(const HtmlTokenizer::Tag& tag) {
  utf8Len_ = 0;
  utf8Need_ = 0;
  if (tag.closing)
    finishEndTag(tag.name);
  else
    finishStartTag(tag.name, tag.selfClosing);
  tagHasFootnoteRole_ = false;
  tagIsTarget_ = false;
}

void FootnoteTextExtractor::onText(const char* s, const size_t len, const bool decoded) {
  if (!decoded) {
    for (size_t i = 0; i < len && !done_; ++i) appendTextByte(s[i]);
  } else if (len == 1 && asciiSpace(s[0])) {
    appendTextByte(' ');
  } else {
    appendUtf8(s, len);
  }
}

void FootnoteTextExtractor::noteBlockBreak() {
  if (!text_.empty()) {
    pendingNewline_ = true;
    pendingSpace_ = false;
  }
}

void FootnoteTextExtractor::appendUtf8(const char* s, const size_t len) {
  if (!capturing_ || done_ || len == 0 || skipRawDepth_ >= 0) return;
  const bool emitNewline = pendingNewline_ && !text_.empty();
  const bool emitSpace = !emitNewline && pendingSpace_ && !text_.empty();
  const size_t prefix = (emitNewline || emitSpace) ? 1 : 0;
  if (text_.size() + prefix + len > maxBytes_) {
    truncated_ = true;
    capturing_ = false;
    done_ = true;
    return;
  }
  if (emitNewline)
    text_.push_back('\n');
  else if (emitSpace)
    text_.push_back(' ');
  pendingNewline_ = false;
  pendingSpace_ = false;
  text_.append(s, len);
}

void FootnoteTextExtractor::appendTextByte(const char c) {
  if (!capturing_ || done_ || skipRawDepth_ >= 0) return;
  if (asciiSpace(c)) {
    utf8Len_ = 0;
    utf8Need_ = 0;
    if (!text_.empty() && !pendingNewline_) pendingSpace_ = true;
    return;
  }
  const unsigned char u = static_cast<unsigned char>(c);
  if (u < 0x80) {
    utf8Len_ = 0;
    utf8Need_ = 0;
    appendUtf8(&c, 1);
    return;
  }
  if ((u & 0xC0) == 0xC0) {
    utf8Buf_[0] = c;
    utf8Len_ = 1;
    if ((u & 0xE0) == 0xC0)
      utf8Need_ = 2;
    else if ((u & 0xF0) == 0xE0)
      utf8Need_ = 3;
    else if ((u & 0xF8) == 0xF0)
      utf8Need_ = 4;
    else
      utf8Need_ = 1;
    return;
  }
  if (utf8Need_ > 0 && utf8Len_ < utf8Need_) {
    utf8Buf_[utf8Len_++] = c;
    if (utf8Len_ == utf8Need_) {
      appendUtf8(utf8Buf_, utf8Need_);
      utf8Len_ = 0;
      utf8Need_ = 0;
    }
  }
}

void FootnoteTextExtractor::finishStartTag(const std::string_view tag, const bool selfClosingTag) {
  const bool selfClosing = selfClosingTag || isVoidTag(tag);
  const int thisDepth = tagDepth_;
  if (!selfClosing) ++tagDepth_;

  if (!found_) {
    if (tagIsTarget_) {
      found_ = true;
      isFootnoteAside_ = (tag == "aside" && tagHasFootnoteRole_);
      if (selfClosing) {
        // Empty anchor like <a id="fn1"/>: capture the rest of the enclosing block.
        if (blockStackLen_ > 0) {
          capturing_ = true;
          captureEndDepth_ = blockDepthStack_[blockStackLen_ - 1];
        } else {
          done_ = true;
        }
      } else {
        capturing_ = true;
        captureEndDepth_ = thisDepth;
        if (isInlineAnchorTag(tag) && blockStackLen_ > 0) {
          enclosingBlockDepth_ = blockDepthStack_[blockStackLen_ - 1];
        }
      }
      return;
    }
    if (!selfClosing && isContainerBlockTag(tag) && blockStackLen_ < MAX_BLOCK_STACK) {
      blockDepthStack_[blockStackLen_++] = thisDepth;
    }
    return;
  }

  if (capturing_) {
    if (skipRawDepth_ < 0 && !selfClosing && isRawSkipTag(tag)) {
      skipRawDepth_ = thisDepth;
    } else if (skipRawDepth_ < 0 && isBreakTag(tag)) {
      noteBlockBreak();
    }
  }
}

void FootnoteTextExtractor::finishEndTag(const std::string_view tag) {
  if (tagDepth_ > 0) --tagDepth_;
  while (blockStackLen_ > 0 && blockDepthStack_[blockStackLen_ - 1] >= tagDepth_) {
    --blockStackLen_;
  }
  if (!capturing_) return;

  if (skipRawDepth_ >= 0) {
    if (tagDepth_ <= skipRawDepth_) skipRawDepth_ = -1;
    return;
  }
  if (isBreakTag(tag)) noteBlockBreak();

  if (tagDepth_ <= captureEndDepth_) {
    // Inline anchor like <a id="fn1">[1]</a> followed by the note text inside the same <p>/<li>.
    if (enclosingBlockDepth_ >= 0 && text_.size() <= 12) {
      captureEndDepth_ = enclosingBlockDepth_;
      enclosingBlockDepth_ = -1;
      if (!text_.empty() && !pendingNewline_) pendingSpace_ = true;
      return;
    }
    capturing_ = false;
    done_ = true;
  }
}

bool FootnoteTextExtractor::feed(const char* data, const size_t len) {
  if (done_) return false;
  if (!data) return true;
  for (size_t i = 0; i < len && !done_; ++i) tokenizer_.push(data[i]);
  return !done_;
}

}  // namespace footnote_extract
