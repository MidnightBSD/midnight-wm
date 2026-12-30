// Copyright (c) 2026 Lucas Holt
// SPDX-License-Identifier: BSD-2-Clause
#pragma once

#include <expected>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace midnight {

enum class PreviewKind { unknown, image, pdf, text };

PreviewKind detect_preview_kind(const std::filesystem::path& path);
bool is_supported_preview_file(const std::filesystem::path& path);

std::vector<std::filesystem::path> list_sibling_preview_files(const std::filesystem::path& path);

std::expected<std::string, std::string> read_preview_text(
    const std::filesystem::path& path, std::size_t max_bytes = 2 * 1024 * 1024);

double clamp_preview_zoom(double zoom);
double next_preview_zoom(double zoom, bool zoom_in);

}  // namespace midnight
