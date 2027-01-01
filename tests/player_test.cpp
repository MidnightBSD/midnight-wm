// Copyright (c) 2026 Lucas Holt
// SPDX-License-Identifier: BSD-2-Clause
#include "player_core.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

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

  require(local_media_uri("file:///music/a%20b.ogg") == "/music/a b.ogg", "local URI");
  require(local_media_uri("file://LOCALHOST/music/a.ogg") == "/music/a.ogg", "localhost");
  require(!local_media_uri("file://example.org/music/a.ogg"), "reject remote authority");
  require(!local_media_uri("https://example.org/a.ogg"), "reject network URI");
  const std::string prefix(tag_limit - 1, 'a');
  require(media_tag((prefix + "é").c_str()) == prefix, "truncate between characters");
  require(media_tag((prefix + "ab").c_str()) == prefix + "a", "tag size limit");
  require(media_tag("a\nb") == "a�b", "sanitize metadata");

  auto pattern = (std::filesystem::temp_directory_path() / "midnight-player-XXXXXX").string();
  require(mkdtemp(pattern.data()) != nullptr, "create private test directory");
  const std::filesystem::path tmp(pattern);
  std::ofstream(tmp / "b.mp3") << "x";
  std::ofstream(tmp / "a.flac") << "x";
  std::ofstream(tmp / "c.mp4") << "x";
  std::ofstream(tmp / "ignore.txt") << "x";

  std::filesystem::create_symlink(tmp / "a.flac", tmp / "link.flac");
  require(mkfifo((tmp / "pipe.mp3").c_str(), 0600) == 0, "make FIFO");
  require(collect_media_files({tmp / "link.flac", tmp / "pipe.mp3"}).files.empty(), "skip links and FIFO");
  require(collect_media_files({tmp}, 0).files.empty(), "zero capacity");
  const auto limited = collect_media_files({tmp, tmp}, 4);
  require(limited.truncated && limited.files.size() == 4, "shared folder limit");
  const auto scan = collect_media_files({tmp}, 10, 2);
  require(scan.truncated && scan.files.size() <= 1, "bound directory visits");
  const auto files = collect_media_files({tmp}).files;
  require(files.size() == 3, "collected 3 media files");
  require(files[0].path.filename() == "a.flac" && files[1].path.filename() == "b.mp3" && files[2].path.filename() == "c.mp4",
      "sorted media files");

  Playlist pl;
  require(!pl.current_file(), "empty playlist");
  const auto first = pl.add_items(files);
  require(first && *first == 0 && pl.current_file()->path.filename() == "a.flac", "initial selection");
  require(pl.next() && pl.current_file()->path.filename() == "b.mp3", "next");
  require(pl.next() && pl.current_file()->path.filename() == "c.mp4", "next to last");
  require(!pl.next(false) && pl.current_file()->path.filename() == "c.mp4", "no wrap at end");
  require(pl.next(true) && pl.current_file()->path.filename() == "a.flac", "wrap to start");
  require(pl.previous(true) && pl.current_file()->path.filename() == "c.mp4", "wrap to end");
  require(pl.select(1) && pl.current_file()->path.filename() == "b.mp3", "select");
  pl.clear();
  require(!pl.current_file(), "cleared");

  pl.add_items(std::vector<MediaFile>(playlist_limit - 1, files[0]));
  require(pl.add_items(files) && pl.items.size() == playlist_limit, "cap total playlist");
  require(!pl.add_items(files), "reject additions when full");

  const auto& file = files.front();
  const int fd = open_media_file(file);
  require(fd >= 0 && (fcntl(fd, F_GETFD) & FD_CLOEXEC), "open close-on-exec file");
  std::filesystem::rename(file.path, tmp / "original");
  std::ofstream(file.path) << "replacement";
  require(open_media_file(file) == -1, "reject replacement");
  char byte{};
  require(read(fd, &byte, 1) == 1 && byte == 'x', "descriptor retains original file");
  close(fd);
  std::filesystem::remove(file.path);
  std::filesystem::create_symlink(tmp / "original", file.path);
  require(open_media_file(file) == -1, "reject symlink to original");
  std::filesystem::remove(file.path);
  std::filesystem::rename(tmp / "pipe.mp3", file.path);
  require(open_media_file(file) == -1, "reject FIFO replacement");

  std::filesystem::remove_all(tmp);
  std::cout << "PASS: player_core media detection, time formatting, directory scan, and playlist\n";
  return 0;
}
