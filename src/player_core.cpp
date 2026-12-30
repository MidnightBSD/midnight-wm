// Copyright (c) 2026 Lucas Holt
// SPDX-License-Identifier: BSD-2-Clause
#include "player_core.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <format>
#include <string_view>

namespace midnight {
namespace {

std::string lowercase_extension(const std::filesystem::path& path) {
  auto ext = path.extension().string();
  for (auto& ch : ext) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
  return ext;
}

constexpr std::array<std::string_view, 14> kAudioExtensions{
    ".mp3", ".flac", ".ogg", ".oga", ".opus", ".wav", ".m4a",
    ".aac", ".wma", ".aiff", ".aif", ".wv", ".ape", ".mka",
};

constexpr std::array<std::string_view, 13> kVideoExtensions{
    ".mp4", ".mkv", ".webm", ".avi", ".mov", ".m4v", ".mpg",
    ".mpeg", ".ogv", ".ts", ".flv", ".wmv", ".3gp",
};

}  // namespace

MediaKind detect_media_kind(const std::filesystem::path& path) {
  const auto ext = lowercase_extension(path);
  if (std::ranges::find(kAudioExtensions, ext) != kAudioExtensions.end()) return MediaKind::audio;
  if (std::ranges::find(kVideoExtensions, ext) != kVideoExtensions.end()) return MediaKind::video;
  return MediaKind::unknown;
}

bool is_supported_media_file(const std::filesystem::path& path) {
  return detect_media_kind(path) != MediaKind::unknown;
}

std::vector<std::filesystem::path> collect_media_files(
    const std::filesystem::path& path, std::size_t max_entries) {
  std::vector<std::filesystem::path> out;
  std::error_code ec;
  if (std::filesystem::is_regular_file(path, ec)) {
    out.push_back(path);
    return out;
  }
  if (!std::filesystem::is_directory(path, ec)) return out;
  for (const auto& entry : std::filesystem::directory_iterator(path, ec)) {
    if (ec || out.size() >= max_entries) break;
    if (!entry.is_regular_file(ec)) continue;
    if (is_supported_media_file(entry.path())) out.push_back(entry.path());
  }
  std::ranges::sort(out);
  return out;
}

std::string format_media_time(std::int64_t seconds) {
  if (seconds < 0) seconds = 0;
  const auto hours = seconds / 3600;
  const auto mins = (seconds % 3600) / 60;
  const auto secs = seconds % 60;
  if (hours > 0) return std::format("{}:{:02}:{:02}", hours, mins, secs);
  return std::format("{:02}:{:02}", mins, secs);
}

double clamp_volume(double volume) {
  return std::clamp(volume, 0.0, 1.0);
}

void Playlist::clear() {
  items.clear();
  current.reset();
}

std::optional<std::size_t> Playlist::add_items(const std::vector<std::filesystem::path>& paths) {
  if (paths.empty()) return std::nullopt;
  const auto first_added = items.size();
  for (const auto& p : paths) items.push_back(p);
  if (!current) current = first_added;
  return first_added;
}

bool Playlist::select(std::size_t index) {
  if (index >= items.size()) return false;
  current = index;
  return true;
}

bool Playlist::next(bool wrap) {
  if (items.empty()) return false;
  if (!current) {
    current = 0;
    return true;
  }
  if (*current + 1 < items.size()) {
    ++(*current);
    return true;
  }
  if (wrap) {
    current = 0;
    return true;
  }
  return false;
}

bool Playlist::previous(bool wrap) {
  if (items.empty()) return false;
  if (!current) {
    current = 0;
    return true;
  }
  if (*current > 0) {
    --(*current);
    return true;
  }
  if (wrap) {
    current = items.size() - 1;
    return true;
  }
  return false;
}

std::optional<std::filesystem::path> Playlist::current_path() const {
  if (!current || *current >= items.size()) return std::nullopt;
  return items[*current];
}

}  // namespace midnight
