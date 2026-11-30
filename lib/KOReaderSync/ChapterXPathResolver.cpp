#include "ChapterXPathResolver.h"

#include <Epub/VisibleTextUtils.h>
#include <Logging.h>
#include <Print.h>
#include <Utf8.h>
#include <XmlParserUtils.h>
#include <expat.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

namespace {
std::string stripPrefix(const XML_Char* name) {
  if (!name) {
    return "";
  }

  const char* local = std::strrchr(name, ':');
  return local ? std::string(local + 1) : std::string(name);
}

struct NameCounter {
  std::string name;
  int count;
};

// Mirrors crengine's IsEmptySpace(): only these four count as empty space.
bool isWhitespaceOnly(const XML_Char* data, const int len) {
  for (int i = 0; i < len; i++) {
    const char c = data[i];
    if (c != ' ' && c != '\r' && c != '\n' && c != '\t') {
      return false;
    }
  }
  return true;
}

struct ParentState {
  std::vector<NameCounter> children;

  int nextIndex(const std::string& name) {
    for (auto& child : children) {
      if (child.name == name) {
        child.count++;
        return child.count;
      }
    }

    children.push_back({name, 1});
    return 1;
  }
};

struct PathSegment {
  std::string name;
  int index;
};

// The element ancestry of the current node, with each element's index among its
// same-named siblings, as KOReader numbers them.
struct ElementPath {
  std::vector<ParentState> parents;
  std::vector<PathSegment> segments;

  void begin() { parents.emplace_back(); }
  void push(const std::string& name) {
    segments.push_back({name, parents.back().nextIndex(name)});
    parents.emplace_back();
  }
  void pop() {
    if (!segments.empty()) segments.pop_back();
    if (!parents.empty()) parents.pop_back();
  }
  void clear() {
    parents.clear();
    segments.clear();
  }
};

std::string buildParagraphXPath(const int spineIndex, const std::vector<PathSegment>& path, const int textNodeIndex,
                                const size_t charOffset) {
  std::string xpath = "/body/DocFragment[" + std::to_string(spineIndex + 1) + "]/body";
  for (const auto& segment : path) {
    xpath += "/" + segment.name + "[" + std::to_string(segment.index) + "]";
  }
  if (textNodeIndex > 0) {
    xpath += "/text()[" + std::to_string(textNodeIndex) + "]." + std::to_string(charOffset);
  }
  return xpath;
}

size_t countUtf8Codepoints(const XML_Char* data, const int len) {
  if (!data || len <= 0) {
    return 0;
  }

  size_t count = 0;
  const unsigned char* ptr = reinterpret_cast<const unsigned char*>(data);
  const unsigned char* end = ptr + len;
  while (ptr < end) {
    utf8NextCodepoint(&ptr);
    count++;
  }

  return count;
}

// One streaming pass over a chapter's XHTML. Tracks <body>; subclasses see the elements
// inside it through enter()/leave() and call stop() once they have their answer.
class ChapterWalk : public Print {
 public:
  explicit ChapterWalk(const int spineIndex = 0) : spineIndex(spineIndex) {
    parser = XML_ParserCreate(nullptr);
    if (!parser) {
      LOG_ERR("KOX", "Failed to create XML parser");
      return;
    }

    XML_SetUserData(parser, this);
    XML_SetElementHandler(
        parser,
        [](void* self, const XML_Char* name, const XML_Char**) { static_cast<ChapterWalk*>(self)->onStart(name); },
        [](void* self, const XML_Char* name) { static_cast<ChapterWalk*>(self)->onEnd(name); });
  }

  ~ChapterWalk() override { destroyXmlParser(parser); }

  // Streams the chapter through the parser; false when it could not be read or parsed.
  bool run(Epub& epub, const std::string& href) {
    return parser != nullptr && parseOk && epub.readItemContentsToStream(href, *this, 1024) && finish();
  }

  const std::string& getXPath() const { return xpath; }

  size_t write(uint8_t c) override { return write(&c, 1); }

