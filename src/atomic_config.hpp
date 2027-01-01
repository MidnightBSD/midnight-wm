// Copyright (c) 2026 Lucas Holt
// SPDX-License-Identifier: BSD-2-Clause
#pragma once

#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <expected>
#include <string>
#include <string_view>

namespace midnight {

// The helpers must leave the previous configuration in place on writeback
// failure. Inject sync and close so tests can exercise delayed I/O errors.
inline std::expected<void, std::string> write_atomic_file(const char* path,
    std::string_view content, mode_t mode, int (*sync_file)(int) = ::fsync,
    int (*close_file)(int) = ::close) {
  std::string tmp = std::string(path) + ".XXXXXX";
  const int fd = mkstemp(tmp.data());
  if (fd < 0) return std::unexpected(std::string("mkstemp failed: ") + std::strerror(errno));

  auto fail = [&](const char* operation, int error) {
    unlink(tmp.c_str());
    return std::unexpected(std::string(operation) + " failed: " + std::strerror(error));
  };
  auto abort_write = [&](const char* operation, int error) {
    close_file(fd);
    return fail(operation, error);
  };
  if (fchmod(fd, mode) != 0) return abort_write("fchmod", errno);
  while (!content.empty()) {
    const ssize_t n = write(fd, content.data(), content.size());
    if (n < 0 && errno == EINTR) continue;
    if (n <= 0) return abort_write("write", n == 0 ? EIO : errno);
    content.remove_prefix(static_cast<std::size_t>(n));
  }
  if (sync_file(fd) != 0) return abort_write("fsync", errno);
  // Even on failure the descriptor may already be closed. Never retry it.
  if (close_file(fd) != 0) return fail("close", errno);
  if (rename(tmp.c_str(), path) != 0) return fail("rename", errno);
  return {};
}

} // namespace midnight
