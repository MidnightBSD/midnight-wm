// Copyright (c) 2026 Lucas Holt
// SPDX-License-Identifier: BSD-2-Clause
#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <sys/types.h>
#include <vector>

namespace midnight {

enum class MediaKind { unknown, audio, video };

MediaKind detect_media_kind(const std::filesystem::path& path);
bool is_supported_media_file(const std::filesystem::path& path);

inline constexpr std::size_t playlist_limit = 4096;
inline constexpr std::size_t scan_limit = 16384;
inline constexpr std::size_t tag_limit = 1024;

struct MediaFile {
  std::filesystem::path path;
  dev_t device;
  ino_t inode;
};

struct MediaScan {
  std::vector<MediaFile> files;
  bool truncated{};
};

MediaScan collect_media_files(const std::vector<std::filesystem::path>& paths,
    std::size_t capacity = playlist_limit, std::size_t budget = scan_limit);
// Caller owns the returned descriptor.
int open_media_file(const MediaFile& file);
std::optional<std::filesystem::path> local_media_uri(const char* uri);
std::string media_tag(const char* value);

std::string format_media_time(std::int64_t seconds);
double clamp_volume(double volume);

struct Playlist {
  std::vector<MediaFile> items;
  std::optional<std::size_t> current;

  void clear();
  std::optional<std::size_t> add_items(const std::vector<MediaFile>& files);
  bool select(std::size_t index);
  bool next(bool wrap = false);
  bool previous(bool wrap = false);
  const MediaFile* current_file() const;
};

}  // namespace midnight
