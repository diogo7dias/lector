#include "XPathContentResolver.h"

#include <Epub/VisibleTextUtils.h>
#include <Logging.h>
#include <Print.h>
#include <Utf8.h>
#include <XmlParserUtils.h>
#include <expat.h>
#include <strings.h>

#include <algorithm>
#include <cstring>
#include <string>
#include <vector>

namespace {

struct XPathStep {
  std::string tag;
  int siblingIndex = 0;  // 1-based, 0 = match any
};

struct ParsedXPath {
  int spineIndex = -1;
  std::vector<XPathStep> steps;
  int textNode = 1;
  int charOffset = 0;
  bool bodyText = false;
  bool chapterStart = false;
};

int parseBracketInt(const std::string& s, const size_t numStart, size_t& closeOut) {
  closeOut = s.find(']', numStart);
  if (closeOut == std::string::npos || closeOut == numStart) return -1;
  int val = 0;
  for (size_t i = numStart; i < closeOut; ++i) {
    if (s[i] < '0' || s[i] > '9') return -1;
    val = val * 10 + (s[i] - '0');
  }
  return val;
}

bool parseXPath(const std::string& xpath, ParsedXPath& out) {
  out = ParsedXPath{};
  static constexpr char kDocFrag[] = "/body/DocFragment[";
  const size_t fragPos = xpath.find(kDocFrag);
  if (fragPos == std::string::npos) return false;
  size_t fragEnd = 0;
  const int docFrag = parseBracketInt(xpath, fragPos + sizeof(kDocFrag) - 1, fragEnd);
  if (docFrag < 1) return false;
  out.spineIndex = docFrag - 1;

  size_t pos = fragEnd + 1;
  if (pos >= xpath.size() || xpath[pos] == '.') {
    out.chapterStart = true;
    return true;
  }
  static constexpr char kBody[] = "/body";
  if (xpath.compare(pos, sizeof(kBody) - 1, kBody) != 0) return true;
  pos += sizeof(kBody) - 1;
  if (pos >= xpath.size()) {
    out.chapterStart = true;
    return true;
  }
  if (xpath[pos] != '/') return true;
  ++pos;
  if (pos >= xpath.size()) {
    out.chapterStart = true;
    return true;
  }

  // Locate optional terminal /text()[N].C or .C.
  size_t stepsEnd = xpath.rfind("/text()");
  if (stepsEnd != std::string::npos && stepsEnd >= pos) {
    const size_t afterText = stepsEnd + 7;  // strlen("/text()")
    if (afterText < xpath.size() && xpath[afterText] == '[') {
      size_t close = 0;
      const int idx = parseBracketInt(xpath, afterText + 1, close);
      if (idx > 0) out.textNode = idx;
    }
    const size_t dot = xpath.find('.', afterText);
    if (dot != std::string::npos && dot + 1 < xpath.size()) {
      int v = 0;
      bool ok = true;
      for (size_t i = dot + 1; i < xpath.size(); ++i) {
        if (xpath[i] < '0' || xpath[i] > '9') {
          ok = false;
          break;
        }
        v = v * 10 + (xpath[i] - '0');
      }
      if (ok) out.charOffset = v;
    }
  } else {
    stepsEnd = xpath.size();
    const size_t dot = xpath.rfind('.');
    if (dot != std::string::npos && dot > pos && dot + 1 < xpath.size()) {
      int v = 0;
      bool ok = true;
      for (size_t i = dot + 1; i < xpath.size(); ++i) {
        if (xpath[i] < '0' || xpath[i] > '9') {
          ok = false;
          break;
        }
        v = v * 10 + (xpath[i] - '0');
      }
      if (ok) {
        out.charOffset = v;
        stepsEnd = dot;
      }
    }
  }

  if (xpath.compare(pos, 6, "text()") == 0) {
    out.bodyText = true;
    return true;
  }

  while (pos < stepsEnd && out.steps.size() < 16) {
    const size_t slash = xpath.find('/', pos);
    const size_t segEnd = (slash != std::string::npos && slash < stepsEnd) ? slash : stepsEnd;
    const size_t bracket = xpath.find('[', pos);
    const size_t nameEnd = (bracket != std::string::npos && bracket < segEnd) ? bracket : segEnd;
    if (nameEnd <= pos) break;
    XPathStep step;
    step.tag = xpath.substr(pos, nameEnd - pos);
    if (bracket != std::string::npos && bracket < segEnd) {
      size_t close = 0;
      const int idx = parseBracketInt(xpath, bracket + 1, close);
      if (idx > 0 && close < segEnd) step.siblingIndex = idx;
    }
    out.steps.push_back(std::move(step));
    pos = (slash != std::string::npos && slash < stepsEnd) ? slash + 1 : stepsEnd;
  }
  return true;
}

std::string stripPrefix(const XML_Char* name) {
  if (!name) return "";
  const char* local = std::strrchr(name, ':');
  return local ? std::string(local + 1) : std::string(name);
}

size_t countUtf8Codepoints(const XML_Char* data, const int len) {
  if (!data || len <= 0) return 0;
  size_t count = 0;
  const unsigned char* ptr = reinterpret_cast<const unsigned char*>(data);
  const unsigned char* end = ptr + len;
  while (ptr < end) {
    utf8NextCodepoint(&ptr);
    ++count;
  }
  return count;
}

struct NameCounter {
  std::string name;
  int count;
};

struct ParentState {
  std::vector<NameCounter> children;
  int nextIndex(const std::string& name) {
    for (auto& c : children) {
      if (c.name == name) return ++c.count;
    }
    children.push_back({name, 1});
    return 1;
  }
};

struct PathSegment {
  std::string name;
  int index;
};

class ReverseWalk final : public Print {
 public:
  explicit ReverseWalk(const ParsedXPath& target) : target(target) {
    parser = XML_ParserCreate(nullptr);
    if (!parser) return;
    XML_SetUserData(parser, this);
    XML_SetElementHandler(
        parser,
        [](void* self, const XML_Char* name, const XML_Char**) { static_cast<ReverseWalk*>(self)->onStart(name); },
        [](void* self, const XML_Char* name) { static_cast<ReverseWalk*>(self)->onEnd(name); });
    XML_SetCharacterDataHandler(parser, [](void* self, const XML_Char* data, const int len) {
      static_cast<ReverseWalk*>(self)->onChars(data, len);
    });
    const auto boundary = [](void* self) { static_cast<ReverseWalk*>(self)->onBoundary(); };
    XML_SetCommentHandler(parser, [](void* self, const XML_Char*) { static_cast<ReverseWalk*>(self)->onBoundary(); });
    XML_SetProcessingInstructionHandler(
        parser, [](void* self, const XML_Char*, const XML_Char*) { static_cast<ReverseWalk*>(self)->onBoundary(); });
    XML_SetCdataSectionHandler(parser, boundary, boundary);
  }