  size_t write(const uint8_t* buffer, size_t size) override {
    if (!parser || !parseOk || stopped) {
      return size;
    }

    if (XML_Parse(parser, reinterpret_cast<const char*>(buffer), static_cast<int>(size), XML_FALSE) != XML_STATUS_OK) {
      const enum XML_Error error = XML_GetErrorCode(parser);
      if (error != XML_ERROR_ABORTED) {
        LOG_ERR("KOX", "XML parse error: %s", XML_ErrorString(error));
        parseOk = false;
      }
    }

    return size;
  }

 protected:
  virtual void bodyStart() {}
  virtual void bodyEnd() {}
  virtual void enter(const std::string& name) = 0;
  virtual void leave() = 0;

  void stop() {
    stopped = true;
    XML_StopParser(parser, XML_FALSE);
  }

  XML_Parser parser = nullptr;
  const int spineIndex;
  bool insideBody = false;
  bool stopped = false;
  std::string xpath;

 private:
  bool finish() {
    if (!parseOk || stopped) {
      return parseOk;
    }

    if (XML_Parse(parser, "", 0, XML_TRUE) == XML_STATUS_ERROR) {
      LOG_ERR("KOX", "Final XML parse error: %s", XML_ErrorString(XML_GetErrorCode(parser)));
      parseOk = false;
    }
    return parseOk;
  }

  void onStart(const XML_Char* rawName) {
    const std::string name = stripPrefix(rawName);

    if (!insideBody) {
      if (name == "body") {
        insideBody = true;
        bodyDepth = depth;
        bodyStart();
      }
    } else {
      enter(name);
    }
    depth++;
  }

  void onEnd(const XML_Char* rawName) {
    const std::string name = stripPrefix(rawName);

    depth--;
    if (!insideBody) {
      return;
    }

    if (depth == bodyDepth && name == "body") {
      insideBody = false;
      bodyEnd();
      return;
    }
    leave();
  }

  bool parseOk = true;
  int depth = 0;
  int bodyDepth = -1;
};

class ParagraphTextCounter final : public ChapterWalk {
 public:
  ParagraphTextCounter() {
    if (parser) {
      XML_SetCharacterDataHandler(parser, [](void* self, const XML_Char* data, const int len) {
        static_cast<ParagraphTextCounter*>(static_cast<ChapterWalk*>(self))->onCharacterData(data, len);
      });
    }
  }

  // Visible codepoints up to the end of the last non-whitespace run. Trailing formatting
  // whitespace is excluded so a 100% target still resolves inside real text.
  size_t totalVisibleChars() const { return lastTextEndChars; }

 private:
  void enter(const std::string& name) override {
    if (nonVisibleDepth > 0 || VisibleTextUtils::isNonVisibleElement(name)) {
      nonVisibleDepth++;
    }
  }

  void leave() override {
    if (nonVisibleDepth > 0) {
      nonVisibleDepth--;
    }
  }

  void bodyEnd() override { nonVisibleDepth = 0; }

  void onCharacterData(const XML_Char* data, const int len) {
    // Same scale as XPathProgressResolver: every visible body character.
    if (!insideBody || nonVisibleDepth > 0 || len <= 0) {
      return;
    }

    visibleChars += countUtf8Codepoints(data, len);
    if (!isWhitespaceOnly(data, len)) {
      // Trailing whitespace inside this run is single-byte, so bytes equal codepoints here.
      int trailing = 0;
      while (trailing < len && isWhitespaceOnly(data + len - 1 - trailing, 1)) {
        trailing++;
      }
      lastTextEndChars = visibleChars - static_cast<size_t>(trailing);
    }
  }

  uint16_t nonVisibleDepth = 0;
  size_t visibleChars = 0;
  size_t lastTextEndChars = 0;
};

class XPathParagraphResolver final : public ChapterWalk {
 public:
  XPathParagraphResolver(const int spineIndex, const int targetParagraph)
      : ChapterWalk(spineIndex), targetParagraph(targetParagraph) {}

 private:
  void bodyStart() override { path.begin(); }
  void bodyEnd() override { path.clear(); }

  void enter(const std::string& name) override {
    path.push(name);

    // <p> only: the section's xpathParagraphIndex counts paragraphs, and list items
    // have their own counter (xpathListItemIndex), as does the ParagraphStreamer that
    // resolves the index on the way back in.
    if (name == "p") {
      paragraphCount++;
    }
    if (paragraphCount == targetParagraph) {
      xpath = buildParagraphXPath(spineIndex, path.segments, 0, 0);
      stop();
    }
  }

