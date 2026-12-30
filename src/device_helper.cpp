// Copyright (c) 2026 Lucas Holt
// SPDX-License-Identifier: BSD-2-Clause

#include "bluetooth_config.hpp"
#include "network_config.hpp"

#include <fcntl.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#if (defined(__MidnightBSD__) || defined(__FreeBSD__)) && __has_include(<capsicum_helpers.h>)
#include <capsicum_helpers.h>
#define MIDNIGHT_HAVE_CAPSICUM 1
#endif

#include <array>
#include <cerrno>
#include <charconv>
#include <cstring>
#include <expected>
#include <iostream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

namespace {

constexpr const char* kSysctlConfPath = "/etc/sysctl.conf";
constexpr const char* kHcsecdConfPath = "/etc/bluetooth/hcsecd.conf";

struct CommandResult {
  int exit_code{-1};
  std::string output;
};

std::expected<CommandResult, std::string> run_program(const char* path, const std::vector<std::string>& args) {
  int pipefd[2]{-1, -1};
  if (pipe(pipefd) != 0) return std::unexpected(std::string("pipe failed: ") + std::strerror(errno));
  fcntl(pipefd[0], F_SETFD, FD_CLOEXEC);
  fcntl(pipefd[1], F_SETFD, FD_CLOEXEC);

  posix_spawn_file_actions_t actions{};
  posix_spawn_file_actions_init(&actions);
  posix_spawn_file_actions_adddup2(&actions, pipefd[1], STDOUT_FILENO);
  posix_spawn_file_actions_adddup2(&actions, pipefd[1], STDERR_FILENO);
  posix_spawn_file_actions_addclose(&actions, pipefd[0]);
  posix_spawn_file_actions_addclose(&actions, pipefd[1]);

  std::vector<char*> argv;
  argv.reserve(args.size() + 2);
  argv.push_back(const_cast<char*>(path));
  for (const auto& arg : args) argv.push_back(const_cast<char*>(arg.c_str()));
  argv.push_back(nullptr);

  const char* clean_env[] = {"PATH=/sbin:/usr/sbin:/bin:/usr/bin", "LC_ALL=C", nullptr};
  pid_t pid = -1;
  const int rc = posix_spawn(&pid, path, &actions, nullptr, argv.data(), const_cast<char* const*>(clean_env));
  posix_spawn_file_actions_destroy(&actions);
  close(pipefd[1]);

  if (rc != 0) {
    close(pipefd[0]);
    return std::unexpected(std::string("Failed to start ") + path + ": " + std::strerror(rc));
  }

  CommandResult result;
  std::array<char, 4096> buf{};
  ssize_t n = 0;
  while ((n = read(pipefd[0], buf.data(), buf.size())) > 0) {
    result.output.append(buf.data(), static_cast<std::size_t>(n));
    if (result.output.size() > 512 * 1024) break;
  }
  close(pipefd[0]);

  int status = 0;
  while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
  if (WIFEXITED(status)) result.exit_code = WEXITSTATUS(status);
  else result.exit_code = 128;
  return result;
}

std::expected<void, std::string> run_checked(const char* path, const std::vector<std::string>& args) {
  auto res = run_program(path, args);
  if (!res) return std::unexpected(res.error());
  if (res->exit_code != 0) {
    std::string msg = std::string(path) + " failed (exit " + std::to_string(res->exit_code) + ")";
    if (!res->output.empty()) msg += ": " + res->output;
    return std::unexpected(msg);
  }
  return {};
}

std::expected<std::string, std::string> read_text_file_fd(int fd, const char* path) {
  std::string out;
  std::array<char, 4096> buf{};
  ssize_t n = 0;
  while ((n = read(fd, buf.data(), buf.size())) > 0) {
    out.append(buf.data(), static_cast<std::size_t>(n));
    if (out.size() > 512 * 1024) {
      return std::unexpected(std::string(path) + " exceeds 512 KiB limit");
    }
  }
  if (n < 0) {
    return std::unexpected(std::string("Read failed for ") + path + ": " + std::strerror(errno));
  }
  return out;
}

std::expected<std::string, std::string> read_text_file(const char* path, bool& exists) {
  const int fd = open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
  if (fd < 0) {
    if (errno == ENOENT) { exists = false; return std::string{}; }
    return std::unexpected(std::string("Cannot open ") + path + ": " + std::strerror(errno));
  }
  exists = true;
  auto out = read_text_file_fd(fd, path);
  close(fd);
  return out;
}

std::expected<void, std::string> enter_capsicum_read(int fd) {
#ifdef MIDNIGHT_HAVE_CAPSICUM
  cap_rights_t rights;
  cap_rights_init(&rights, CAP_READ, CAP_FSTAT);
  if (caph_rights_limit(fd, &rights) < 0 || caph_limit_stdio() < 0 || caph_enter() < 0) {
    return std::unexpected(std::string("Capsicum sandbox failed: ") + std::strerror(errno));
  }
#else
  (void)fd;
#endif
  return {};
}

std::expected<void, std::string> write_atomic_file(const char* path, std::string_view content, mode_t mode) {
  std::string tmpl = std::string(path) + ".XXXXXX";
  std::vector<char> buf(tmpl.begin(), tmpl.end());
  buf.push_back('\0');
  const int fd = mkstemp(buf.data());
  if (fd < 0) return std::unexpected(std::string("mkstemp failed: ") + std::strerror(errno));

  auto cleanup = [&]() {
    close(fd);
    unlink(buf.data());
  };

  if (fchmod(fd, mode) != 0) {
    const int err = errno;
    cleanup();
    return std::unexpected(std::string("fchmod failed: ") + std::strerror(err));
  }

  std::size_t written = 0;
  while (written < content.size()) {
    const ssize_t n = write(fd, content.data() + written, content.size() - written);
    if (n < 0) {
      if (errno == EINTR) continue;
      const int err = errno;
      cleanup();
      return std::unexpected(std::string("write failed: ") + std::strerror(err));
    }
    written += static_cast<std::size_t>(n);
  }
  fsync(fd);
  close(fd);

  if (rename(buf.data(), path) != 0) {
    const int err = errno;
    unlink(buf.data());
    return std::unexpected(std::string("rename failed: ") + std::strerror(err));
  }
  return {};
}

std::map<std::string, std::string> read_request() {
  std::map<std::string, std::string> kv;
  std::string line;
  while (std::getline(std::cin, line)) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (line.empty()) continue;
    const auto eq = line.find('=');
    if (eq == std::string::npos) continue;
    kv[line.substr(0, eq)] = line.substr(eq + 1);
  }
  return kv;
}

