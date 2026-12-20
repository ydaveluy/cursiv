#include "cursiv/documentation/DocComment.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "cursiv/text/scalar_at.hpp"
#include "cursiv/text/unicode/UnicodeRanges.hpp"

namespace cursiv {

namespace {

// Not <cctype>: it reads the process locale, and `setlocale` must not change
// what parses.
bool is_space(char c) noexcept {
  return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f' ||
         c == '\v';
}
bool is_alpha(char c) noexcept {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}
bool is_alnum(char c) noexcept { return is_alpha(c) || (c >= '0' && c <= '9'); }

// The end of the tag name at `at`, `at` itself for none: a Unicode letter,
// then letters and numbers.
std::size_t tag_name_end(std::string_view text, std::size_t at) noexcept {
  for (bool first = true;; first = false) {
    std::size_t length = 0;
    const char32_t c = scalarAt(text.data() + at, text.size() - at, length);
    if (length == 0 ||
        !(unicode::within(unicode::kL, std::size(unicode::kL), c) ||
          (!first && unicode::within(unicode::kN, std::size(unicode::kN), c))))
      return at;
    at += length;
  }
}

// Index of the first non-whitespace character at or after `index`, or the line
// length when only whitespace remains.
std::size_t skip_whitespace(std::string_view line, std::size_t index) {
  while (index < line.size() && is_space(line[index])) {
    ++index;
  }
  return index;
}

// Length of `line` once trailing whitespace is removed.
std::size_t last_character(std::string_view line) {
  std::size_t end = line.size();
  while (end > 0 && is_space(line[end - 1])) {
    --end;
  }
  return end;
}

std::string_view trim(std::string_view text) {
  text.remove_prefix(skip_whitespace(text, 0));
  return text.substr(0, last_character(text));
}

// Returns the index after a leading `marker` (preceded by optional whitespace),
// or std::nullopt when the line does not start with it.
std::optional<std::size_t> match_prefix_marker(std::string_view line,
                                               std::string_view marker) {
  if (const auto begin = skip_whitespace(line, 0);
      line.compare(begin, marker.size(), marker) == 0) {
    return begin + marker.size();
  }
  return std::nullopt;
}

// Returns the index at which a trailing `marker` (with surrounding whitespace)
// begins, or std::nullopt when the line does not end with it.
std::optional<std::size_t> match_suffix_marker(std::string_view line,
                                               std::string_view marker) {
  const auto end = last_character(line);
  if (end < marker.size() ||
      line.compare(end - marker.size(), marker.size(), marker) != 0) {
    return std::nullopt;
  }
  return last_character(line.substr(0, end - marker.size()));
}

struct Token {
  enum class Type : std::uint8_t { Text, Tag, InlineTag, Break };
  Type type = Type::Text;
  // A view into the comment, which outlives the parse: only the node a token
  // ends up in copies it.
  std::string_view content;
  DocCommentRange range;
};

DocCommentPosition position(DocCommentPosition base, std::size_t delta) {
  const auto step = static_cast<std::uint32_t>(delta);
  return {base.line, base.character + step, base.offset + step};
}

// The tokens of a line fragment: its text, and for each `{@tag ...}` the
// `@tag` then a Text of its content, empty at the name's end when it has none.
void build_inline_tokens(std::string_view fragment, DocCommentPosition base,
                         std::vector<Token>& tokens) {
  const auto text = [&](std::size_t begin, std::size_t end) {
    tokens.push_back({Token::Type::Text,
                      fragment.substr(begin, end - begin),
                      {position(base, begin), position(base, end)}});
  };
  std::size_t lastIndex = 0;
  std::size_t boundary = 0;
  for (std::size_t pos = 0; pos < fragment.size(); ++pos) {
    if (fragment[pos] != '{' || pos + 1 >= fragment.size() ||
        fragment[pos + 1] != '@') {
      continue;
    }
    const std::size_t nameStart = pos + 1;
    const std::size_t nameEnd = tag_name_end(fragment, nameStart + 1);
    if (nameEnd == nameStart + 1) {
      continue;
    }
    const std::size_t contentStart = skip_whitespace(fragment, nameEnd);
    // A failed opener scanned up to `boundary` without a stop: the next one
    // resumes there, unless its own blanks already ran past it.
    boundary = std::max(boundary, contentStart);
    while (boundary < fragment.size() && fragment[boundary] != '}' &&
           fragment[boundary] != '\n' && fragment[boundary] != '\r') {
      ++boundary;
    }
    if (boundary >= fragment.size() || fragment[boundary] != '}') {
      continue;
    }
    if (pos > lastIndex) {
      text(lastIndex, pos);
    }
    tokens.push_back({Token::Type::InlineTag,
                      fragment.substr(nameStart, nameEnd - nameStart),
                      {position(base, nameStart), position(base, nameEnd)}});
    if (boundary > contentStart) {
      text(contentStart, boundary);
    } else {
      text(nameEnd, nameEnd);
    }
    lastIndex = boundary + 1;
    pos = boundary;
  }
  if (lastIndex < fragment.size()) {
    text(lastIndex, fragment.size());
  }
}

std::vector<Token> tokenize(std::string_view comment, DocCommentPosition base,
                            const DocCommentParseOptions& options) {
  std::vector<Token> tokens;
  for (bool first = true;; first = false) {
    const auto newline = comment.find_first_of("\r\n");
    auto line = comment.substr(0, newline);
    const auto& marker =
        first && !options.start.empty() ? options.start : options.line;
    std::size_t index =
        marker.empty() ? 0 : match_prefix_marker(line, marker).value_or(0);
    if (newline == std::string_view::npos && !options.end.empty()) {
      if (const auto end = match_suffix_marker(line, options.end);
          end.has_value())
        line = line.substr(0, *end);
    }

    line = line.substr(0, last_character(line));
    const auto at = skip_whitespace(line, index);
    if (at >= line.size()) {
      if (!tokens.empty())
        tokens.push_back({Token::Type::Break, {}, {base, base}});
    } else {
      if (line[at] == '@') {
        const auto end = tag_name_end(line, at + 1);
        tokens.push_back({Token::Type::Tag,
                          line.substr(at, end - at),
                          {position(base, at), position(base, end)}});
        index = skip_whitespace(line, end);
      }
      if (index < line.size())
        build_inline_tokens(line.substr(index), position(base, index), tokens);
    }

    if (newline == std::string_view::npos) break;
    const auto next =
        newline + (comment.substr(newline).starts_with("\r\n") ? 2 : 1);
    comment.remove_prefix(next);
    base = {base.line + 1, 0, base.offset + static_cast<std::uint32_t>(next)};
  }
  if (!tokens.empty() && tokens.back().type == Token::Type::Break) {
    tokens.pop_back();
  }
  return tokens;
}

struct ParseContext {
  const std::vector<Token>& tokens;
  std::size_t index = 0;
  DocCommentPosition start;
};

DocCommentNode make_line(std::string text, DocCommentRange range) {
  DocCommentNode node;
  node.kind = DocCommentNode::Kind::Line;
  node.text = std::move(text);
  node.range = range;
  return node;
}

DocCommentNode parse_line(ParseContext& context) {
  const auto& token = context.tokens[context.index++];
  return make_line(std::string(token.content), token.range);
}

DocCommentNode parse_tag(ParseContext& context, bool inlineTag);

DocCommentNode parse_text(ParseContext& context) {
  const auto& firstToken = context.tokens[context.index];
  DocCommentNode paragraph;
  paragraph.kind = DocCommentNode::Kind::Paragraph;
  while (context.index < context.tokens.size()) {
    const auto type = context.tokens[context.index].type;
    if (type == Token::Type::Break || type == Token::Type::Tag) break;
    paragraph.children.push_back(type == Token::Type::InlineTag
                                     ? parse_tag(context, true)
                                     : parse_line(context));
  }
  paragraph.range = {firstToken.range.start,
                     paragraph.children.back().range.end};
  return paragraph;
}

DocCommentNode parse_tag(ParseContext& context, bool inlineTag) {
  const auto& tagToken = context.tokens[context.index++];
  DocCommentNode tag;
  tag.kind = DocCommentNode::Kind::Tag;
  tag.name = tagToken.content.substr(1);  // drop leading '@'
  tag.inlineTag = inlineTag;

  // An inline tag opening the content belongs to the tag too: `@see {@link A}`
  // and `@see x {@link A}` keep their link the same way.
  if (const bool hasContent =
          context.index < context.tokens.size() &&
          (context.tokens[context.index].type == Token::Type::Text ||
           (!inlineTag &&
            context.tokens[context.index].type == Token::Type::InlineTag));
      !hasContent) {
    tag.range = tagToken.range;
    return tag;
  }
  if (inlineTag) {
    auto line = parse_line(context);
    tag.range = {tagToken.range.start, line.range.end};
    tag.children.push_back(std::move(line));
  } else {
    auto text = parse_text(context);
    tag.range = {tagToken.range.start, text.range.end};
    tag.children = std::move(text.children);
  }
  return tag;
}

DocComment parse_comment(ParseContext& context) {
  if (context.tokens.empty()) return {{}, {context.start, context.start}};
  std::vector<DocCommentNode> elements;
  while (context.index < context.tokens.size()) {
    const auto& next = context.tokens[context.index];
    if (next.type == Token::Type::Break) {
      // The tokenizer emits a break only after content.
      auto& last = elements.back();
      last.children.push_back(make_line("", next.range));
      last.range.end = next.range.end;
      ++context.index;
    } else {
      elements.push_back(next.type == Token::Type::Tag
                             ? parse_tag(context, false)
                             : parse_text(context));
    }
  }
  const DocCommentRange range{elements.front().range.start,
                              elements.back().range.end};
  return {std::move(elements), range};
}

// The top-level elements a blank line apart -- a single newline where the text
// so far already ends one -- trimmed as a whole.
template <typename Render>
std::string render_elements(const std::vector<DocCommentNode>& elements,
                            Render&& render) {
  std::string value;
  for (const auto& element : elements) {
    if (!value.empty()) value += value.ends_with('\n') ? "\n" : "\n\n";
    value += render(element);
  }
  return std::string(trim(value));
}

// Concatenates inline children, inserting a newline when the next child starts
// on a later line than the current one.
template <typename Render>
std::string render_inlines(const std::vector<DocCommentNode>& inlines,
                           Render&& render) {
  std::string text;
  for (std::size_t i = 0; i < inlines.size(); ++i) {
    text += render(inlines[i]);
    if (i + 1 < inlines.size() &&
        inlines[i + 1].range.start.line > inlines[i].range.start.line) {
      text += '\n';
    }
  }
  return text;
}

// A URI needs a scheme and cannot start its decoded path with // without
// an authority. Invalid targets remain plain text.
std::string render_link_default(std::string_view target,
                                std::string_view display) {
  const auto colon = target.find(':');
  const bool scheme =
      colon != std::string_view::npos && colon > 0 &&
      (is_alnum(target[0]) || target[0] == '_') &&
      std::ranges::all_of(target.substr(1, colon - 1), [](char c) {
        return is_alnum(c) || c == '_' || c == '+' || c == '.' || c == '-';
      });
  if (!scheme) return std::string(target);
  // The destination escapes `(`, `)` and `\`, so it holds the whole URI.
  const auto link = [&] {
    std::string destination;
    for (const char c : target) {
      if (c == '(' || c == ')' || c == '\\') destination += '\\';
      destination += c;
    }
    return "[" + std::string(display) + "](" + destination + ")";
  };
  std::string_view path = target.substr(colon + 1);
  if (path.starts_with("//")) {
    if (const auto end = path.find_first_of("/?#", 2);
        (end == std::string_view::npos ? path.size() : end) > 2)
      return link();
    path.remove_prefix(2);
  }
  path = path.substr(0, path.find_first_of("?#"));
  const auto slash = [&] {
    if (path.starts_with('/')) {
      path.remove_prefix(1);
      return true;
    }
    if (path.starts_with("%2f") || path.starts_with("%2F")) {
      path.remove_prefix(3);
      return true;
    }
    return false;
  };
  if (slash() && slash()) return std::string(target);
  return link();
}

std::optional<std::string> render_inline_tag(
    std::string_view name, const std::string& content,
    const DocCommentRenderOptions& options) {
  if (name != "link" && name != "linkplain" && name != "linkcode") {
    return std::nullopt;
  }
  std::string target = content;
  std::string display = content;
  // target|display: split on '|' first, then on the first blank; both sides
  // trimmed, and an empty display falls back to the target.
  auto separator = content.find('|');
  if (separator == std::string::npos) {
    separator = content.find_first_of(" \t");
  }
  if (separator != std::string::npos) {
    target = content.substr(0, separator);
    display = content.substr(separator + 1);
  }
  target = std::string(trim(target));
  display = std::string(trim(display));
  if (display.empty()) {
    display = target;
  }
  if (name == "linkcode" ||
      (name == "link" &&
       options.link == DocCommentRenderOptions::LinkStyle::Code)) {
    display = "`" + display + "`";
  }
  if (options.renderLink) {
    if (auto rendered = options.renderLink(target, display)) {
      return rendered;
    }
  }
  return render_link_default(target, display);
}

std::string tag_marker(DocCommentRenderOptions::TagStyle style) {
  using enum DocCommentRenderOptions::TagStyle;
  switch (style) {
    case Italic:
      return "*";
    case Bold:
      return "**";
    case BoldItalic:
      return "***";
    case Plain:
      break;
  }
  return "";
}

[[nodiscard]] auto tags_named(const std::vector<DocCommentNode>& elements,
                              std::string_view name) {
  return elements | std::views::filter([name](const DocCommentNode& element) {
           return element.kind == DocCommentNode::Kind::Tag &&
                  element.name == name;
         });
}

}  // namespace

const DocCommentNode* DocComment::getTag(std::string_view name) const {
  auto tags = tags_named(elements, name);
  return tags.empty() ? nullptr : &tags.front();
}

std::vector<const DocCommentNode*> DocComment::getTags(
    std::string_view name) const {
  std::vector<const DocCommentNode*> tags;
  for (const DocCommentNode& element : tags_named(elements, name))
    tags.push_back(&element);
  return tags;
}

std::string DocCommentNode::toString() const {
  if (kind == Kind::Line) return text;
  std::string content = render_inlines(
      children, [](const DocCommentNode& child) { return child.toString(); });
  if (kind == Kind::Paragraph) return content;
  std::string result = "@" + name;
  if (children.size() == 1) {
    result += " " + content;
  } else if (children.size() > 1) {
    result += "\n" + content;
  }
  return inlineTag ? "{" + result + "}" : result;
}

std::string DocCommentNode::toMarkdown(
    const DocCommentRenderOptions& options) const {
  if (kind == Kind::Line) return text;
  std::string content =
      render_inlines(children, [&options](const DocCommentNode& child) {
        return child.toMarkdown(options);
      });

  if (kind == Kind::Paragraph) return content;
  if (options.renderTag) {
    if (auto rendered = options.renderTag(name, content, inlineTag)) {
      return *rendered;
    }
  }
  if (inlineTag) {
    if (auto rendered = render_inline_tag(name, content, options)) {
      return *rendered;
    }
  }

  const auto marker = tag_marker(options.tag);
  std::string result = marker + "@" + name + marker;
  if (children.size() == 1) {
    result += " — " + content;
  } else if (children.size() > 1) {
    result += "\n" + content;
  }
  return inlineTag ? "{" + result + "}" : result;
}

std::string DocComment::toString() const {
  return render_elements(elements, [](const DocCommentNode& element) {
    return element.toString();
  });
}

std::string DocComment::toMarkdown(
    const DocCommentRenderOptions& options) const {
  return render_elements(elements, [&options](const DocCommentNode& element) {
    return element.toMarkdown(options);
  });
}

bool isDocComment(std::string_view comment,
                  const DocCommentParseOptions& options) {
  const std::size_t lastBreak = comment.find_last_of("\r\n");
  const std::string_view first =
      comment.substr(0, comment.find_first_of("\r\n"));
  const std::string_view last = lastBreak == std::string_view::npos
                                    ? comment
                                    : comment.substr(lastBreak + 1);
  return (options.start.empty() ||
          match_prefix_marker(first, options.start).has_value()) &&
         (options.end.empty() ||
          match_suffix_marker(last, options.end).has_value());
}

DocComment parseDocComment(std::string_view comment, DocCommentPosition start,
                           const DocCommentParseOptions& options) {
  const auto tokens = tokenize(comment, start, options);
  ParseContext context{tokens, 0, start};
  return parse_comment(context);
}

}  // namespace cursiv