  ~ReverseWalk() override { destroyXmlParser(parser); }

  bool run(Epub& epub, const std::string& href) {
    if (!parser || !epub.readItemContentsToStream(href, *this, 1024)) return false;
    if (parseOk && XML_Parse(parser, "", 0, XML_TRUE) == XML_STATUS_ERROR) parseOk = false;
    return parseOk;
  }

  size_t write(uint8_t c) override { return write(&c, 1); }
  size_t write(const uint8_t* buffer, size_t size) override {
    if (!parser || !parseOk) return size;
    if (XML_Parse(parser, reinterpret_cast<const char*>(buffer), static_cast<int>(size), XML_FALSE) != XML_STATUS_OK) {
      parseOk = false;
    }
    return size;
  }

  bool hasMatch() const { return strictFound || relaxedFound; }
  size_t targetOffset() const { return strictFound ? strictOffset : relaxedOffset; }
  float progress() const {
    return totalVisChars > 0 ? static_cast<float>(targetOffset()) / static_cast<float>(totalVisChars) : 0.0f;
  }

 private:
  bool matchesSteps(const bool relaxed) const {
    const size_t need = target.steps.size();
    if (need == 0) return false;
    if (relaxed ? (segments.size() < need) : (segments.size() != need)) return false;
    const size_t base = segments.size() - need;
    for (size_t i = 0; i < need; ++i) {
      if (strcasecmp(segments[base + i].name.c_str(), target.steps[i].tag.c_str()) != 0) return false;
      if (target.steps[i].siblingIndex != 0 && segments[base + i].index != target.steps[i].siblingIndex) return false;
    }
    return true;
  }

  void checkMatchEntry() {
    const bool strictNow = target.bodyText ? segments.empty() : matchesSteps(false);
    const bool relaxedNow = !target.bodyText && matchesSteps(true);
    if (!strictFound && strictNow) {
      inStrict = true;
      strictDepth = depth;
      strictNodeChars = 0;
      if (target.charOffset <= 0 && target.textNode <= 1) {
        strictOffset = totalVisChars;
        strictFound = true;
      }
    }
    if (!relaxedFound && relaxedNow) {
      inRelaxed = true;
      relaxedDepth = depth;
      relaxedNodeChars = 0;
      if (target.charOffset <= 0 && target.textNode <= 1) {
        relaxedOffset = totalVisChars;
        relaxedFound = true;
      }
    }
  }

  void onStart(const XML_Char* rawName) {
    const std::string name = stripPrefix(rawName);
    if (!insideBody) {
      if (strcasecmp(name.c_str(), "body") == 0) {
        insideBody = true;
        bodyDepth = depth;
        parents.emplace_back();
        textNodes.push_back(0);
        pendingTextNode = true;
        if (target.bodyText) checkMatchEntry();
      }
      ++depth;
      return;
    }
    pendingTextNode = true;
    const int idx = parents.back().nextIndex(name);
    segments.push_back({name, idx});
    parents.emplace_back();
    textNodes.push_back(0);
    if (nonVisibleDepth > 0 || VisibleTextUtils::isNonVisibleElement(name)) {
      ++nonVisibleDepth;
    } else {
      checkMatchEntry();
    }
    ++depth;
  }

