// Copyright (c) 2026 Lucas Holt
// SPDX-License-Identifier: BSD-2-Clause
#include "chat_transcript.hpp"
#include <algorithm>

namespace midnight::chat {
namespace {
constexpr std::size_t max_history_spans = 8192;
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
  buffer = gtk_text_view_get_buffer(view);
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

void Transcript::render(const Thread* thread, bool formatted) {
  markdown = formatted;
  replies.clear();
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
        const int begin = pos;
        append("Tool: "); append(tool.name); append("\nArguments: "); append(tool.arguments);
        append("\n"); append(tool.result);
        if (i >= first && styles.size() < max_history_spans) styles.push_back({begin, pos, "tool"});
        append("\n\n");
      }
      const bool assistant = m.role == "assistant";
      const int begin = pos;
      append(assistant ? "Assistant\n" : "You\n");
      if (i >= first && styles.size() < max_history_spans) styles.push_back({begin, pos - 1, "strong"});
      if (assistant && markdown && i >= first && styles.size() < max_history_spans) {
        auto reply = format_reply(m.text);
        for (auto& span : reply.spans) {
          if (styles.size() >= max_history_spans) break;
          span.begin += pos;
          span.end += pos;
          styles.push_back(std::move(span));
        }
        append(reply.text);
      } else append(m.text);
      if (assistant) replies.push_back({begin, pos, i});
      append("\n\n");
    }
  }
  gtk_text_buffer_set_text(buffer, text.c_str(), text.size());
  for (auto& span : styles) apply(std::move(span), 0);
  history_actions = actions.size();
  preview_start = pos;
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
  for (const auto& reply : replies) {
    if (offset < reply.begin || offset >= reply.end || reply.index >= thread.messages.size()) continue;
    copy_item(menu, "Copy Markdown", thread.messages[reply.index].text);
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
    break;
  }
}
}
