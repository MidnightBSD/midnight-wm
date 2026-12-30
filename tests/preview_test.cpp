// Copyright (c) 2026 Lucas Holt
// SPDX-License-Identifier: BSD-2-Clause
#include "preview_core.hpp"

#include <filesystem>
#include <fstream>
#include <iostream>

using namespace midnight;

namespace {
bool check(bool cond, const char* msg) {
  if (!cond) std::cerr << "FAIL: " << msg << '\n';
  return cond;
}
}  // namespace

int main() {
  if (!check(detect_preview_kind("photo.PNG") == PreviewKind::image, "case-insensitive image detection")) return 1;
  if (!check(detect_preview_kind("doc.pdf") == PreviewKind::pdf, "pdf detection")) return 1;
  if (!check(detect_preview_kind("notes.md") == PreviewKind::text, "text detection")) return 1;
  if (!check(detect_preview_kind("archive.tar.gz") == PreviewKind::unknown, "unknown detection")) return 1;

  if (!check(clamp_preview_zoom(0.01) == 0.1 && clamp_preview_zoom(12.0) == 8.0, "zoom clamping")) return 1;
  if (!check(next_preview_zoom(1.0, true) == 1.25 && next_preview_zoom(1.0, false) == 0.8, "zoom stepping")) return 1;

  const auto tmp_dir = std::filesystem::temp_directory_path() / "midnight_preview_test";
  std::error_code ec;
  std::filesystem::remove_all(tmp_dir, ec);
  std::filesystem::create_directories(tmp_dir, ec);

  {
    std::ofstream(tmp_dir / "b.png") << "fake";
    std::ofstream(tmp_dir / "a.pdf") << "fake";
    std::ofstream(tmp_dir / "c.bin") << '\0' << "binary";
    std::ofstream(tmp_dir / "notes.txt") << "hello\nworld";
  }

  const auto siblings = list_sibling_preview_files(tmp_dir / "b.png");
  if (!check(siblings.size() == 3 &&
             siblings[0].filename() == "a.pdf" &&
             siblings[1].filename() == "b.png" &&
             siblings[2].filename() == "notes.txt",
             "sibling preview listing sorted and filtered")) return 1;

  auto txt = read_preview_text(tmp_dir / "notes.txt");
  if (!check(txt && *txt == "hello\nworld", "read text file")) return 1;

  auto bin = read_preview_text(tmp_dir / "c.bin");
  if (!check(!bin, "reject binary NUL file")) return 1;

  std::filesystem::remove_all(tmp_dir, ec);
  return 0;
}
