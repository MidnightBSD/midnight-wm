// Copyright (c) 2026 Lucas Holt
// SPDX-License-Identifier: BSD-2-Clause
#include "chat_markdown.hpp"
#include "display_text.hpp"
#include <cmark.h>
#include <glib.h>
#include <algorithm>
#include <memory>

namespace midnight::chat {
namespace {
using View = std::string_view;
bool web_link(const std::string& url) {
  if (url.size() > 2048 || (g_ascii_strncasecmp(url.c_str(), "https://", 8) &&
      g_ascii_strncasecmp(url.c_str(), "http://", 7)) ||
      url.find_first_of(" \\") != std::string::npos || sanitize_display_text(url) != url) return false;
  auto* uri = g_uri_parse(url.c_str(), G_URI_FLAGS_NONE, nullptr);
  if (!uri) return false;
  const bool valid = g_uri_get_host(uri) && *g_uri_get_host(uri) && !g_uri_get_userinfo(uri);
  g_uri_unref(uri);
  return valid;
}

View trim(View s) {
  while (!s.empty() && g_ascii_isspace(s.front())) s.remove_prefix(1);
  while (!s.empty() && g_ascii_isspace(s.back())) s.remove_suffix(1);
  return s;
}
using Row = std::vector<View>;
Row cells(View line) {
  line = trim(line);
  if (line.starts_with('|')) line.remove_prefix(1);
  if (line.ends_with('|')) line.remove_suffix(1);
  Row row;
  while (true) {
    const auto split = line.find('|');
    row.push_back(trim(line.substr(0, split)));
    if (split == View::npos || row.size() > 16) break;
    line.remove_prefix(split + 1);
  }
  return row;
}
int columns(View s) {
  int count = 0;
  for (auto* p = s.data(); p < s.data() + s.size(); p = g_utf8_next_char(p)) {
    const auto c = g_utf8_get_char(p);
    if (!g_unichar_iszerowidth(c)) count += g_unichar_iswide(c) ? 2 : 1;
  }
  return count;
}

// Highlight a bounded number of tokens in the existing text. Never parse
// code as markup or pass a language supplied by a model to an external tool.
void highlight(FormattedReply& out, View code, int start, std::string lang) {
  std::transform(lang.begin(), lang.end(), lang.begin(), [](char c) { return g_ascii_tolower(c); });
  const auto one_of = [](View word, View words) {
    if (word.size() > 32) return false;
    return words.contains(" " + std::string(word) + " ");
  };
  const bool shell = one_of(lang, " sh shell bash zsh ksh console ");
  const bool python = one_of(lang, " python py python3 ");
  const bool sql = lang == "sql";
  const bool json = lang == "json";
  const bool c_style = one_of(lang, " c cpp c++ c# cs csharp java js javascript ts typescript go rust rs swift php kotlin ");
  if (!shell && !python && !sql && !json && !c_style) return;
  std::size_t i = 0;
  while (i < code.size() && out.spans.size() < 1536) {
    const auto begin = i;
    const char c = code[i++];
    const auto next = [&] { return i < code.size() ? code[i] : '\0'; };
    const char* style = nullptr;
    if (((shell || python) && c == '#') || (sql && c == '-' && next() == '-') ||
        (c_style && c == '/' && next() == '/')) {
      while (i < code.size() && next() != '\n') ++i;
      style = "syntax-comment";
    } else if ((c_style || sql) && c == '/' && next() == '*') {
      const auto end = code.find("*/", i + 1);
      i = end == View::npos ? code.size() : end + 2;
      style = "syntax-comment";
    } else if (c == '"' || (!json && (c == '\'' || c == '\x60'))) {
      while (i < code.size() && next() != '\n') {
        const auto ch = code[i++];
        if (ch == c) break;
        if (ch == '\\' && i < code.size()) ++i;
      }
      style = "syntax-string";
    } else if (g_ascii_isdigit(c)) {
      while (g_ascii_isalnum(next()) || next() == '.' || next() == '_') ++i;
      style = "syntax-number";
    } else if (g_ascii_isalpha(c) || c == '_') {
      while (g_ascii_isalnum(next()) || next() == '_') ++i;
      const auto word = code.substr(begin, i - begin);
      if (sql && word.size() <= 32) {
        std::string lower(word);
        std::transform(lower.begin(), lower.end(), lower.begin(), [](char ch) { return g_ascii_tolower(ch); });
        if (one_of(lower, " select insert update delete from where into values as order by group join on and or not set limit create table null ")) style = "syntax-keyword";
      } else if (one_of(word, " true false null ") ||
          (shell && one_of(word, " echo cd printf export local then elif fi do done case esac in function exit ")) ||
          (python && one_of(word, " def import from in as with elif except finally pass yield print True False None and or not is lambda ")) ||
          (c_style && one_of(word, " auto bool char const double enum float fn function int let long new public private static struct switch case typedef unsigned var void include namespace using package string std pub mut impl interface type ")) ||
          (!json && one_of(word, " if else for while return break continue try catch throw class async await ")))
        style = "syntax-keyword";
    } else if (static_cast<unsigned char>(c) >= 128) {
      i = g_utf8_next_char(code.data() + begin) - code.data();
    }
    const int end = start + g_utf8_strlen(code.data() + begin, i - begin);
    if (style) out.spans.push_back({start, end, style});
    start = end;
  }
}

struct Renderer {
  FormattedReply out;
  int offset{};
  std::vector<View> lines;
  std::size_t nodes{};
  bool overflow{};

