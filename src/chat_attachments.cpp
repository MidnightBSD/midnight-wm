// Copyright (c) 2027 Lucas Holt
// SPDX-License-Identifier: BSD-2-Clause
#include "chat_attachments.hpp"
#include "chat_tools.hpp"
#include "display_text.hpp"
#include "wallpaper.hpp"
#include <algorithm>
#include <cstring>
#include <fcntl.h>
#include <memory>
#include <stdexcept>
#include <sys/stat.h>
#include <unistd.h>

namespace midnight::chat {
namespace {
constexpr std::size_t max_text = 128 * 1024;
template<class T> struct Unref { void operator()(T* p) const { g_object_unref(p); } };
template<class T> using Object = std::unique_ptr<T, Unref<T>>;
struct File {
  int fd;
  ~File() { if (fd >= 0) close(fd); }
};
std::string read_stream(GInputStream* input, std::size_t limit, GCancellable* cancel) {
  std::string data;
  char chunk[16384];
  for (;;) {
    auto n = g_input_stream_read(input, chunk, sizeof(chunk), cancel, nullptr);
    if (n < 0) throw std::runtime_error("Attachment read failed or timed out.");
    if (!n) return data;
    if (data.size() + n > limit) throw std::runtime_error("Extracted document exceeds 128 KiB.");
    data.append(chunk, n);
  }
}
std::string pdf_text(File& file, GCancellable* cancel) {
  const char* exe = access("/usr/local/bin/pdftotext", X_OK) == 0 ? "/usr/local/bin/pdftotext" : "/usr/bin/pdftotext";
  Object<GSubprocessLauncher> launcher{g_subprocess_launcher_new(static_cast<GSubprocessFlags>(
      G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_SILENCE))};
  if (lseek(file.fd, 0, SEEK_SET) < 0) throw std::runtime_error("Cannot read PDF.");
  g_subprocess_launcher_take_stdin_fd(launcher.get(), file.fd);
  file.fd = -1;
  Object<GSubprocess> child{g_subprocess_launcher_spawn(launcher.get(), nullptr, exe,
      "-enc", "UTF-8", "-nopgbrk", "-", "-", nullptr)};
  if (!child) throw std::runtime_error("Install pdftotext to attach PDF documents.");
  try {
    auto text = read_stream(g_subprocess_get_stdout_pipe(child.get()), max_text, cancel);
    if (!g_subprocess_wait(child.get(), cancel, nullptr))
      throw std::runtime_error("PDF conversion cancelled.");
    if (!g_subprocess_get_successful(child.get())) return {};
    return text;
  } catch (...) {
    g_subprocess_force_exit(child.get());
    g_subprocess_wait(child.get(), nullptr, nullptr);
    throw;
  }
}
// Check the same in-memory bytes the decoder will consume. Some loaders
// allocate the original raster even when asked to produce a thumbnail.
bool safe_header(std::string_view data, bool png) {
  const auto* bytes = reinterpret_cast<const unsigned char*>(data.data());
  auto word = [&](std::size_t i) { return bytes[i] * 256 + bytes[i + 1]; };
  if (png) {
    return data.size() >= 24 && data.substr(12, 4) == "IHDR" &&
        !word(16) && !word(20) && safe_image_dimensions(word(18), word(22));
  }
  // JPEG markers before the first Start Of Frame consist of a marker
  // and a length-prefixed segment (length includes the two length bytes).
  std::size_t pos = 2;
  while (pos < data.size() && bytes[pos] == 0xff) {
    while (pos < data.size() && bytes[pos] == 0xff) ++pos;
    if (data.size() - pos < 3) return false;
    const int marker = bytes[pos++];
    if (marker == 0xda || marker == 0xd9) return false;
    const auto length = static_cast<std::size_t>(word(pos));
    if (length < 2 || length > data.size() - pos) return false;
    if (marker >= 0xc0 && marker <= 0xcf && marker != 0xc4 && marker != 0xc8 && marker != 0xcc)
      return length >= 8 && safe_image_dimensions(word(pos + 5), word(pos + 3));
    pos += length;
  }
  return false;
}
struct Dimensions { bool ok{}; };
Attachment image_file(std::string name, const std::string& data, const char* type) {
  if (!safe_header(data, std::string_view(type) == "png"))
    throw std::runtime_error("Invalid or oversized image header.");
  Dimensions size;
  Object<GdkPixbufLoader> loader{gdk_pixbuf_loader_new_with_type(type, nullptr)};
  if (!loader) throw std::runtime_error("Image decoder unavailable.");
  // Size-prepared runs after the header, before the loader allocates pixels.
  g_signal_connect(loader.get(), "size-prepared", G_CALLBACK(+[](GdkPixbufLoader* loader, int w, int h, gpointer p) {
    auto& size = *static_cast<Dimensions*>(p);
    size.ok = safe_image_dimensions(w, h);
    const double scale = size.ok ? std::min(1.0, 1024.0 / std::max(w, h)) : 0.0;
    gdk_pixbuf_loader_set_size(loader, std::max(1, int(w * scale)), std::max(1, int(h * scale)));
  }), &size);
  const bool written = gdk_pixbuf_loader_write(loader.get(), reinterpret_cast<const guchar*>(data.data()), data.size(), nullptr);
  if (!gdk_pixbuf_loader_close(loader.get(), nullptr) || !written || !size.ok)
    throw std::runtime_error("Invalid or oversized image.");
  auto* pixels = gdk_pixbuf_loader_get_pixbuf(loader.get());
  if (!pixels) throw std::runtime_error("No image pixels.");
  Object<GdkPixbuf> oriented{gdk_pixbuf_apply_embedded_orientation(pixels)};
  if (!oriented) throw std::runtime_error("Cannot orient image.");
  // Re-encode pixels only. Do not forward EXIF, location or other file metadata.
  gchar* bytes = nullptr;
  gsize length{};
  if (!gdk_pixbuf_save_to_buffer(oriented.get(), &bytes, &length, "png", nullptr, nullptr))
    throw std::runtime_error("Cannot encode image.");
  auto* encoded = g_base64_encode(reinterpret_cast<guchar*>(bytes), length);
  g_free(bytes);
  std::string url = "data:image/png;base64,";
  url += encoded;
  g_free(encoded);
  const auto tiles = ((gdk_pixbuf_get_width(oriented.get()) + 511) / 512) *
                     ((gdk_pixbuf_get_height(oriented.get()) + 511) / 512);
  return {std::move(name), std::move(url), static_cast<std::size_t>(256 + 512 * tiles), true};
}
}

Attachment read_attachment(const std::filesystem::path& path, GCancellable* cancel, const Project* project) {
  if (!path.is_absolute()) throw std::runtime_error("Choose a local file.");
  File file{project ? open_project_attachment(*project, path) : open(path.c_str(), O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC)};
  struct stat st{};
  constexpr std::size_t limit = 8 * 1024 * 1024;
  if (file.fd < 0 || fstat(file.fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0 || st.st_size > off_t(limit))
    throw std::runtime_error("Choose a readable, nonempty regular file up to 8 MiB. Links are not accepted.");
  auto name = sanitize_display_text(path.filename().string());
  std::string data;
  char chunk[16384];
  for (;;) {
    if (g_cancellable_is_cancelled(cancel)) throw std::runtime_error("Attachment cancelled.");
    auto n = read(file.fd, chunk, sizeof(chunk));
    if (n < 0 || data.size() + n > limit) throw std::runtime_error("Cannot read attachment or file exceeds 8 MiB.");
    if (!n) break;
    data.append(chunk, n);
  }
  if (data.starts_with("\x89PNG\r\n\x1a\n")) return image_file(name, data, "png");
  if (data.starts_with("\xff\xd8\xff")) return image_file(name, data, "jpeg");
  if (data.starts_with("%PDF-")) data = pdf_text(file, cancel);
  if (data.size() > max_text || !g_utf8_validate(data.data(), data.size(), nullptr) ||
      std::ranges::any_of(data, [](unsigned char c) { return (c < 32 && (c < 9 || c > 13)) || c == 127; }) ||
      !has_message_text(data))
    throw std::runtime_error("Use PNG, JPEG, or a document with up to 128 KiB of readable UTF-8 text.");
  const auto estimate = estimate_tokens(data);
  return {std::move(name), std::move(data), estimate, false};
}

GtkWidget* attachment_preview(const Attachment& file) {
  if (file.image) {
    if (!file.data.starts_with("data:image/png;base64,")) return gtk_label_new("Invalid image.");
    gsize size{};
    auto* bytes = g_base64_decode(file.data.c_str() + std::strlen("data:image/png;base64,"), &size);
    Object<GInputStream> input{g_memory_input_stream_new_from_data(bytes, size, g_free)};
    Object<GdkPixbuf> pixels{gdk_pixbuf_new_from_stream_at_scale(input.get(), 420, 280, TRUE, nullptr, nullptr)};
    return gtk_image_new_from_pixbuf(pixels.get());
  }
  auto* view = gtk_text_view_new();
  gtk_text_view_set_editable(GTK_TEXT_VIEW(view), FALSE);
  gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(view), GTK_WRAP_WORD_CHAR);
  gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(view)), file.data.c_str(), file.data.size());
  auto* area = gtk_scrolled_window_new(nullptr, nullptr);
  gtk_widget_set_size_request(area, 460, 260);
  gtk_container_add(GTK_CONTAINER(area), view);
  return area;
}
}