  void leave() override { path.pop(); }

  const int targetParagraph;
  int paragraphCount = 0;
  ElementPath path;
};

class XPathProgressResolver final : public ChapterWalk {
 public:
  enum class BoundaryMode { Exclusive, Inclusive };

  XPathProgressResolver(const int spineIndex, const size_t targetVisibleChar,
                        const BoundaryMode boundaryMode = BoundaryMode::Exclusive)
      : ChapterWalk(spineIndex), targetVisibleChar(targetVisibleChar), boundaryMode(boundaryMode) {
    if (!parser) {
      return;
    }
    const auto boundary = [](void* self) {
      static_cast<XPathProgressResolver*>(static_cast<ChapterWalk*>(self))->onMarkupBoundary();
    };
    XML_SetCharacterDataHandler(parser, [](void* self, const XML_Char* data, const int len) {
      static_cast<XPathProgressResolver*>(static_cast<ChapterWalk*>(self))->onCharacterData(data, len);
    });
    XML_SetCommentHandler(parser, [](void* self, const XML_Char*) {
      static_cast<XPathProgressResolver*>(static_cast<ChapterWalk*>(self))->onMarkupBoundary();
    });
    XML_SetProcessingInstructionHandler(parser, [](void* self, const XML_Char*, const XML_Char*) {
      static_cast<XPathProgressResolver*>(static_cast<ChapterWalk*>(self))->onMarkupBoundary();
    });
    XML_SetCdataSectionHandler(parser, boundary, boundary);
  }

 private:
  void bodyStart() override {
    path.begin();
    textNodeIndexStack.push_back(0);
  }

  void bodyEnd() override {
    path.clear();
    textNodeIndexStack.clear();
    nonVisibleDepth = 0;
  }

  void enter(const std::string& name) override {
    pendingTextNode = true;
    path.push(name);
    textNodeIndexStack.push_back(0);

    if (nonVisibleDepth > 0 || VisibleTextUtils::isNonVisibleElement(name)) {
      nonVisibleDepth++;
    }
  }

  void leave() override {
    if (nonVisibleDepth > 0) {
      nonVisibleDepth--;
    }

    pendingTextNode = true;
    if (!textNodeIndexStack.empty()) {
      textNodeIndexStack.pop_back();
    }
    path.pop();
  }

  // Visible-offset counting mirrors ChapterHtmlSlimParser::characterData (every body
  // codepoint outside non-visible elements), so offsets recorded by the page LUT line up
  // with what is counted here regardless of which elements hold the text.
  void onCharacterData(const XML_Char* data, const int len) {
    if (!insideBody || nonVisibleDepth > 0 || len <= 0 || stopped) {
      return;
    }

    const size_t codepointCount = countUtf8Codepoints(data, len);
    if (codepointCount == 0) {
      return;
    }
    const bool whitespaceOnly = isWhitespaceOnly(data, len);

    // Start a new text node on first non-empty content after any structural boundary.
    // Only counting non-empty nodes matches KOReader's text()[N] indexing behavior,
    // which skips empty text nodes created by bare <a id="anchor"/> anchors. crengine
    // also drops a whitespace-only run that is the first child of a block element, but
    // "block" there comes from the computed style (display, white-space), which this
    // resolver does not see, so such a run is counted here like any other.
    if (pendingTextNode) {
      if (!textNodeIndexStack.empty()) {
        textNodeIndexStack.back()++;
      }
      textNodeStartChars = visibleChars;
      pendingTextNode = false;
    }

    // Whitespace-only runs are never used as anchors: a target that falls inside one is
    // carried forward and resolves at the start of the next text run instead.
    const size_t nextVisibleChars = visibleChars + codepointCount;
    const bool targetReached = boundaryMode == BoundaryMode::Inclusive ? targetVisibleChar <= nextVisibleChars
                                                                       : targetVisibleChar < nextVisibleChars;
    if (targetReached && !whitespaceOnly) {
      const size_t delta = targetVisibleChar > visibleChars ? targetVisibleChar - visibleChars : 0;
      const int texNode = textNodeIndexStack.empty() ? 0 : textNodeIndexStack.back();
      const size_t charOff = visibleChars - textNodeStartChars + delta;
      xpath = buildParagraphXPath(spineIndex, path.segments, texNode, charOff);
      stop();
      return;
    }

    visibleChars = nextVisibleChars;
  }

