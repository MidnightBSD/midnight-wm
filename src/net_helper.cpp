// Copyright (c) 2026 Lucas Holt
// SPDX-License-Identifier: BSD-2-Clause

#include "network_config.hpp"

#include <fcntl.h>
#include <net/if.h>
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
#include <cstdlib>
#include <cstring>
#include <expected>
#include <fstream>
#include <iostream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

namespace {

constexpr const char* kWpaSupplicantPath = "/etc/wpa_supplicant.conf";
constexpr const char* kResolvConfPath = "/etc/resolv.conf";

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

std::expected<void, std::string> handle_scan(const std::map<std::string, std::string>& req) {
  const auto it = req.find("interface");
  if (it == req.end() || !midnight::is_valid_interface_name(it->second))
    return std::unexpected("Invalid interface name");
  const std::string& iface = it->second;

  // Bring interface up if needed, then trigger scan; ignore scan exit code if cached list works.
  (void)run_program("/sbin/ifconfig", {iface, "up"});
  (void)run_program("/sbin/ifconfig", {iface, "scan"});
  auto list = run_program("/sbin/ifconfig", {"-v", iface, "list", "scan"});
  if (!list) return std::unexpected(list.error());
  if (list->exit_code != 0) return std::unexpected("ifconfig list scan failed: " + list->output);

  const auto results = midnight::parse_wifi_scan(list->output);
  for (const auto& r : results) {
    const char* sec = "OPEN";
    switch (r.security) {
      case midnight::WifiSecurity::wpa2: sec = "WPA2"; break;
      case midnight::WifiSecurity::wpa: sec = "WPA"; break;
      case midnight::WifiSecurity::wep: sec = "WEP"; break;
      case midnight::WifiSecurity::open: sec = "OPEN"; break;
    }
    std::cout << "ssid_hex=" << midnight::hex_encode(r.ssid)
              << "\tbssid=" << r.bssid
              << "\tchannel=" << r.channel
              << "\tsignal=" << r.signal_dbm
              << "\tnoise=" << r.noise_dbm
              << "\tsecurity=" << sec << '\n';
  }
  return {};
}

std::expected<void, std::string> handle_list_saved() {
  const int fd = open(kWpaSupplicantPath, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
  if (fd < 0) {
    if (errno == ENOENT) return {};
    return std::unexpected(std::string("Cannot open ") + kWpaSupplicantPath + ": " + std::strerror(errno));
  }
  if (auto cap = enter_capsicum_read(fd); !cap) {
    close(fd);
    return cap;
  }
  auto content = read_text_file_fd(fd, kWpaSupplicantPath);
  close(fd);
  if (!content) return std::unexpected(content.error());
  auto cfg = midnight::WpaSupplicantConfig::parse(*content);
  if (!cfg) return std::unexpected(cfg.error());
  for (const auto& net : cfg->networks()) {
    std::cout << "ssid_hex=" << midnight::hex_encode(net.ssid)
              << "\topen=" << (net.open ? "1" : "0")
              << "\thidden=" << (net.hidden ? "1" : "0") << '\n';
  }
  return {};
}

std::expected<void, std::string> handle_connect_wifi(const std::map<std::string, std::string>& req) {
  const auto iface_it = req.find("interface");
  if (iface_it == req.end() || !midnight::is_valid_interface_name(iface_it->second))
    return std::unexpected("Invalid interface name");
  const std::string& iface = iface_it->second;

  const auto ssid_it = req.find("ssid_hex");
  if (ssid_it == req.end()) return std::unexpected("Missing ssid_hex");
  auto ssid = midnight::hex_decode(ssid_it->second);
  if (!ssid || !midnight::is_valid_ssid(*ssid)) return std::unexpected("Invalid SSID");

  const bool is_open = req.contains("open") && req.at("open") == "1";
  const bool is_hidden = req.contains("hidden") && req.at("hidden") == "1";
  std::string psk;
  if (!is_open) {
    const auto psk_it = req.find("psk_hex");
    if (psk_it == req.end()) return std::unexpected("Missing psk_hex");
    auto decoded = midnight::hex_decode(psk_it->second);
    if (!decoded || !midnight::is_valid_wpa_psk(*decoded))
      return std::unexpected("Passphrase must be 8 to 63 printable ASCII characters");
    psk = *decoded;
  }

  std::string country;
  if (const auto c_it = req.find("country"); c_it != req.end()) {
    if (!midnight::is_valid_country_code(c_it->second)) return std::unexpected("Invalid country code");
    country = c_it->second;
  }

  std::string parent;
  if (const auto p_it = req.find("parent"); p_it != req.end() && !p_it->second.empty()) {
    if (!midnight::is_valid_interface_name(p_it->second)) return std::unexpected("Invalid parent device");
    parent = p_it->second;
  }

  bool exists = false;
  auto content = read_text_file(kWpaSupplicantPath, exists);
  if (!content) return std::unexpected(content.error());
  auto cfg = exists ? midnight::WpaSupplicantConfig::parse(*content)
                    : std::expected<midnight::WpaSupplicantConfig, std::string>(midnight::WpaSupplicantConfig{});
  if (!cfg) return std::unexpected(cfg.error());

  if (auto up = cfg->upsert_network({.ssid = *ssid, .psk = psk, .open = is_open, .hidden = is_hidden}); !up)
    return std::unexpected(up.error());

  if (auto wr = write_atomic_file(kWpaSupplicantPath, cfg->serialize(), 0600); !wr)
    return std::unexpected(wr.error());

  if (!parent.empty()) {
    if (auto r = run_checked("/usr/sbin/sysrc", {"wlans_" + parent + "=" + iface}); !r) return r;
  }
  if (!country.empty()) {
    if (auto r = run_checked("/usr/sbin/sysrc", {"create_args_" + iface + "=country " + country}); !r) return r;
  }

  const bool dhcp = !req.contains("dhcp") || req.at("dhcp") != "0";
  if (dhcp) {
    if (auto r = run_checked("/usr/sbin/sysrc", {"ifconfig_" + iface + "=WPA DHCP"}); !r) return r;
  } else {
    const auto ip_it = req.find("ip");
    const auto mask_it = req.find("netmask");
    const auto gw_it = req.find("gateway");
    if (ip_it == req.end() || !midnight::is_valid_ipv4(ip_it->second)) return std::unexpected("Invalid IPv4 address");
    if (mask_it == req.end() || !midnight::is_valid_netmask(mask_it->second)) return std::unexpected("Invalid netmask");
    if (gw_it != req.end() && !gw_it->second.empty() && !midnight::is_valid_ipv4(gw_it->second))
      return std::unexpected("Invalid gateway address");
    if (auto r = run_checked("/usr/sbin/sysrc",
            {"ifconfig_" + iface + "=WPA inet " + ip_it->second + " netmask " + mask_it->second});
        !r)
      return r;
    if (gw_it != req.end() && !gw_it->second.empty()) {
      if (auto r = run_checked("/usr/sbin/sysrc", {"defaultrouter=" + gw_it->second}); !r) return r;
    }
  }

  // Try fast wpa_cli reconfigure first if DHCP; otherwise full netif restart.
  bool reconfigured = false;
  if (dhcp) {
    auto wpa = run_program("/usr/sbin/wpa_cli", {"-i", iface, "reconfigure"});
    if (wpa && wpa->exit_code == 0) {
      (void)run_program("/usr/sbin/wpa_cli", {"-i", iface, "reassociate"});
      reconfigured = true;
    }
  }
  if (!reconfigured) {
    if (auto r = run_checked("/usr/sbin/service", {"netif", "restart", iface}); !r) return r;
    if (!dhcp) (void)run_program("/usr/sbin/service", {"routing", "restart"});
  }
  return {};
}

std::expected<void, std::string> handle_forget_wifi(const std::map<std::string, std::string>& req) {
  const auto ssid_it = req.find("ssid_hex");
  if (ssid_it == req.end()) return std::unexpected("Missing ssid_hex");
  auto ssid = midnight::hex_decode(ssid_it->second);
  if (!ssid || !midnight::is_valid_ssid(*ssid)) return std::unexpected("Invalid SSID");

  bool exists = false;
  auto content = read_text_file(kWpaSupplicantPath, exists);
  if (!content) return std::unexpected(content.error());
  if (!exists) return {};
  auto cfg = midnight::WpaSupplicantConfig::parse(*content);
  if (!cfg) return std::unexpected(cfg.error());

  if (!cfg->remove_network(*ssid)) return {};
  if (auto wr = write_atomic_file(kWpaSupplicantPath, cfg->serialize(), 0600); !wr)
    return std::unexpected(wr.error());

  if (const auto iface_it = req.find("interface");
      iface_it != req.end() && midnight::is_valid_interface_name(iface_it->second)) {
    (void)run_program("/usr/sbin/wpa_cli", {"-i", iface_it->second, "reconfigure"});
  }
  return {};
}

std::expected<void, std::string> handle_set_interface(const std::map<std::string, std::string>& req) {
  const auto iface_it = req.find("interface");
  if (iface_it == req.end() || !midnight::is_valid_interface_name(iface_it->second))
    return std::unexpected("Invalid interface name");
  const std::string& iface = iface_it->second;
  const bool is_wifi = req.contains("is_wifi") && req.at("is_wifi") == "1";
  const bool dhcp = !req.contains("dhcp") || req.at("dhcp") != "0";
  const std::string prefix = is_wifi ? "WPA " : "";
  const std::string ipv6_mode = req.contains("ipv6_mode") ? req.at("ipv6_mode") : "disabled";

  if (dhcp) {
    if (auto r = run_checked("/usr/sbin/sysrc", {"ifconfig_" + iface + "=" + prefix + "DHCP"}); !r) return r;
    (void)run_program("/usr/sbin/sysrc", {"-x", "defaultrouter"});
  } else {
    const auto ip_it = req.find("ip");
    const auto mask_it = req.find("netmask");
    const auto gw_it = req.find("gateway");
    const auto dns_it = req.find("dns");
    if (ip_it == req.end() || !midnight::is_valid_ipv4(ip_it->second)) return std::unexpected("Invalid IPv4 address");
    if (mask_it == req.end() || !midnight::is_valid_netmask(mask_it->second)) return std::unexpected("Invalid netmask");
    if (gw_it != req.end() && !gw_it->second.empty() && !midnight::is_valid_ipv4(gw_it->second))
      return std::unexpected("Invalid IPv4 gateway address");
    if (dns_it != req.end() && !dns_it->second.empty() && !midnight::is_valid_ip(dns_it->second))
      return std::unexpected("Invalid DNS server address");

    if (auto r = run_checked("/usr/sbin/sysrc",
            {"ifconfig_" + iface + "=" + prefix + "inet " + ip_it->second + " netmask " + mask_it->second});
        !r)
      return r;
    if (gw_it != req.end() && !gw_it->second.empty()) {
      if (auto r = run_checked("/usr/sbin/sysrc", {"defaultrouter=" + gw_it->second}); !r) return r;
    }
    if (dns_it != req.end() && !dns_it->second.empty()) {
      const std::string resolv = "nameserver " + dns_it->second + "\n";
      if (auto wr = write_atomic_file(kResolvConfPath, resolv, 0644); !wr) return wr;
    }
  }

  if (ipv6_mode == "disabled") {
    (void)run_program("/usr/sbin/sysrc", {"-x", "ifconfig_" + iface + "_ipv6"});
    (void)run_program("/usr/sbin/sysrc", {"-x", "ipv6_defaultrouter"});
  } else if (ipv6_mode == "auto") {
    if (auto r = run_checked("/usr/sbin/sysrc", {"ifconfig_" + iface + "_ipv6=inet6 accept_rtadv"}); !r) return r;
    (void)run_program("/usr/sbin/sysrc", {"-x", "ipv6_defaultrouter"});
  } else if (ipv6_mode == "static") {
    const auto v6_it = req.find("ipv6_ip");
    const auto v6_pfx_it = req.find("ipv6_prefix");
    const auto v6_gw_it = req.find("ipv6_gw");
    const auto dns_it = req.find("dns");
    if (v6_it == req.end() || !midnight::is_valid_ipv6(v6_it->second))
      return std::unexpected("Invalid IPv6 address");
    const std::string pfx = (v6_pfx_it != req.end() && !v6_pfx_it->second.empty()) ? v6_pfx_it->second : "64";
    if (!midnight::is_valid_ipv6_prefixlen(pfx))
      return std::unexpected("Invalid IPv6 prefix length (1-128)");
    if (v6_gw_it != req.end() && !v6_gw_it->second.empty() && !midnight::is_valid_ipv6(v6_gw_it->second))
      return std::unexpected("Invalid IPv6 gateway address");
    if (dns_it != req.end() && !dns_it->second.empty() && !midnight::is_valid_ip(dns_it->second))
      return std::unexpected("Invalid DNS server address");

    if (auto r = run_checked("/usr/sbin/sysrc",
            {"ifconfig_" + iface + "_ipv6=inet6 " + v6_it->second + " prefixlen " + pfx});
        !r)
      return r;
    if (v6_gw_it != req.end() && !v6_gw_it->second.empty()) {
      if (auto r = run_checked("/usr/sbin/sysrc", {"ipv6_defaultrouter=" + v6_gw_it->second}); !r) return r;
    } else {
      (void)run_program("/usr/sbin/sysrc", {"-x", "ipv6_defaultrouter"});
    }
    if (dhcp && dns_it != req.end() && !dns_it->second.empty()) {
      const std::string resolv = "nameserver " + dns_it->second + "\n";
      if (auto wr = write_atomic_file(kResolvConfPath, resolv, 0644); !wr) return wr;
    }
  } else {
    return std::unexpected("Invalid IPv6 mode");
  }

  if (auto r = run_checked("/usr/sbin/service", {"netif", "restart", iface}); !r) return r;
#if defined(__MidnightBSD__) || defined(__FreeBSD__)
  if (ipv6_mode == "auto") {
    const char* rtsol_path = access("/sbin/rtsol", X_OK) == 0 ? "/sbin/rtsol" : "/usr/sbin/rtsol";
    (void)run_program(rtsol_path, {iface});
  }
#endif
  if (!dhcp || ipv6_mode == "static") (void)run_program("/usr/sbin/service", {"routing", "restart"});
  return {};
}

}  // namespace

int main() {
  if (geteuid() != 0) {
    std::cerr << "midnightbsd-net-helper must run as root\n";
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
  if (action == "scan") result = handle_scan(req);
  else if (action == "list-saved") result = handle_list_saved();
  else if (action == "connect-wifi") result = handle_connect_wifi(req);
  else if (action == "forget-wifi") result = handle_forget_wifi(req);
  else if (action == "set-interface") result = handle_set_interface(req);
  else result = std::unexpected("Unknown action");

  if (!result) {
    std::cerr << result.error() << '\n';
    return 1;
  }
  return 0;
}
