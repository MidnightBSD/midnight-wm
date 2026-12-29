// Copyright (c) 2026 Lucas Holt
// SPDX-License-Identifier: BSD-2-Clause
#pragma once

#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace midnight {

enum class WifiSecurity { open, wep, wpa, wpa2 };

struct WifiScanResult {
  std::string ssid;
  std::string bssid;
  int channel{};
  int signal_dbm{};
  int noise_dbm{};
  WifiSecurity security{WifiSecurity::open};
  bool operator==(const WifiScanResult&) const = default;
};

struct WifiNetworkEntry {
  std::string ssid;
  std::string psk;
  bool open{false};
  bool hidden{false};
  bool operator==(const WifiNetworkEntry&) const = default;
};

class WpaSupplicantConfig {
 public:
  static std::expected<WpaSupplicantConfig, std::string> parse(std::string_view content);
  std::string serialize() const;

  std::vector<WifiNetworkEntry> networks() const;
  std::expected<void, std::string> upsert_network(const WifiNetworkEntry& entry);
  bool remove_network(std::string_view ssid);

 private:
  struct Block {
    std::optional<WifiNetworkEntry> managed;
    std::string raw;
  };
  std::vector<std::string> header_lines_;
  std::vector<Block> blocks_;
};

bool is_valid_interface_name(std::string_view name);
bool is_valid_ipv4(std::string_view address);
bool is_valid_ipv6(std::string_view address);
bool is_valid_ip(std::string_view address);
bool is_valid_ipv6_prefixlen(std::string_view prefix);
bool is_valid_netmask(std::string_view netmask);
bool is_valid_country_code(std::string_view code);
bool is_valid_ssid(std::string_view ssid);
bool is_valid_wpa_psk(std::string_view psk);

std::string hex_encode(std::string_view input);
std::expected<std::string, std::string> hex_decode(std::string_view hex);

std::vector<WifiScanResult> parse_wifi_scan(std::string_view output);
std::vector<std::string> parse_wlan_devices(std::string_view sysctl_value);

}  // namespace midnight
