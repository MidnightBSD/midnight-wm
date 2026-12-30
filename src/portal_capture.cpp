// Copyright (c) 2026 Lucas Holt
// SPDX-License-Identifier: BSD-2-Clause
#include "portal_capture.hpp"

#include <pipewire/pipewire.h>
#include <spa/param/video/format-utils.h>
#include <spa/pod/builder.h>
#include <xcb/xtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <thread>

namespace midnight {
namespace {

constexpr int kCaptureFps = 30;

}  // namespace

struct PortalCaptureStream::Impl {
  bool is_window{};
  std::uint64_t target_id{};
  int x{}, y{}, width{1}, height{1};

  pw_thread_loop* loop{};
  pw_context* context{};
  pw_core* core{};
  pw_stream* stream{};
  spa_hook stream_listener{};
  std::atomic<std::uint32_t> node{0};
  std::atomic<bool> running{false};
  std::thread feeder;

  Impl(bool win, std::uint64_t id, int px, int py, int w, int h)
      : is_window(win),
        target_id(id),
        x(px),
        y(py),
        width(std::max(1, w)),
        height(std::max(1, h)) {}

  ~Impl() { stop(); }

  static void on_state_changed(void* data, enum pw_stream_state, enum pw_stream_state state, const char*) {
    auto* self = static_cast<Impl*>(data);
    if (state == PW_STREAM_STATE_PAUSED || state == PW_STREAM_STATE_STREAMING) {
      const std::uint32_t id = pw_stream_get_node_id(self->stream);
      if (id != SPA_ID_INVALID) self->node.store(id, std::memory_order_release);
      pw_thread_loop_signal(self->loop, false);
    }
  }

  static void on_process(void* data) {
    auto* self = static_cast<Impl*>(data);
    pw_buffer* buf = pw_stream_dequeue_buffer(self->stream);
    if (!buf) return;
    spa_buffer* sb = buf->buffer;
    if (sb->datas[0].data == nullptr) {
      pw_stream_queue_buffer(self->stream, buf);
      return;
    }

    const int stride = self->width * 4;
    const std::size_t expected = static_cast<std::size_t>(stride) * static_cast<std::size_t>(self->height);
    if (sb->datas[0].maxsize < expected) {
      sb->datas[0].chunk->size = 0;
      pw_stream_queue_buffer(self->stream, buf);
      return;
    }

    // Open a dedicated XCB connection for capture or use cached thread connection.
    thread_local struct CaptureXcb {
      xcb_connection_t* conn{};
      xcb_window_t root{};
      CaptureXcb() {
        int scr = 0;
        conn = xcb_connect(nullptr, &scr);
        if (conn && !xcb_connection_has_error(conn)) {
          auto it = xcb_setup_roots_iterator(xcb_get_setup(conn));
          for (int i = 0; i < scr && it.rem; ++i) xcb_screen_next(&it);
          if (it.data) root = it.data->root;
        }
      }
      ~CaptureXcb() {
        if (conn) xcb_disconnect(conn);
      }
    } cap;

    bool copied = false;
    if (cap.conn && !xcb_connection_has_error(cap.conn) && cap.root != XCB_WINDOW_NONE) {
      const xcb_drawable_t drawable = self->is_window
          ? static_cast<xcb_drawable_t>(self->target_id)
          : static_cast<xcb_drawable_t>(cap.root);
      const int gx = self->is_window ? 0 : self->x;
      const int gy = self->is_window ? 0 : self->y;
      auto cookie = xcb_get_image(cap.conn, XCB_IMAGE_FORMAT_Z_PIXMAP, drawable,
          static_cast<std::int16_t>(gx), static_cast<std::int16_t>(gy),
          static_cast<std::uint16_t>(self->width), static_cast<std::uint16_t>(self->height), ~0U);
      xcb_get_image_reply_t* reply = xcb_get_image_reply(cap.conn, cookie, nullptr);
      if (reply) {
        const std::size_t len = static_cast<std::size_t>(xcb_get_image_data_length(reply));
        const std::size_t n = std::min(len, expected);
        std::memcpy(sb->datas[0].data, xcb_get_image_data(reply), n);
        std::free(reply);
        copied = true;
      }
    }
    if (!copied) std::memset(sb->datas[0].data, 0, expected);

    sb->datas[0].chunk->offset = 0;
    sb->datas[0].chunk->stride = stride;
    sb->datas[0].chunk->size = static_cast<std::uint32_t>(expected);
    pw_stream_queue_buffer(self->stream, buf);
  }

