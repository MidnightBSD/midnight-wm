// Copyright (c) 2026 Lucas Holt
// SPDX-License-Identifier: BSD-2-Clause
#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace midnight {

enum class MediaKind { unknown, audio, video };

MediaKind detect_media_kind(const std::filesystem::path& path);
bool is_supported_media_file(const std::filesystem::path& path);

std::vector<std::filesystem::path> collect_media_files(
    const std::filesystem::path& path, std::size_t max_entries = 4096);

std::string format_media_time(std::int64_t seconds);
double clamp_volume(double volume);

struct Playlist {
  std::vector<std::filesystem::path> items;
  std::optional<std::size_t> current;

  void clear();
  std::optional<std::size_t> add_items(const std::vector<std::filesystem::path>& paths);
  bool select(std::size_t index);
  bool next(bool wrap = false);
  bool previous(bool wrap = false);
  std::optional<std::filesystem::path> current_path() const;
};

}  // namespace midnight
