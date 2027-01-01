// Copyright (c) 2026 Lucas Holt
// SPDX-License-Identifier: BSD-2-Clause
#include "atomic_config.hpp"

#include <filesystem>
#include <fstream>
#include <iostream>

namespace {
int closes = 0;
int fail_sync(int) {
  errno = EIO;
  return -1;
}
int fail_close(int fd) {
  ++closes;
  ::close(fd);
  errno = ENOSPC;
  return -1;
}
}

int main() {
  namespace fs = std::filesystem;
  auto dir = (fs::temp_directory_path() / "midnight-config-XXXXXX").string();
  if (!mkdtemp(dir.data())) return 1;
  const auto path = fs::path(dir) / "config";
  std::ofstream(path) << "original";
  auto intact = [&] {
    std::string value;
    std::ifstream(path) >> value;
    return value == "original" && std::distance(fs::directory_iterator(dir), fs::directory_iterator{}) == 1;
  };
  auto result = midnight::write_atomic_file(path.c_str(), "replacement", 0600, fail_sync, fail_close);
  if (result || !result.error().starts_with("fsync failed") || closes != 1 || !intact()) return 2;
  result = midnight::write_atomic_file(path.c_str(), "replacement", 0600, ::fsync, fail_close);
  if (result || !result.error().starts_with("close failed") || closes != 2 || !intact()) return 3;
  if (!midnight::write_atomic_file(path.c_str(), "replacement", 0600)) return 4;
  std::string value;
  std::ifstream(path) >> value;
  if (value != "replacement" || fs::status(path).permissions() != (fs::perms::owner_read | fs::perms::owner_write)) return 5;
  fs::remove(path);
  fs::remove(dir);
  std::cout << "Configuration writeback failures preserve original content and clean up temporary files.\n";
}