std::expected<void, std::string> handle_set_sound_unit(const std::map<std::string, std::string>& req) {
  const auto it = req.find("unit");
  if (it == req.end()) return std::unexpected("Missing sound unit");
  int unit = -1;
  const auto res = std::from_chars(it->second.data(), it->second.data() + it->second.size(), unit);
  if (res.ec != std::errc{} || res.ptr != it->second.data() + it->second.size() || unit < 0 || unit > 64) {
    return std::unexpected("Invalid sound unit");
  }

  if (auto r = run_checked("/sbin/sysctl", {"hw.snd.default_unit=" + std::to_string(unit)}); !r) return r;

  bool exists = false;
  auto content = read_text_file(kSysctlConfPath, exists);
  if (!content) return std::unexpected(content.error());

  std::string updated;
  bool replaced = false;
  std::istringstream iss(*content);
  std::string line;
  while (std::getline(iss, line)) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (line.starts_with("hw.snd.default_unit=")) {
      if (!replaced) {
        updated += "hw.snd.default_unit=" + std::to_string(unit) + "\n";
        replaced = true;
      }
    } else {
      updated += line + "\n";
    }
  }
  if (!replaced) updated += "hw.snd.default_unit=" + std::to_string(unit) + "\n";
  return write_atomic_file(kSysctlConfPath, updated, 0644);
}

