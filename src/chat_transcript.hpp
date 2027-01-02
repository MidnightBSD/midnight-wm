// Copyright (c) 2026 Lucas Holt
// SPDX-License-Identifier: BSD-2-Clause
#pragma once
#include "chat_core.hpp"
#include "chat_markdown.hpp"
#include <gtk/gtk.h>

namespace midnight::chat {
std::string export_transcript(const Thread& thread, bool markdown);
class Transcript {
  struct MessageRange { int begin, end; std::size_t index; };
  std::vector<MessageRange> messages, history_links;
  std::vector<TextSpan> actions;
  GtkTextView* view{};
  GtkTextBuffer* buffer{};
  int preview_start{};
  std::size_t history_actions{};
  gint64 next_update{};
  bool markdown{true}, pending_format{};
  void apply(TextSpan span, int base);
public:
  void init(GtkTextView* view);
  using Controls = std::function<GtkWidget*(std::size_t)>;
  void render(const Thread* thread, bool formatted, const Controls& controls = {});
  void clear_preview();
  void update_preview(const std::string& source, std::string_view delta);
  std::size_t message_at(int offset) const;
  std::size_t version_at(int offset) const;
  std::string link(int offset) const;
  void populate(GtkMenuShell* menu, const Thread& thread, int offset) const;
};
}
