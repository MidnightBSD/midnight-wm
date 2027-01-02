// Copyright (c) 2027 Lucas Holt
// SPDX-License-Identifier: BSD-2-Clause
#pragma once
#include "chat_core.hpp"
#include <gtk/gtk.h>

namespace midnight::chat {
inline constexpr std::size_t max_attachments = 4;
Attachment read_attachment(const std::filesystem::path& path, GCancellable* cancel, const Project* project = nullptr);
GtkWidget* attachment_preview(const Attachment& file);
}
