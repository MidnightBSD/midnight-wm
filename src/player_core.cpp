// Copyright (c) 2026 Lucas Holt
// SPDX-License-Identifier: BSD-2-Clause
#include "player_core.hpp"

#include "display_text.hpp"

#include <fcntl.h>
#include <glib.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cstring>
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

MediaScan collect_media_files(const std::vector<std::filesystem::path>& paths,
    std::size_t capacity, std::size_t budget) {
  MediaScan result;
  capacity = std::min(capacity, playlist_limit);
  auto exhausted = [&] {
    if (budget && result.files.size() < capacity) {
      --budget;
      return false;
    }
    result.truncated = true;
    return true;
  };
  for (const auto& path : paths) {
    if (exhausted()) break;
    struct stat st{};
    if (lstat(path.c_str(), &st) != 0) continue;
    if (S_ISREG(st.st_mode)) {
      result.files.push_back({path, st.st_dev, st.st_ino});
      continue;
    }
    if (!S_ISDIR(st.st_mode)) continue;
    const auto start = result.files.size();
    std::error_code ec;
    for (std::filesystem::directory_iterator it(path, ec), end; !ec && it != end; it.increment(ec)) {
      if (exhausted()) break;
      const auto& child = it->path();
      if (is_supported_media_file(child) && lstat(child.c_str(), &st) == 0 && S_ISREG(st.st_mode))
        result.files.push_back({child, st.st_dev, st.st_ino});
    }
    std::sort(result.files.begin() + start, result.files.end(),
        [](const auto& a, const auto& b) { return a.path < b.path; });
    if (result.truncated) break;
  }
  return result;
}

int open_media_file(const MediaFile& file) {
  struct stat st{};
  auto matches = [&] {
    return S_ISREG(st.st_mode) && st.st_dev == file.device && st.st_ino == file.inode;
  };
  if (lstat(file.path.c_str(), &st) != 0 || !matches()) return -1;
  const int fd = open(file.path.c_str(), O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC | O_NOCTTY);
  if (fd < 0) return -1;
  if (fstat(fd, &st) == 0 && matches()) return fd;
  close(fd);
  return -1;
}

std::optional<std::filesystem::path> local_media_uri(const char* uri) {
  gchar* host = nullptr;
  gchar* path = g_filename_from_uri(uri, &host, nullptr);
  std::optional<std::filesystem::path> result;
  if (path && (!host || !*host || g_ascii_strcasecmp(host, "localhost") == 0))
    result.emplace(path);
  g_free(host);
  g_free(path);
  return result;
}

std::string media_tag(const char* value) {
  if (!value) return {};
  const char* end = nullptr;
  g_utf8_validate(value, strnlen(value, tag_limit), &end);
  return sanitize_display_text({value, static_cast<std::size_t>(end - value)});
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

std::optional<std::size_t> Playlist::add_items(const std::vector<MediaFile>& files) {
  if (files.empty() || items.size() >= playlist_limit) return std::nullopt;
  const auto first_added = items.size();
  const auto count = std::min(files.size(), playlist_limit - items.size());
  items.insert(items.end(), files.begin(), files.begin() + count);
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

const MediaFile* Playlist::current_file() const {
  if (!current || *current >= items.size()) return nullptr;
  return &items[*current];
}

}  // namespace midnight
