#include "HtmlToPlainText.h"

#include <Epub/HtmlTokenizer.h>

namespace {

void appendBreak(std::string& output, size_t count = 1) {
  while (!output.empty() && output.back() == ' ') output.pop_back();
  if (output.empty()) return;
  size_t existing = 0;
  while (existing < output.size() && output[output.size() - existing - 1] == '\n') existing++;
  while (existing++ < count) output.push_back('\n');
}

struct PlainTextSink final : HtmlTokenizer::Sink {
  std::string& output;
  explicit PlainTextSink(std::string& out) : output(out) {}

  void onText(const char* s, const size_t len, const bool decoded) override {
    if (decoded || len != 1) {
      output.append(s, len);
      return;
    }
    const char c = s[0];
    if (c == '\r' || c == '\t') {
      if (!output.empty() && output.back() != ' ' && output.back() != '\n') output.push_back(' ');
    } else if (c == '\n') {
      appendBreak(output);
    } else {
      output.push_back(c);
    }
  }

  void onTag(const HtmlTokenizer::Tag& tag) override {
    const std::string_view n = tag.name;
    if (n == "p" || n == "hr" || (n.size() == 2 && n[0] == 'h' && n[1] >= '1' && n[1] <= '6')) {
      appendBreak(output, 2);
    } else if (n == "br" || n == "div" || n == "li" || n == "tr") {
      appendBreak(output);
    }
  }
};

}  // namespace

std::string htmlToPlainText(const std::string& html) {
  std::string output;
  output.reserve(html.size());
  PlainTextSink sink(output);
  HtmlTokenizer tokenizer(sink);
  for (const char c : html) tokenizer.push(c);
  tokenizer.finish();

  while (!output.empty() && (output.back() == ' ' || output.back() == '\n')) output.pop_back();
  return output;
}