  void onEnd(const XML_Char* rawName) {
    const std::string name = stripPrefix(rawName);
    --depth;
    if (!insideBody) return;
    if (depth == bodyDepth && strcasecmp(name.c_str(), "body") == 0) {
      insideBody = false;
      inStrict = false;
      inRelaxed = false;
      segments.clear();
      parents.clear();
      textNodes.clear();
      nonVisibleDepth = 0;
      return;
    }
    if (inStrict && depth == strictDepth) {
      if (!strictFound) {
        strictOffset = totalVisChars;
        strictFound = true;
      }
      inStrict = false;
    }
    if (inRelaxed && depth == relaxedDepth) {
      if (!relaxedFound) {
        relaxedOffset = totalVisChars;
        relaxedFound = true;
      }
      inRelaxed = false;
    }
    if (nonVisibleDepth > 0) --nonVisibleDepth;
    pendingTextNode = true;
    if (!textNodes.empty()) textNodes.pop_back();
    if (!segments.empty()) segments.pop_back();
    if (!parents.empty()) parents.pop_back();
  }

  void onBoundary() {
    if (insideBody && nonVisibleDepth == 0) pendingTextNode = true;
  }

  void onChars(const XML_Char* data, const int len) {
    if (!insideBody || nonVisibleDepth > 0 || len <= 0) return;
    const size_t cp = countUtf8Codepoints(data, len);
    if (cp == 0) return;
    if (pendingTextNode) {
      if (!textNodes.empty()) ++textNodes.back();
      pendingTextNode = false;
      if (inStrict && depth - 1 == strictDepth) strictNodeChars = 0;
      if (inRelaxed && depth - 1 == relaxedDepth) relaxedNodeChars = 0;
    }
    const int curTextNode = textNodes.empty() ? 0 : textNodes.back();
    if (inStrict && !strictFound && depth - 1 == strictDepth && curTextNode == target.textNode) {
      if (strictNodeChars + cp >= static_cast<size_t>(target.charOffset)) {
        const size_t delta = static_cast<size_t>(target.charOffset) > strictNodeChars
                                 ? static_cast<size_t>(target.charOffset) - strictNodeChars
                                 : 0;
        strictOffset = totalVisChars + delta;
        strictFound = true;
      }
      strictNodeChars += cp;
    }
    if (inRelaxed && !relaxedFound && depth - 1 == relaxedDepth && curTextNode == target.textNode) {
      if (relaxedNodeChars + cp >= static_cast<size_t>(target.charOffset)) {
        const size_t delta = static_cast<size_t>(target.charOffset) > relaxedNodeChars
                                 ? static_cast<size_t>(target.charOffset) - relaxedNodeChars
                                 : 0;
        relaxedOffset = totalVisChars + delta;
        relaxedFound = true;
      }
      relaxedNodeChars += cp;
    }
    totalVisChars += cp;
  }

  const ParsedXPath& target;
  XML_Parser parser = nullptr;
  bool parseOk = true;
  bool insideBody = false;
  int depth = 0;
  int bodyDepth = -1;
  uint16_t nonVisibleDepth = 0;
  bool pendingTextNode = true;
  size_t totalVisChars = 0;
  std::vector<ParentState> parents;
  std::vector<PathSegment> segments;
  std::vector<int> textNodes;

  bool inStrict = false;
  int strictDepth = -1;
  size_t strictNodeChars = 0;
  size_t strictOffset = 0;
  bool strictFound = false;

  bool inRelaxed = false;
  int relaxedDepth = -1;
  size_t relaxedNodeChars = 0;
  size_t relaxedOffset = 0;
  bool relaxedFound = false;
};

}  // namespace

bool XPathContentResolver::resolve(Epub& epub, const std::string& xpath, ResolvedXPath& out) {
  out = ResolvedXPath{};
  ParsedXPath parsed;
  if (!parseXPath(xpath, parsed)) return false;
  if (parsed.spineIndex < 0 || parsed.spineIndex >= epub.getSpineItemsCount()) return false;
  out.spineIndex = parsed.spineIndex;

  if (parsed.chapterStart) {
    out.visibleTextOffset = 0;
    out.hasVisibleTextOffset = true;
    out.intraSpineProgress = 0.0f;
    return true;
  }

  const std::string href = epub.getSpineItem(parsed.spineIndex).href;
  if (href.empty()) return true;

  ReverseWalk walk(parsed);
  if (walk.run(epub, href) && walk.hasMatch()) {
    out.visibleTextOffset =
        static_cast<uint32_t>(std::min<size_t>(walk.targetOffset(), static_cast<size_t>(UINT32_MAX)));
    out.hasVisibleTextOffset = true;
    out.intraSpineProgress = std::clamp(walk.progress(), 0.0f, 1.0f);
  }
  return true;
}