  void add(View text) {
    if (text.empty() || overflow) return;
    if (out.text.size() + text.size() > 256 * 1024) { overflow = true; return; }
    out.text.append(text);
    offset += g_utf8_strlen(text.data(), text.size());
  }
  void span(int begin, const char* style, std::string target = {}) {
    if (offset > begin) out.spans.push_back({begin, offset, style, std::move(target)});
    if (out.spans.size() > 2048) overflow = true;
  }
  void text(cmark_node* node) {
    const View value = cmark_node_get_literal(node);
    if (!value.contains("~~")) { add(value); return; }
    // cmark has already decoded escapes and entities. Match each tilde to
    // its source before pairing delimiters. Keep ambiguous runs literal.
    const int line = cmark_node_get_start_line(node) - 1;
    const int column = cmark_node_get_start_column(node) - 1;
    const int end = cmark_node_get_end_column(node);
    if (line < 0 || line >= static_cast<int>(lines.size()) || column < 0 ||
        end <= column || end > static_cast<int>(lines[line].size())) { add(value); return; }
    const View raw = lines[line].substr(column, end - column);
    std::string markers(value);
    std::size_t next = 0;
    for (std::size_t i = 0; i < raw.size(); ++i) {
      if (raw[i] != '~') continue;
      const auto at = value.find('~', next);
      if (at == View::npos) { add(value); return; }
      std::size_t before = i;
      while (before && raw[before - 1] == '\\') --before;
      if ((i - before) % 2) markers[at] = ' ';
      next = at + 1;
    }
    if (value.find('~', next) != View::npos) { add(value); return; }
    std::size_t pos = 0;
    while (!overflow) {
      const auto opening = markers.find("~~", pos);
      if (opening == View::npos) break;
      const auto closing = markers.find("~~", opening + 2);
      if (closing == View::npos) break;
      if (closing == opening + 2) add(value.substr(pos, closing + 2 - pos));
      else {
        add(value.substr(pos, opening - pos));
        const int begin = offset;
        add(value.substr(opening + 2, closing - opening - 2));
        span(begin, "strike");
      }
      pos = closing + 2;
    }
    add(value.substr(pos));
  }
  // Recognize rectangular pipe tables only in ordinary paragraphs. Keep
  // cell contents literal, including any HTML, and bound padding growth.
  bool table(cmark_node* node) {
    const int first = cmark_node_get_start_line(node) - 1, last = cmark_node_get_end_line(node);
    if (first < 0 || last > static_cast<int>(lines.size()) || last - first < 2 ||
        last - first > 128 || !lines[first].contains('|')) return false;
    const auto divider = cells(lines[first + 1]);
    if (divider.size() < 2 || divider.size() > 16) return false;
    for (auto cell : divider) {
      if (cell.starts_with(':')) cell.remove_prefix(1);
      if (cell.ends_with(':')) cell.remove_suffix(1);
      if (cell.empty() || cell.find_first_not_of('-') != View::npos) return false;
    }
    std::vector<Row> rows;
    std::vector<int> widths(divider.size());
    for (int i = first; i < last; ++i) {
      if (i == first + 1) continue;
      if (lines[i].contains("\\|") || lines[i].contains('\t')) return false;
      const auto& row = rows.emplace_back(cells(lines[i]));
      if (row.size() != widths.size()) return false;
      for (std::size_t j = 0; j < row.size(); ++j) {
        widths[j] = std::max(widths[j], columns(row[j]));
        if (widths[j] > 80) return false;
      }
    }
    const int begin = offset;
    for (const auto& row : rows) {
      if (&row != &rows.front()) add("\n");
      for (std::size_t j = 0; j < row.size(); ++j) {
        if (j) add(" │ ");
        add(row[j]);
        if (j + 1 < row.size()) add(std::string(widths[j] - columns(row[j]), ' '));
      }
      if (&row == &rows.front()) span(begin, "strong");
    }
    span(begin, "table");
    return true;
  }
  void render(cmark_node* node, unsigned depth = 0) {
    if (overflow || depth > 32 || ++nodes > 8192) { overflow = true; return; }
    const int begin = offset;
    const auto type = cmark_node_get_type(node);
    const auto children = [&](View separator = {}) {
      for (auto* child = cmark_node_first_child(node); child && !overflow; child = cmark_node_next(child)) {
        if (cmark_node_previous(child)) add(separator);
        render(child, depth + 1);
      }
    };
    switch (type) {
      case CMARK_NODE_DOCUMENT: children("\n\n"); break;
      case CMARK_NODE_PARAGRAPH:
        if (depth != 1 || !table(node)) children();
        break;
      case CMARK_NODE_HEADING:
        children();
        span(begin, cmark_node_get_heading_level(node) == 1 ? "h1" :
            cmark_node_get_heading_level(node) == 2 ? "h2" : "h3");
        break;
      case CMARK_NODE_EMPH: children(); span(begin, "emphasis"); break;
      case CMARK_NODE_STRONG: children(); span(begin, "strong"); break;
      case CMARK_NODE_TEXT: text(node); break;
      case CMARK_NODE_SOFTBREAK: case CMARK_NODE_LINEBREAK: add("\n"); break;
      case CMARK_NODE_THEMATIC_BREAK: add("────────────────────────"); break;
      case CMARK_NODE_BLOCK_QUOTE: add("▎ "); children("\n"); span(begin, "quote"); break;
      case CMARK_NODE_LIST: {
        int number = cmark_node_get_list_start(node);
        const bool ordered = cmark_node_get_list_type(node) == CMARK_ORDERED_LIST;
        for (auto* item = cmark_node_first_child(node); item && !overflow; item = cmark_node_next(item)) {
          if (cmark_node_previous(item)) add("\n");
          for (auto* p = cmark_node_parent(node); p; p = cmark_node_parent(p))
            if (cmark_node_get_type(p) == CMARK_NODE_LIST) add("    ");
          add(ordered ? std::to_string(number++) + ". " : "• ");
          render(item, depth + 1);
        }
        break;
      }
      case CMARK_NODE_ITEM: children("\n"); break;
      case CMARK_NODE_CODE: add(cmark_node_get_literal(node)); span(begin, "inline-code"); break;
      case CMARK_NODE_CODE_BLOCK: case CMARK_NODE_HTML_BLOCK: {
        View value = cmark_node_get_literal(node);
        if (value.ends_with('\n')) value.remove_suffix(1);
        add(value);
        span(begin, "code");
        if (offset > begin && type == CMARK_NODE_CODE_BLOCK) {
          const auto* info = cmark_node_get_fence_info(node);
          const View hint = info ? trim(info) : View{};
          const auto language = hint.substr(0, hint.find_first_of(" \t"));
          const bool valid = !language.empty() && language.size() <= 24 &&
              std::all_of(language.begin(), language.end(), [](unsigned char c) {
                return g_ascii_isalnum(c) || c == '-' || c == '+' || c == '#' || c == '_' || c == '.';
              });
          out.spans.back().language = valid ? std::string(language) : "Code";
          if (valid) highlight(out, value, begin, out.spans.back().language);
        }
        break;
      }
      case CMARK_NODE_HTML_INLINE: add(cmark_node_get_literal(node)); break;
      case CMARK_NODE_IMAGE: add("[Image: "); children(); add("]"); break;
      case CMARK_NODE_LINK: {
        const auto start = out.text.size();
        children();
        const std::string url = cmark_node_get_url(node);
        if (View(out.text).substr(start) != url) {
          add(" ("); add(sanitize_display_text(url)); add(")");
        }
        if (web_link(url)) span(begin, "link", url);
        break;
      }
      default: children(); break;
    }
  }
};
}
FormattedReply format_reply(View source) {
  // Fall back to the original text for unusually large or complex replies.
  if (source.empty() || source.size() > 65536 || !g_utf8_validate(source.data(), source.size(), nullptr))
    return {std::string(source), {}};
  Renderer renderer;
  for (View rest = source; !rest.empty();) {
    const auto end = rest.find('\n');
    renderer.lines.push_back(rest.substr(0, end));
    if (renderer.lines.size() > 4096) return {std::string(source), {}};
    if (end == View::npos) break;
    rest.remove_prefix(end + 1);
  }
  std::unique_ptr<cmark_node, decltype(&cmark_node_free)> doc(
      cmark_parse_document(source.data(), source.size(), CMARK_OPT_VALIDATE_UTF8), cmark_node_free);
  if (!doc) return {std::string(source), {}};
  renderer.render(doc.get());
  if (renderer.overflow || renderer.out.text.empty()) return {std::string(source), {}};
  return std::move(renderer.out);
}
}
