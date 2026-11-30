#include "HtmlTokenizer.h"

#include <Utf8.h>

#include <cstring>

#include "htmlEntities.h"

namespace {

bool isSpace(const char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f'; }

char lower(const char c) { return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c; }

bool isAlnum(const char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }

// XML NameStartChar, ASCII part plus every non-ASCII byte. Anything else after
// '<' ("x < y") is text, as expat would never see a tag there.
bool isNameStart(const char c) {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || c == ':' ||
         static_cast<unsigned char>(c) >= 0x80;
}

void append(char* buf, uint8_t& len, const size_t cap, const char c) {
  if (len < cap - 1) buf[len++] = c;
}

// "&#NNN" / "&#xHHH" (no ';') to a Unicode scalar value, 0 when invalid.
uint32_t numericEntity(const char* s, const size_t len) {
  size_t i = 2;
  uint32_t base = 10;
  if (i < len && (s[i] == 'x' || s[i] == 'X')) {
    base = 16;
    ++i;
  }
  if (i == len) return 0;
  uint32_t cp = 0;
  for (; i < len; ++i) {
    const char c = s[i];
    uint32_t digit;
    if (c >= '0' && c <= '9')
      digit = c - '0';
    else if (base == 16 && c >= 'a' && c <= 'f')
      digit = c - 'a' + 10;
    else if (base == 16 && c >= 'A' && c <= 'F')
      digit = c - 'A' + 10;
    else
      return 0;
    cp = cp * base + digit;
    if (cp > 0x10FFFF) return 0;
  }
  if (cp >= 0xD800 && cp <= 0xDFFF) return 0;
  return cp;
}

}  // namespace

void HtmlTokenizer::flushEntity() {
  sink_.onText(entity_, entityLen_, false);
  entityLen_ = 0;
  state_ = State::Text;
}

void HtmlTokenizer::finishEntity() {
  if (entityLen_ >= 2 && entity_[1] == '#') {
    char utf8[4];
    const uint32_t cp = numericEntity(entity_, entityLen_);
    if (cp != 0) {
      sink_.onText(utf8, utf8EncodeCodepoint(cp, utf8) - utf8, true);
      entityLen_ = 0;
      state_ = State::Text;
      return;
    }
  } else if (entityLen_ >= 2) {
    entity_[entityLen_] = ';';  // room kept: entityLen_ < sizeof(entity_) - 1
    if (const char* resolved = lookupHtmlEntity(entity_, entityLen_ + 1)) {
      sink_.onText(resolved, strlen(resolved), true);
      entityLen_ = 0;
      state_ = State::Text;
      return;
    }
  }
  flushEntity();
  sink_.onText(";", 1, false);
}

void HtmlTokenizer::startAttribute(const char c) {
  attrNameLen_ = 0;
  valueLen_ = 0;
  selfClosing_ = false;
  append(attrName_, attrNameLen_, NAME_BYTES, lower(c));
  state_ = State::AttrName;
}

void HtmlTokenizer::commitAttribute() {
  if (attrNameLen_ > 0) {
    sink_.onAttribute(std::string_view(attrName_, attrNameLen_), std::string_view(value_, valueLen_));
  }
  attrNameLen_ = 0;
  valueLen_ = 0;
}

void HtmlTokenizer::finishTag() {
  commitAttribute();
  sink_.onTag(Tag{std::string_view(name_, nameLen_), closing_, selfClosing_});
  state_ = State::Text;
}

void HtmlTokenizer::finish() {
  if (state_ == State::Entity) {
    flushEntity();
  } else if (state_ == State::TagOpen || state_ == State::TagName) {
    sink_.onText("<", 1, false);
    if (closing_) sink_.onText("/", 1, false);
    for (uint8_t i = 0; i < nameLen_; ++i) sink_.onText(&name_[i], 1, false);
  }
  state_ = State::Text;
}

void HtmlTokenizer::pushMarkup(const char c) {
  switch (state_) {
    case State::Text:
      if (c == '<') {
        state_ = State::TagOpen;
        closing_ = false;
        selfClosing_ = false;
        nameLen_ = 0;
        attrNameLen_ = 0;
        valueLen_ = 0;
      } else {  // '&'
        entity_[0] = '&';
        entityLen_ = 1;
        state_ = State::Entity;
      }
      break;

    case State::Entity:
      if (c == ';') {
        finishEntity();
      } else if (entityLen_ < sizeof(entity_) - 1 && (isAlnum(c) || c == '#')) {
        entity_[entityLen_++] = c;
      } else {
        flushEntity();
        push(c);
      }
      break;

    case State::TagOpen:
      if (c == '/' && !closing_) {
        closing_ = true;
      } else if (c == '!' && !closing_) {
        dashes_ = 0;
        state_ = State::Bang;
      } else if (c == '?' && !closing_) {
        state_ = State::Declaration;
      } else if (isNameStart(c)) {
        append(name_, nameLen_, NAME_BYTES, lower(c));
        state_ = State::TagName;
      } else if (closing_ && c == '>') {
        finishTag();  // "</>": an empty end tag, which every sink ignores
      } else {
        sink_.onText("<", 1, false);
        if (closing_) sink_.onText("/", 1, false);
        state_ = State::Text;
        push(c);
      }
      break;

    case State::TagName:
      if (c == '>') {
        finishTag();
      } else if (c == '/') {
        selfClosing_ = true;
        state_ = State::AttrWait;
      } else if (isSpace(c)) {
        state_ = State::AttrWait;
      } else {
        append(name_, nameLen_, NAME_BYTES, lower(c));
      }
      break;

    case State::AttrWait:
      if (c == '>') {
        finishTag();
      } else if (c == '/') {
        selfClosing_ = true;
      } else if (!isSpace(c)) {
        startAttribute(c);
      }
      break;

    case State::AttrName:
    case State::AfterAttrName:
      if (c == '=') {
        state_ = State::AttrValueWait;
      } else if (c == '>') {
        finishTag();
      } else if (c == '/') {
        commitAttribute();
        selfClosing_ = true;
        state_ = State::AttrWait;
      } else if (isSpace(c)) {
        state_ = State::AfterAttrName;
      } else if (state_ == State::AfterAttrName) {
        commitAttribute();
        startAttribute(c);
      } else {
        append(attrName_, attrNameLen_, NAME_BYTES, lower(c));
      }
      break;

    case State::AttrValueWait:
      if (c == '"' || c == '\'') {
        quote_ = c;
        state_ = State::AttrValueQuoted;
      } else if (c == '>') {
        finishTag();
      } else if (!isSpace(c)) {
        append(value_, valueLen_, VALUE_BYTES, c);
        state_ = State::AttrValueUnquoted;
      }
      break;

    case State::AttrValueQuoted:
      if (c == quote_) {
        commitAttribute();
        state_ = State::AttrWait;
      } else {
        append(value_, valueLen_, VALUE_BYTES, c);
      }
      break;

    case State::AttrValueUnquoted:
      if (c == '>') {
        finishTag();
      } else if (isSpace(c)) {
        commitAttribute();
        state_ = State::AttrWait;
      } else {
        append(value_, valueLen_, VALUE_BYTES, c);
      }
      break;

    case State::Bang:  // after "<!": "--" opens a comment, anything else is a declaration
      if (c == '-' && ++dashes_ == 2) {
        dashes_ = 0;
        state_ = State::Comment;
      } else if (c == '>') {
        state_ = State::Text;
      } else if (c != '-') {
        state_ = State::Declaration;
      }
      break;

    case State::Comment:
      if (c == '-') {
        if (dashes_ < 2) ++dashes_;
      } else if (c == '>' && dashes_ >= 2) {
        state_ = State::Text;
      } else {
        dashes_ = 0;
      }
      break;

    case State::Declaration:
      if (c == '>') state_ = State::Text;
      break;
  }
}
