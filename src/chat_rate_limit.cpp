// Copyright (c) 2026 Lucas Holt
// SPDX-License-Identifier: BSD-2-Clause
#include "chat_rate_limit.hpp"
#include <algorithm>
#include <charconv>
#include <chrono>
#include <map>
#include <mutex>
#include <string_view>

namespace midnight::chat {
namespace {
using Clock = std::chrono::steady_clock;
std::mutex mutex;
std::map<std::string, Clock::time_point> deadlines;

std::chrono::seconds delay(const char* header) {
  using namespace std::chrono;
  if (!header) return seconds(60);
  std::string_view text(header);
  long long value = 0;
  const auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), value);
  if (ec != std::errc{} || end != text.data() + text.size() || value < 0) {
    auto* date = soup_date_time_new_from_http_string(header);
    if (!date) return seconds(60);
    value = g_date_time_to_unix(date) - g_get_real_time() / G_USEC_PER_SEC;
    g_date_time_unref(date);
  }
  return seconds(std::clamp(value, 1LL, 86400LL));
}
[[noreturn]] void limited(Clock::duration remaining) {
  throw RateLimited("HTTP 429 rate limit. Try again in " +
      std::to_string(std::chrono::ceil<std::chrono::seconds>(remaining).count()) + " seconds.");
}
}
void check_rate_limit(const std::string& service) {
  std::lock_guard lock(mutex);
  const auto now = Clock::now();
  std::erase_if(deadlines, [now](const auto& item) { return item.second <= now; });
  if (const auto it = deadlines.find(service); it != deadlines.end()) limited(it->second - now);
}
void check_response_limit(const std::string& service, SoupMessage* message) {
  if (soup_message_get_status(message) != 429) return;
  const auto wait = delay(soup_message_headers_get_one(soup_message_get_response_headers(message), "Retry-After"));
  std::lock_guard lock(mutex);
  if (deadlines.size() >= 128 && !deadlines.contains(service))
    deadlines.erase(std::min_element(deadlines.begin(), deadlines.end(),
        [](const auto& a, const auto& b) { return a.second < b.second; }));
  auto& until = deadlines[service];
  const auto now = Clock::now();
  until = std::max(until, now + wait);
  limited(until - now);
}
}