std::expected<void, std::string> handle_bt_scan(const std::map<std::string, std::string>& req) {
  const auto it = req.find("node");
  if (it == req.end() || !midnight::is_valid_bt_node(it->second)) return std::unexpected("Invalid Bluetooth node");
  const std::string& node = it->second;

  auto inq = run_program("/usr/sbin/hccontrol", {"-n", node, "inquiry"});
  if (!inq) return std::unexpected(inq.error());
  if (inq->exit_code != 0) return std::unexpected("Bluetooth inquiry failed: " + inq->output);

  auto entries = midnight::parse_hccontrol_inquiry(inq->output);
  for (auto& entry : entries) {
    auto name_res = run_program("/usr/sbin/hccontrol", {"-n", node, "remote_name_request", entry.bd_addr});
    if (name_res && name_res->exit_code == 0) {
      entry.name = midnight::parse_hccontrol_remote_name(name_res->output);
    }
    std::cout << "addr=" << entry.bd_addr
              << "\tname_hex=" << midnight::hex_encode(entry.name) << '\n';
  }
  return {};
}

std::expected<void, std::string> handle_bt_list_paired() {
  const int fd = open(kHcsecdConfPath, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
  if (fd < 0) {
    if (errno == ENOENT) return {};
    return std::unexpected(std::string("Cannot open ") + kHcsecdConfPath + ": " + std::strerror(errno));
  }
  if (auto cap = enter_capsicum_read(fd); !cap) {
    close(fd);
    return cap;
  }
  auto content = read_text_file_fd(fd, kHcsecdConfPath);
  close(fd);
  if (!content) return std::unexpected(content.error());
  auto cfg = midnight::HcsecdConfig::parse(*content);
  if (!cfg) return std::unexpected(cfg.error());
  for (const auto& dev : cfg->devices()) {
    std::cout << "addr=" << dev.bd_addr
              << "\tname_hex=" << midnight::hex_encode(dev.name) << '\n';
  }
  return {};
}

std::expected<void, std::string> handle_bt_pair(const std::map<std::string, std::string>& req) {
  const auto node_it = req.find("node");
  const auto addr_it = req.find("addr");
  if (node_it == req.end() || !midnight::is_valid_bt_node(node_it->second))
    return std::unexpected("Invalid Bluetooth node");
  if (addr_it == req.end() || !midnight::is_valid_bd_addr(addr_it->second))
    return std::unexpected("Invalid Bluetooth address");

  std::string name;
  if (const auto n_it = req.find("name_hex"); n_it != req.end() && !n_it->second.empty()) {
    auto dec = midnight::hex_decode(n_it->second);
    if (!dec) return std::unexpected("Invalid name_hex");
    name = *dec;
  }

  std::string pin;
  if (const auto p_it = req.find("pin_hex"); p_it != req.end() && !p_it->second.empty()) {
    auto dec = midnight::hex_decode(p_it->second);
    if (!dec || !midnight::is_valid_bt_pin(*dec)) return std::unexpected("Invalid Bluetooth PIN");
    pin = *dec;
  }

  bool exists = false;
  auto content = read_text_file(kHcsecdConfPath, exists);
  if (!content) return std::unexpected(content.error());
  auto cfg = exists ? midnight::HcsecdConfig::parse(*content)
                    : std::expected<midnight::HcsecdConfig, std::string>(midnight::HcsecdConfig{});
  if (!cfg) return std::unexpected(cfg.error());

  if (auto up = cfg->upsert_device({addr_it->second, name, pin}); !up) return std::unexpected(up.error());
  if (auto wr = write_atomic_file(kHcsecdConfPath, cfg->serialize(), 0600); !wr) return std::unexpected(wr.error());

  (void)run_program("/usr/sbin/sysrc", {"hcsecd_enable=YES"});
  (void)run_program("/usr/sbin/service", {"hcsecd", "restart"});
  return run_checked("/usr/sbin/hccontrol", {"-n", node_it->second, "create_connection", addr_it->second});
}

std::expected<void, std::string> handle_bt_connect(const std::map<std::string, std::string>& req) {
  const auto node_it = req.find("node");
  const auto addr_it = req.find("addr");
  if (node_it == req.end() || !midnight::is_valid_bt_node(node_it->second))
    return std::unexpected("Invalid Bluetooth node");
  if (addr_it == req.end() || !midnight::is_valid_bd_addr(addr_it->second))
    return std::unexpected("Invalid Bluetooth address");
  return run_checked("/usr/sbin/hccontrol", {"-n", node_it->second, "create_connection", addr_it->second});
}

std::expected<void, std::string> handle_bt_disconnect(const std::map<std::string, std::string>& req) {
  const auto node_it = req.find("node");
  const auto addr_it = req.find("addr");
  if (node_it == req.end() || !midnight::is_valid_bt_node(node_it->second))
    return std::unexpected("Invalid Bluetooth node");
  if (addr_it == req.end() || !midnight::is_valid_bd_addr(addr_it->second))
    return std::unexpected("Invalid Bluetooth address");

  auto list = run_program("/usr/sbin/hccontrol", {"-n", node_it->second, "read_connection_list"});
  if (!list || list->exit_code != 0) return std::unexpected("Could not read Bluetooth connection list");
  const auto handle = midnight::parse_hccontrol_handle(list->output, addr_it->second);
  if (!handle) return std::unexpected("Device is not currently connected");
  return run_checked("/usr/sbin/hccontrol", {"-n", node_it->second, "disconnect", std::to_string(*handle)});
}

std::expected<void, std::string> handle_bt_unpair(const std::map<std::string, std::string>& req) {
  const auto addr_it = req.find("addr");
  if (addr_it == req.end() || !midnight::is_valid_bd_addr(addr_it->second))
    return std::unexpected("Invalid Bluetooth address");

  bool exists = false;
  auto content = read_text_file(kHcsecdConfPath, exists);
  if (!content) return std::unexpected(content.error());
  if (!exists) return {};
  auto cfg = midnight::HcsecdConfig::parse(*content);
  if (!cfg) return std::unexpected(cfg.error());
  if (!cfg->remove_device(addr_it->second)) return {};
  if (auto wr = write_atomic_file(kHcsecdConfPath, cfg->serialize(), 0600); !wr) return std::unexpected(wr.error());
  (void)run_program("/usr/sbin/service", {"hcsecd", "restart"});
  return {};
}

}  // namespace

int main() {
  if (geteuid() != 0) {
    std::cerr << "midnightbsd-device-helper must run as root\n";
    return 1;
  }

  const auto req = read_request();
  const auto action_it = req.find("action");
  if (action_it == req.end()) {
    std::cerr << "Missing action\n";
    return 2;
  }

  std::expected<void, std::string> result;
  const std::string& action = action_it->second;
  if (action == "set-sound-unit") result = handle_set_sound_unit(req);
  else if (action == "bt-scan") result = handle_bt_scan(req);
  else if (action == "bt-list-paired") result = handle_bt_list_paired();
  else if (action == "bt-pair") result = handle_bt_pair(req);
  else if (action == "bt-connect") result = handle_bt_connect(req);
  else if (action == "bt-disconnect") result = handle_bt_disconnect(req);
  else if (action == "bt-unpair") result = handle_bt_unpair(req);
  else result = std::unexpected("Unknown action");

  if (!result) {
    std::cerr << result.error() << '\n';
    return 1;
  }
  return 0;
}
