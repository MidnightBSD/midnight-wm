// Copyright (c) 2026 Lucas Holt
// SPDX-License-Identifier: BSD-2-Clause
#include "chat_transcript.hpp"
#include "chat_tools.hpp"
#include <algorithm>

namespace midnight::chat {
namespace {
constexpr std::size_t max_history_spans = 8192;
GtkWidget* detail_panel(const char* title, const std::string& body) {
  auto* expander = gtk_expander_new(title);
  auto* pane = gtk_scrolled_window_new(nullptr, nullptr);
  gtk_widget_set_size_request(pane, 360, 130);
  auto* text = gtk_text_view_new();
  gtk_text_view_set_editable(GTK_TEXT_VIEW(text), FALSE);
  gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(text), GTK_WRAP_WORD_CHAR);
  gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(text)), body.c_str(), -1);
  gtk_container_add(GTK_CONTAINER(pane), text);
  gtk_container_add(GTK_CONTAINER(expander), pane);
  gtk_text_view_set_monospace(GTK_TEXT_VIEW(text), TRUE);
  return expander;
}
GtkWidget* code_header(const std::string& language, std::string_view code) {
  auto* row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
  auto* label = gtk_label_new(language.c_str());
  gtk_style_context_add_class(gtk_widget_get_style_context(label), GTK_STYLE_CLASS_DIM_LABEL);
  gtk_box_pack_start(GTK_BOX(row), label, FALSE, FALSE, 0);
  auto* copy = gtk_button_new_with_label("Copy code");
  gtk_button_set_relief(GTK_BUTTON(copy), GTK_RELIEF_NONE);
  gtk_box_pack_start(GTK_BOX(row), copy, FALSE, FALSE, 0);
  g_object_set_data_full(G_OBJECT(copy), "code", g_strndup(code.data(), code.size()), g_free);
  g_signal_connect(copy, "clicked", G_CALLBACK(+[](GtkButton* button, gpointer) {
    auto* text = static_cast<const char*>(g_object_get_data(G_OBJECT(button), "code"));
    gtk_clipboard_set_text(gtk_widget_get_clipboard(GTK_WIDGET(button), GDK_SELECTION_CLIPBOARD), text, -1);
    gtk_button_set_label(button, "Copied ✓");
    gtk_widget_set_sensitive(GTK_WIDGET(button), FALSE);
    g_timeout_add_full(G_PRIORITY_DEFAULT, 1500, +[](gpointer data) -> gboolean {
      if (gtk_widget_get_parent(GTK_WIDGET(data))) {
        gtk_button_set_label(GTK_BUTTON(data), "Copy code");
        gtk_widget_set_sensitive(GTK_WIDGET(data), TRUE);
      }
      return G_SOURCE_REMOVE;
    }, g_object_ref(button), g_object_unref);
  }), nullptr);
  return row;
}

// A popup can outlive the current transcript. Own its clipboard text.
void copy_item(GtkMenuShell* menu, const char* label, const std::string& text) {
  auto* item = gtk_menu_item_new_with_label(label);
  g_object_set_data_full(G_OBJECT(item), "copy-text", g_strdup(text.c_str()), g_free);
  g_signal_connect(item, "activate", G_CALLBACK(+[](GtkWidget* w, gpointer) {
    auto* text = static_cast<const char*>(g_object_get_data(G_OBJECT(w), "copy-text"));
    gtk_clipboard_set_text(gtk_widget_get_clipboard(w, GDK_SELECTION_CLIPBOARD), text, -1);
  }), nullptr);
  gtk_menu_shell_prepend(menu, item);
  gtk_widget_show(item);
}
}