  void onMarkupBoundary() {
    if (!insideBody || nonVisibleDepth > 0 || stopped) {
      return;
    }

    pendingTextNode = true;
  }

  const size_t targetVisibleChar;
  const BoundaryMode boundaryMode;
  bool pendingTextNode = true;
  uint16_t nonVisibleDepth = 0;
  size_t visibleChars = 0;
  size_t textNodeStartChars = 0;
  std::vector<int> textNodeIndexStack;
  ElementPath path;
};

// The spine item's href, or "" when spineIndex is out of range.
std::string chapterHref(Epub& epub, const int spineIndex) {
  if (spineIndex < 0 || spineIndex >= epub.getSpineItemsCount()) {
    return "";
  }
  return epub.getSpineItem(spineIndex).href;
}
}  // namespace

std::string ChapterXPathResolver::findXPathForParagraph(Epub& epub, const int spineIndex,
                                                        const uint16_t paragraphIndex) {
  const auto href = paragraphIndex == 0 ? std::string() : chapterHref(epub, spineIndex);
  if (href.empty()) {
    return "";
  }

  XPathParagraphResolver resolver(spineIndex, paragraphIndex);
  if (!resolver.run(epub, href)) {
    return "";
  }
  if (resolver.getXPath().empty()) {
    LOG_DBG("KOX", "Paragraph %u not found in spine %d", paragraphIndex, spineIndex);
  } else {
    LOG_DBG("KOX", "Resolved paragraph %u in spine %d -> %s", paragraphIndex, spineIndex, resolver.getXPath().c_str());
  }
  return resolver.getXPath();
}

std::string ChapterXPathResolver::findXPathForVisibleTextOffset(Epub& epub, const int spineIndex,
                                                                const uint32_t visibleTextOffset) {
  const auto href = chapterHref(epub, spineIndex);
  if (href.empty()) {
    return "";
  }

  XPathProgressResolver resolver(spineIndex, visibleTextOffset);
  if (!resolver.run(epub, href)) {
    return "";
  }
  if (resolver.getXPath().empty()) {
    LOG_DBG("KOX", "Visible offset %u not found in spine %d", visibleTextOffset, spineIndex);
  } else {
    LOG_DBG("KOX", "Resolved visible offset %u in spine %d -> %s", visibleTextOffset, spineIndex,
            resolver.getXPath().c_str());
  }
  return resolver.getXPath();
}

std::string ChapterXPathResolver::findXPathForProgress(Epub& epub, const int spineIndex,
                                                       const float intraSpineProgress) {
  const auto href = chapterHref(epub, spineIndex);
  if (href.empty()) {
    return "";
  }

  if (!(intraSpineProgress > 0.0f)) {
    return "/body/DocFragment[" + std::to_string(spineIndex + 1) + "]/body";
  }

  ParagraphTextCounter counter;
  if (!counter.run(epub, href)) {
    return "";
  }

  const size_t totalVisibleChars = counter.totalVisibleChars();
  if (totalVisibleChars == 0) {
    return "";
  }

  const float clamped = std::max(0.0f, std::min(1.0f, intraSpineProgress));
  const size_t targetVisibleChar =
      std::max<size_t>(1, std::min(totalVisibleChars, static_cast<size_t>(std::ceil(clamped * totalVisibleChars))));

  XPathProgressResolver resolver(spineIndex, targetVisibleChar, XPathProgressResolver::BoundaryMode::Inclusive);
  if (!resolver.run(epub, href)) {
    return "";
  }
  if (resolver.getXPath().empty()) {
    LOG_DBG("KOX", "Could not resolve progress %.3f in spine %d", intraSpineProgress, spineIndex);
  } else {
    LOG_DBG("KOX", "Resolved progress %.3f in spine %d -> %s", intraSpineProgress, spineIndex,
            resolver.getXPath().c_str());
  }
  return resolver.getXPath();
}
