// Copyright (c) 2026 Lucas Holt
// SPDX-License-Identifier: BSD-2-Clause
#pragma once
#include <string>
#include <string_view>
#include <vector>

namespace midnight::chat {
// Offsets are Unicode characters, as used by GtkTextBuffer.
struct TextSpan {
  int begin, end;
  const char* style;
  std::string destination{};
  std::string language{};
};
struct FormattedReply {
  std::string text;
  std::vector<TextSpan> spans;
};
FormattedReply format_reply(std::string_view source);
}
