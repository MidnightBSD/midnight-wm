// Copyright (c) 2026 Lucas Holt
// SPDX-License-Identifier: BSD-2-Clause
#pragma once

#include <expected>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace midnight {

struct BluetoothScanEntry {
  std::string bd_addr;
  std::string name;
  bool operator==(const BluetoothScanEntry&) const = default;
};

struct HcsecdDevice {
  std::string bd_addr;
  std::string name;
  std::string pin;  // empty => nopin
  bool operator==(const HcsecdDevice&) const = default;
};

class HcsecdConfig {
 public:
  static std::expected<HcsecdConfig, std::string> parse(std::string_view content);
  std::string serialize() const;

  std::vector<HcsecdDevice> devices() const;
  std::expected<void, std::string> upsert_device(const HcsecdDevice& dev);
  bool remove_device(std::string_view bd_addr);

 private:
  struct Block {
    std::optional<HcsecdDevice> managed;
    std::string raw;
  };
  std::vector<std::string> header_lines_;
  std::vector<Block> blocks_;
};

bool is_valid_bd_addr(std::string_view addr);
bool is_valid_bt_node(std::string_view node);
bool is_valid_bt_pin(std::string_view pin);

std::vector<BluetoothScanEntry> parse_hccontrol_inquiry(std::string_view output);
std::string parse_hccontrol_remote_name(std::string_view output);
std::optional<int> parse_hccontrol_handle(std::string_view connection_list, std::string_view bd_addr);

struct BluetoothPrefs {
  std::string preferred_adapter;
  std::vector<std::string> auto_connect_addrs;
  bool operator==(const BluetoothPrefs&) const = default;
};

std::filesystem::path default_bluetooth_config_path();
std::expected<BluetoothPrefs, std::string> load_bluetooth_prefs(
    const std::filesystem::path& path = default_bluetooth_config_path());
std::expected<void, std::string> save_bluetooth_prefs(
    const BluetoothPrefs& prefs,
    const std::filesystem::path& path = default_bluetooth_config_path());

}  // namespace midnight