  bool start() {
    pw_init(nullptr, nullptr);
    loop = pw_thread_loop_new("midnight-screencast", nullptr);
    if (!loop) return false;
    context = pw_context_new(pw_thread_loop_get_loop(loop), nullptr, 0);
    if (!context) return false;
    if (pw_thread_loop_start(loop) < 0) return false;

    pw_thread_loop_lock(loop);
    core = pw_context_connect(context, nullptr, 0);
    if (!core) {
      pw_thread_loop_unlock(loop);
      return false;
    }

    pw_properties* props = pw_properties_new(
        PW_KEY_MEDIA_TYPE, "Video",
        PW_KEY_MEDIA_CATEGORY, "Capture",
        PW_KEY_MEDIA_ROLE, "Screen",
        nullptr);
    stream = pw_stream_new(core, "midnight-wm-capture", props);
    if (!stream) {
      pw_thread_loop_unlock(loop);
      return false;
    }

    static const pw_stream_events events = [] {
      pw_stream_events ev{};
      ev.version = PW_VERSION_STREAM_EVENTS;
      ev.state_changed = &Impl::on_state_changed;
      ev.process = &Impl::on_process;
      return ev;
    }();
    pw_stream_add_listener(stream, &stream_listener, &events, this);

    std::uint8_t pod_buf[1024];
    spa_pod_builder b = SPA_POD_BUILDER_INIT(pod_buf, sizeof(pod_buf));
    spa_rectangle def_size = SPA_RECTANGLE(static_cast<std::uint32_t>(width), static_cast<std::uint32_t>(height));
    spa_fraction def_fps = SPA_FRACTION(kCaptureFps, 1);
    const spa_pod* params[1];
    params[0] = static_cast<const spa_pod*>(spa_pod_builder_add_object(
        &b, SPA_TYPE_OBJECT_Format, SPA_PARAM_EnumFormat,
        SPA_FORMAT_mediaType, SPA_POD_Id(SPA_MEDIA_TYPE_video),
        SPA_FORMAT_mediaSubtype, SPA_POD_Id(SPA_MEDIA_SUBTYPE_raw),
        SPA_FORMAT_VIDEO_format, SPA_POD_Id(SPA_VIDEO_FORMAT_BGRx),
        SPA_FORMAT_VIDEO_size, SPA_POD_Rectangle(&def_size),
        SPA_FORMAT_VIDEO_framerate, SPA_POD_Fraction(&def_fps)));

    const int res = pw_stream_connect(
        stream, PW_DIRECTION_OUTPUT, PW_ID_ANY,
        static_cast<pw_stream_flags>(PW_STREAM_FLAG_DRIVER | PW_STREAM_FLAG_MAP_BUFFERS),
        params, 1);
    if (res < 0) {
      pw_thread_loop_unlock(loop);
      return false;
    }

    for (int i = 0; i < 20 && node.load(std::memory_order_acquire) == 0; ++i) {
      pw_thread_loop_timed_wait(loop, 1);
    }
    pw_thread_loop_unlock(loop);

    running.store(true, std::memory_order_release);
    feeder = std::thread([this] {
      while (running.load(std::memory_order_acquire)) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1000 / kCaptureFps));
        if (!running.load(std::memory_order_acquire)) break;
        pw_thread_loop_lock(loop);
        if (stream) pw_stream_trigger_process(stream);
        pw_thread_loop_unlock(loop);
      }
    });
    return node.load(std::memory_order_acquire) != 0;
  }

  void stop() {
    running.store(false, std::memory_order_release);
    if (feeder.joinable()) feeder.join();
    if (loop) pw_thread_loop_stop(loop);
    if (stream) {
      pw_stream_destroy(stream);
      stream = nullptr;
    }
    if (core) {
      pw_core_disconnect(core);
      core = nullptr;
    }
    if (context) {
      pw_context_destroy(context);
      context = nullptr;
    }
    if (loop) {
      pw_thread_loop_destroy(loop);
      loop = nullptr;
    }
  }
};

PortalCaptureStream::PortalCaptureStream(bool is_window, std::uint64_t target_id,
                                         int x, int y, int width, int height)
    : impl_(std::make_unique<Impl>(is_window, target_id, x, y, width, height)) {}

PortalCaptureStream::~PortalCaptureStream() = default;

bool PortalCaptureStream::start() { return impl_->start(); }
void PortalCaptureStream::stop() { impl_->stop(); }
std::uint32_t PortalCaptureStream::node_id() const { return impl_->node.load(std::memory_order_acquire); }

int PortalCaptureStream::steal_remote_fd() {
  if (!impl_->loop || !impl_->core) return -1;
  pw_thread_loop_lock(impl_->loop);
  const int fd = pw_core_steal_fd(impl_->core);
  pw_thread_loop_unlock(impl_->loop);
  return fd;
}

void xtest_pointer_motion(xcb_connection_t* xcb, int root_x, int root_y, bool absolute) {
  if (!xcb) return;
  const auto* screen = xcb_setup_roots_iterator(xcb_get_setup(xcb)).data;
  if (!screen) return;
  if (absolute) {
    xcb_test_fake_input(xcb, XCB_MOTION_NOTIFY, 0, XCB_CURRENT_TIME, screen->root,
        static_cast<std::int16_t>(root_x), static_cast<std::int16_t>(root_y), 0);
  } else {
    xcb_test_fake_input(xcb, XCB_MOTION_NOTIFY, 1, XCB_CURRENT_TIME, XCB_WINDOW_NONE,
        static_cast<std::int16_t>(root_x), static_cast<std::int16_t>(root_y), 0);
  }
  xcb_flush(xcb);
}

void xtest_pointer_button(xcb_connection_t* xcb, std::uint8_t button, bool pressed) {
  if (!xcb || button == 0) return;
  xcb_test_fake_input(xcb, pressed ? XCB_BUTTON_PRESS : XCB_BUTTON_RELEASE,
      button, XCB_CURRENT_TIME, XCB_WINDOW_NONE, 0, 0, 0);
  xcb_flush(xcb);
}

void xtest_key(xcb_connection_t* xcb, std::uint8_t keycode, bool pressed) {
  if (!xcb || keycode == 0) return;
  xcb_test_fake_input(xcb, pressed ? XCB_KEY_PRESS : XCB_KEY_RELEASE,
      keycode, XCB_CURRENT_TIME, XCB_WINDOW_NONE, 0, 0, 0);
  xcb_flush(xcb);
}

}  // namespace midnight
