#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>

// Streaming HTML/XHTML tokenizer shared by in-book search (BookSearch.h), the
// footnote extractor and htmlToPlainText. Fed one byte at a time; reports text,
// attributes and finished tags to a sink. Skips comments, <!...> declarations
// and <?...?> instructions. Fixed buffers only: no heap, no recursion.
//
// Book files are untrusted: every buffer append is bounds-checked, and an
// over-long tag name, attribute or entity is cut short rather than overrun.
class HtmlTokenizer {
 public:
  struct Tag {
    std::string_view name;  // lowercased ASCII, at most NAME_BYTES - 1 bytes
    bool closing = false;
    bool selfClosing = false;  // written "<x/>"
  };

  class Sink {
   public:
    // Raw text arrives one byte per call. `decoded` marks the UTF-8 of a
    // resolved entity, which arrives whole. An entity that does not resolve
    // arrives as raw text, as written.
    virtual void onText(const char* s, size_t len, bool decoded) = 0;
    // Every attribute of a tag, before its onTag. Values stay undecoded.
    virtual void onAttribute(std::string_view /*name*/, std::string_view /*value*/) {}
    virtual void onTag(const Tag& tag) = 0;

   protected:
    ~Sink() = default;
  };

  static constexpr size_t NAME_BYTES = 24;
  static constexpr size_t VALUE_BYTES = 128;

  explicit HtmlTokenizer(Sink& sink) : sink_(sink) {}
  HtmlTokenizer(const HtmlTokenizer&) = delete;  // the sink is usually its owner

  void reset() { state_ = State::Text; }

  void push(const char c) {
    if (state_ == State::Text && c != '<' && c != '&') {
      sink_.onText(&c, 1, false);
      return;
    }
    pushMarkup(c);
  }

  // End of input: a half-read entity, or a tag cut off in its name, comes out
  // as the text it was written as. ponytail: a cut-off tag loses its attributes.
  void finish();

 private:
  enum class State : uint8_t {
    Text,
    TagOpen,
    TagName,
    AttrWait,
    AttrName,
    AfterAttrName,
    AttrValueWait,
    AttrValueQuoted,
    AttrValueUnquoted,
    Bang,
    Comment,
    Declaration,
    Entity,
  };

  void pushMarkup(char c);
  void startAttribute(char c);
  void commitAttribute();
  void finishTag();
  void finishEntity();
  void flushEntity();

  Sink& sink_;
  State state_ = State::Text;
  bool closing_ = false;
  bool selfClosing_ = false;
  char quote_ = 0;
  uint8_t dashes_ = 0;
  uint8_t nameLen_ = 0;
  uint8_t attrNameLen_ = 0;
  uint8_t valueLen_ = 0;
  uint8_t entityLen_ = 0;
  char name_[NAME_BYTES] = {};
  char attrName_[NAME_BYTES] = {};
  char value_[VALUE_BYTES] = {};
  char entity_[16] = {};  // "&name" plus room for the ';' lookupHtmlEntity needs
};