void Transcript::init(GtkTextView* view) {
  this->view = view;
  buffer = gtk_text_view_get_buffer(view);
  gtk_text_buffer_create_tag(buffer, "timestamp", "scale", 0.87, nullptr);
  gtk_text_buffer_create_tag(buffer, "strong", "weight", PANGO_WEIGHT_BOLD, nullptr);
  gtk_text_buffer_create_tag(buffer, "emphasis", "style", PANGO_STYLE_ITALIC, nullptr);
  gtk_text_buffer_create_tag(buffer, "strike", "strikethrough", TRUE, nullptr);
  gtk_text_buffer_create_tag(buffer, "h1", "scale", 1.5, "weight", PANGO_WEIGHT_BOLD, nullptr);
  gtk_text_buffer_create_tag(buffer, "h2", "scale", 1.3, "weight", PANGO_WEIGHT_BOLD, nullptr);
  gtk_text_buffer_create_tag(buffer, "h3", "scale", 1.12, "weight", PANGO_WEIGHT_BOLD, nullptr);
  gtk_text_buffer_create_tag(buffer, "quote", "left-margin", 26, "style", PANGO_STYLE_ITALIC, nullptr);
  gtk_text_buffer_create_tag(buffer, "link", "underline", PANGO_UNDERLINE_SINGLE, nullptr);
  GdkRGBA shade{0.45, 0.5, 0.6, 0.17};
  gtk_text_buffer_create_tag(buffer, "inline-code", "family", "monospace", "background-rgba", &shade, nullptr);
  gtk_text_buffer_create_tag(buffer, "code", "family", "monospace", "left-margin", 24,
      "paragraph-background-rgba", &shade, "pixels-above-lines", 2, "pixels-below-lines", 2, nullptr);
  GdkRGBA foreground{};
  gtk_style_context_get_color(gtk_widget_get_style_context(GTK_WIDGET(view)), GTK_STATE_FLAG_NORMAL, &foreground);
  const bool dark = foreground.red + foreground.green + foreground.blue > 1.5;
  gtk_text_buffer_create_tag(buffer, "syntax-keyword", "foreground", dark ? "#c5abff" : "#60359c",
      "weight", PANGO_WEIGHT_BOLD, nullptr);
  gtk_text_buffer_create_tag(buffer, "syntax-string", "foreground", dark ? "#91ddb6" : "#146043", nullptr);
  gtk_text_buffer_create_tag(buffer, "syntax-number", "foreground", dark ? "#ffbf8f" : "#913c09", nullptr);
  gtk_text_buffer_create_tag(buffer, "syntax-comment", "foreground", dark ? "#acbfd2" : "#495a69",
      "style", PANGO_STYLE_ITALIC, nullptr);
  gtk_text_buffer_create_tag(buffer, "table", "family", "monospace", nullptr);
  gtk_text_buffer_create_tag(buffer, "tool", "family", "monospace", "scale", 0.92,
      "paragraph-background-rgba", &shade, nullptr);
}

void Transcript::apply(TextSpan span, int base) {
  span.begin += base;
  span.end += base;
  GtkTextIter first, last;
  gtk_text_buffer_get_iter_at_offset(buffer, &first, span.begin);
  gtk_text_buffer_get_iter_at_offset(buffer, &last, span.end);
  gtk_text_buffer_apply_tag_by_name(buffer, span.style, &first, &last);
  if (!span.destination.empty() || std::string_view(span.style) == "code" ||
      std::string_view(span.style) == "inline-code")
    actions.push_back(std::move(span));
}

