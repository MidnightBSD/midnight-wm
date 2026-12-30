// Copyright (c) 2026 Lucas Holt
// SPDX-License-Identifier: BSD-2-Clause
#include "preview_core.hpp"

#include <glib.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <fstream>
#include <string_view>

namespace midnight {
namespace {

std::string lower_ext(const std::filesystem::path& path) {
  std::string ext = path.extension().string();
  std::ranges::transform(ext, ext.begin(), [](unsigned char c) {
    return static_cast<char>(std::tolower(c));
  });
  return ext;
}

}  // namespace

PreviewKind detect_preview_kind(const std::filesystem::path& path) {
  const std::string ext = lower_ext(path);
  static constexpr std::array kImageExts{
      ".png", ".jpg", ".jpeg", ".gif", ".svg", ".webp",
      ".bmp", ".tif", ".tiff", ".ico", ".xpm", ".ppm", ".pgm", ".pbm"};
  if (std::ranges::find(kImageExts, ext) != kImageExts.end()) return PreviewKind::image;

  if (ext == ".pdf") return PreviewKind::pdf;

  static constexpr std::array kTextExts{
      ".txt", ".md", ".markdown", ".log", ".ini", ".conf", ".cfg",
      ".json", ".xml", ".yaml", ".yml", ".csv",
      ".c", ".h", ".cc", ".cpp", ".hpp", ".py", ".sh", ".cmake"};
  if (std::ranges::find(kTextExts, ext) != kTextExts.end()) return PreviewKind::text;

  return PreviewKind::unknown;
}

bool is_supported_preview_file(const std::filesystem::path& path) {
  return detect_preview_kind(path) != PreviewKind::unknown;
}

std::vector<std::filesystem::path> list_sibling_preview_files(const std::filesystem::path& path) {
  std::vector<std::filesystem::path> files;
  const auto dir = path.parent_path();
  if (dir.empty()) return files;
  std::error_code ec;
  if (!std::filesystem::is_directory(dir, ec)) return files;
  for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
    if (!entry.is_regular_file(ec)) continue;
    if (is_supported_preview_file(entry.path())) {
      files.push_back(entry.path());
    }
  }
  std::ranges::sort(files, [](const auto& a, const auto& b) {
    return a.filename().string() < b.filename().string();
  });
  return files;
}

std::expected<std::string, std::string> read_preview_text(
    const std::filesystem::path& path, std::size_t max_bytes) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return std::unexpected("Cannot open " + path.string());
  std::string buf(max_bytes + 1, '\0');
  in.read(buf.data(), static_cast<std::streamsize>(buf.size()));
  const auto n = static_cast<std::size_t>(in.gcount());
  const bool truncated = n > max_bytes;
  buf.resize(truncated ? max_bytes : n);

  // Reject binary files containing NUL bytes.
  if (buf.find('\0') != std::string::npos) {
    return std::unexpected("Binary file cannot be displayed as text.");
  }

  gchar* valid = g_utf8_make_valid(buf.data(), static_cast<gssize>(buf.size()));
  std::string out = valid ? valid : "";
  g_free(valid);
  if (truncated) out += "\n\n[Truncated at 2 MiB preview limit]";
  return out;
}

double clamp_preview_zoom(double zoom) {
  return std::clamp(zoom, 0.1, 8.0);
}

double next_preview_zoom(double zoom, bool zoom_in) {
  const double factor = zoom_in ? 1.25 : 0.8;
  return clamp_preview_zoom(zoom * factor);
}

}  // namespace midnight
