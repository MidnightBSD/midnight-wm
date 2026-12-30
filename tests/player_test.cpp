// Copyright (c) 2026 Lucas Holt
// SPDX-License-Identifier: BSD-2-Clause
#include "player_core.hpp"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>

namespace {
void require(bool cond, const char* msg) {
  if (!cond) {
    std::cerr << "FAIL: " << msg << '\n';
    std::exit(1);
  }
}
}  // namespace

int main() {
  using namespace midnight;

  require(detect_media_kind("song.mp3") == MediaKind::audio, "mp3 audio");
  require(detect_media_kind("track.FLAC") == MediaKind::audio, "flac case-insensitive");
  require(detect_media_kind("voice.ogg") == MediaKind::audio, "ogg audio");
  require(detect_media_kind("podcast.opus") == MediaKind::audio, "opus audio");
  require(detect_media_kind("movie.mkv") == MediaKind::video, "mkv video");
  require(detect_media_kind("clip.MP4") == MediaKind::video, "mp4 video");
  require(detect_media_kind("stream.webm") == MediaKind::video, "webm video");
  require(detect_media_kind("notes.txt") == MediaKind::unknown, "txt unknown");
  require(is_supported_media_file("demo.ogv") && !is_supported_media_file("readme.md"), "supported check");

  require(format_media_time(-5) == "00:00", "negative clamp");
  require(format_media_time(65) == "01:05", "minute format");
  require(format_media_time(3661) == "1:01:01", "hour format");

  require(clamp_volume(-0.2) == 0.0 && clamp_volume(1.5) == 1.0 && clamp_volume(0.75) == 0.75, "volume clamp");

  const auto tmp = std::filesystem::temp_directory_path() / "midnight-player-test";
  std::error_code ec;
  std::filesystem::remove_all(tmp, ec);
  std::filesystem::create_directories(tmp);
  std::ofstream(tmp / "b.mp3") << "x";
  std::ofstream(tmp / "a.flac") << "x";
  std::ofstream(tmp / "c.mp4") << "x";
  std::ofstream(tmp / "ignore.txt") << "x";

  const auto files = collect_media_files(tmp);
  require(files.size() == 3, "collected 3 media files");
  require(files[0].filename() == "a.flac" && files[1].filename() == "b.mp3" && files[2].filename() == "c.mp4",
      "sorted media files");

  Playlist pl;
  require(!pl.current_path().has_value(), "empty playlist");
  const auto first = pl.add_items(files);
  require(first && *first == 0 && pl.current_path()->filename() == "a.flac", "initial selection");
  require(pl.next() && pl.current_path()->filename() == "b.mp3", "next");
  require(pl.next() && pl.current_path()->filename() == "c.mp4", "next to last");
  require(!pl.next(false) && pl.current_path()->filename() == "c.mp4", "no wrap at end");
  require(pl.next(true) && pl.current_path()->filename() == "a.flac", "wrap to start");
  require(pl.previous(true) && pl.current_path()->filename() == "c.mp4", "wrap to end");
  require(pl.select(1) && pl.current_path()->filename() == "b.mp3", "select");
  pl.clear();
  require(!pl.current_path().has_value(), "cleared");

  std::filesystem::remove_all(tmp, ec);
  std::cout << "PASS: player_core media detection, time formatting, directory scan, and playlist\n";
  return 0;
}