void Transcript::render(const Thread* thread, bool formatted, const Controls& controls) {
  struct InlineWidget { int offset; GtkWidget* widget; bool header; };
  std::vector<InlineWidget> widgets;
  std::size_t headers = 0;
  markdown = formatted;
  messages.clear();
  history_links.clear();
  actions.clear();
  std::string text;
  std::vector<TextSpan> styles;
  int pos = 0;
  const auto append = [&](std::string_view value) {
    if (value.empty()) return;
    text.append(value);
    pos += g_utf8_strlen(value.data(), value.size());
  };
  if (thread) {
    if (thread->temporary) append("Temporary chat • No local transcript. Servers may retain requests.\n\n");
    if (thread->compacted) append(thread->summary_model.empty() ? "[Earlier context summarized or reset; full transcript retained below.]\n\n"
        : "[Earlier context summarized by " + thread->summary_model + "; full transcript retained below.]\n\n");
    if (thread->messages.empty()) append("Start a conversation below. Choose your server and model in Settings.\n");
    // Prioritize recent replies and bound GTK work on very long histories.
    std::size_t first = thread->messages.size(), bytes = 0;
    while (first && thread->messages.size() - first < 256) {
      bytes += thread->messages[first - 1].text.size();
      if (bytes > 1024 * 1024) break;
      --first;
    }
    for (std::size_t i = 0; i < thread->messages.size(); ++i) {
      const auto& m = thread->messages[i];
      for (const auto& tool : m.tools) {
        if (workspace_tool(tool.name) && thread->messages.size() - i <= 32 && widgets.size() < 64) {
          widgets.push_back({pos, detail_panel(tool.name.c_str(), tool.arguments + "\n" + tool.result), true});
          continue;
        }
        const int begin = pos;
        append("Tool: "); append(tool.name); append("\nArguments: "); append(tool.arguments);
        append("\n"); append(tool.result);
        if (i >= first && styles.size() < max_history_spans) styles.push_back({begin, pos, "tool"});
        append("\n\n");
      }
      const bool assistant = m.role == "assistant";
      const int begin = pos;
      append(assistant ? "Assistant" : "You");
      if (i >= first && styles.size() < max_history_spans) styles.push_back({begin, pos, "strong"});
      if (m.timestamp) {
        if (auto* time = g_date_time_new_from_unix_local(m.timestamp)) {
          auto* stamp = g_date_time_format(time, "  %Y-%m-%d %H:%M");
          const int start = pos;
          append(stamp);
          if (i >= first && styles.size() < max_history_spans) styles.push_back({start, pos, "timestamp"});
          g_free(stamp);
          g_date_time_unref(time);
        }
      }
      append("\n");
      if (assistant && !m.reasoning.empty() && thread->messages.size() - i <= reasoning_window) {
        auto* expander = detail_panel("Model reasoning", m.reasoning);
        widgets.push_back({pos, expander, true});
      }
      if (assistant && markdown && i >= first && styles.size() < max_history_spans) {
        auto reply = format_reply(m.text);
        for (auto& span : reply.spans) {
          if (styles.size() >= max_history_spans) break;
          if (!span.language.empty() && headers < 128 && thread->messages.size() - i <= 128) {
            const char* code = g_utf8_offset_to_pointer(reply.text.c_str(), span.begin);
            const char* end = g_utf8_offset_to_pointer(code, span.end - span.begin);
            widgets.push_back({pos + span.begin, code_header(span.language, {code, static_cast<std::size_t>(end - code)}), true});
            ++headers;
          }
          span.begin += pos;
          span.end += pos;
          styles.push_back(std::move(span));
        }
        append(reply.text);
      } else append(m.text);
      messages.push_back({begin, pos, i});
      if (controls && thread->messages.size() - i <= 128) {
        if (auto* row = controls(i)) widgets.push_back({pos + 1, row, false});
      }
      // Keep older alternatives accessible without thousands of GTK widgets.
      if (controls && thread->messages.size() - i > 128 && thread->versions.contains(i)) {
        append("\n");
        const int start = pos;
        append("[View versions]");
        history_links.push_back({start, pos, i});
        if (styles.size() < max_history_spans / 4) styles.push_back({start, pos, "link"});
      }
      append("\n\n");
    }
  }
  gtk_text_buffer_set_text(buffer, text.c_str(), text.size());
  // Child anchors occupy a Unicode character in GTK, but do not appear
  // in copied text. Translate original offsets once for all tags and actions.
  std::vector<int> inserted;
  for (const auto& item : widgets) {
    GtkTextIter at;
    gtk_text_buffer_get_iter_at_offset(buffer, &at, item.offset + inserted.size());
    auto* anchor = gtk_text_buffer_create_child_anchor(buffer, &at);
    inserted.push_back(item.offset);
    if (item.header) {
      gtk_text_buffer_insert(buffer, &at, "\n", 1);
      inserted.push_back(item.offset);
    }
    // GTK can position offscreen anchors before measuring their children.
    // Give the row a real allocation before the first scroll.
    gtk_widget_show_all(item.widget);
    GtkRequisition size;
    gtk_widget_get_preferred_size(item.widget, nullptr, &size);
    GtkAllocation allocation{0, 0, size.width, size.height};
    gtk_widget_size_allocate(item.widget, &allocation);
    gtk_text_view_add_child_at_anchor(view, item.widget, anchor);
  }
  const auto adjust = [&](int& begin, int& end) {
    begin += std::upper_bound(inserted.begin(), inserted.end(), begin) - inserted.begin();
    end += std::lower_bound(inserted.begin(), inserted.end(), end) - inserted.begin();
  };
  for (auto& link : history_links) adjust(link.begin, link.end);
  for (auto& message : messages) adjust(message.begin, message.end);
  for (auto& span : styles) {
    adjust(span.begin, span.end);
    apply(std::move(span), 0);
  }
  history_actions = actions.size();
  preview_start = gtk_text_buffer_get_char_count(buffer);
  next_update = 0;
  pending_format = false;
}

void Transcript::clear_preview() {
  // Discard every action from the previous preview before reusing its offsets.
  actions.resize(history_actions);
  GtkTextIter first, end;
  gtk_text_buffer_get_iter_at_offset(buffer, &first, preview_start);
  gtk_text_buffer_get_end_iter(buffer, &end);
  gtk_text_buffer_delete(buffer, &first, &end);
  next_update = 0;
  pending_format = false;
}

void Transcript::update_preview(const std::string& source, std::string_view delta) {
  if (source.empty()) return;
  const bool initial = source.size() == delta.size();
  const auto now = g_get_monotonic_time();
  // Reparse only the provisional tail. Between passes, append new text
  // immediately. Final rendering always uses the original response.
  if (!delta.empty()) pending_format = true;
  const bool format = markdown && source.size() <= 32768 && pending_format &&
      now >= next_update && !gtk_text_buffer_get_has_selection(buffer);
  if (!format && delta.empty()) return;
  if (format && !initial) clear_preview();
  GtkTextIter end;
  gtk_text_buffer_get_end_iter(buffer, &end);
  constexpr std::string_view label = "Assistant\n";
  if (initial || format) gtk_text_buffer_insert(buffer, &end, label.data(), label.size());
  if (!format) {
    gtk_text_buffer_insert(buffer, &end, delta.data(), delta.size());
    return;
  }
  next_update = now + 200000;
  pending_format = false;
  auto reply = format_reply(source);
  // CommonMark trims trailing spaces. Preserve the boundary before
  // appending the next fragment, even if it arrives before the next pass.
  const auto last = source.find_last_not_of(" \t\r\n");
  if (last != std::string::npos) {
    const auto suffix = std::string_view(source).substr(last + 1);
    if (!reply.text.ends_with(suffix)) reply.text += suffix;
  }
  gtk_text_buffer_insert(buffer, &end, reply.text.data(), reply.text.size());
  for (auto& span : reply.spans) apply(std::move(span), preview_start + label.size());
}

std::size_t Transcript::message_at(int offset) const {
  for (const auto& range : messages)
    if (range.begin <= offset && offset < range.end) return range.index;
  return messages.size();
}

// Use the selected transcript only. Internal summaries, alternative replies
// and raw tool traces can contain data the user did not intend to share.
std::string export_transcript(const Thread& thread, bool markdown) {
  std::string result = (markdown ? "# " : "") + thread.title + "\n";
  for (const auto& message : thread.messages) {
    const bool assistant = message.role == "assistant";
    result += markdown ? "\n## " : "\n";
    result += assistant ? "Assistant\n\n" : "You\n\n";
    if (assistant && !markdown) result += format_reply(message.text).text;
    else if (!assistant && markdown) {
      result += "    ";
      for (char c : message.text) {
        result += c;
        if (c == '\n') result += "    ";
      }
    } else result += message.text;
    result += '\n';
  }
  return result;
}

std::size_t Transcript::version_at(int offset) const {
  for (const auto& link : history_links)
    if (link.begin <= offset && offset < link.end) return link.index;
  return 0; // Assistant indices are always odd.
}

std::string Transcript::link(int offset) const {
  for (const auto& span : actions)
    if (span.begin <= offset && offset < span.end && !span.destination.empty()) return span.destination;
  return {};
}

void Transcript::populate(GtkMenuShell* menu, const Thread& thread, int offset) const {
  if (offset >= preview_start) {
    if (const auto url = link(offset); !url.empty()) copy_item(menu, "Copy link address", url);
    return;
  }
  const auto index = message_at(offset);
  if (index < thread.messages.size() && thread.messages[index].role == "assistant") {
    const auto& text = thread.messages[index].text;
    copy_item(menu, "Copy Markdown", text);
    copy_item(menu, "Copy response", markdown ? format_reply(text).text : text);
    for (const auto& span : actions) {
      if (offset < span.begin || offset >= span.end) continue;
      if (!span.destination.empty()) copy_item(menu, "Copy link address", span.destination);
      else {
        GtkTextIter start, end;
        gtk_text_buffer_get_iter_at_offset(buffer, &start, span.begin);
        gtk_text_buffer_get_iter_at_offset(buffer, &end, span.end);
        auto* code = gtk_text_buffer_get_text(buffer, &start, &end, FALSE);
        copy_item(menu, "Copy code", code);
        g_free(code);
      }
    }
  }
}
}
