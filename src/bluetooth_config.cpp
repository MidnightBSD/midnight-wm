// Copyright (c) 2026 Lucas Holt
// SPDX-License-Identifier: BSD-2-Clause
#include "bluetooth_config.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <sstream>

namespace midnight {
namespace {

std::string trim(std::string_view sv) {
  while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.front()))) sv.remove_prefix(1);
  while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.back()))) sv.remove_suffix(1);
  return std::string(sv);
}

std::string escape_quoted(std::string_view s) {
  std::string out;
  out.reserve(s.size() + 4);
  for (char c : s) {
    if (c == '\\' || c == '"') out.push_back('\\');
    out.push_back(c);
  }
  return out;
}

std::expected<std::string, std::string> unescape_quoted(std::string_view s) {
  if (s.size() < 2 || s.front() != '"' || s.back() != '"') return std::unexpected("Expected quoted string");
  std::string out;
  for (std::size_t i = 1; i + 1 < s.size(); ++i) {
    if (s[i] == '\\' && i + 2 < s.size()) {
      ++i;
      out.push_back(s[i]);
    } else {
      out.push_back(s[i]);
    }
  }
  return out;
}

std::string format_hcsecd_block(const HcsecdDevice& dev) {
  std::string out = "device {\n";
  out += "\tbdaddr\t" + dev.bd_addr + ";\n";
  if (!dev.name.empty()) out += "\tname\t\"" + escape_quoted(dev.name) + "\";\n";
  out += "\tkey\tnokey;\n";
  if (dev.pin.empty()) out += "\tpin\tnopin;\n";
  else out += "\tpin\t\"" + escape_quoted(dev.pin) + "\";\n";
  out += "}";
  return out;
}

std::optional<HcsecdDevice> try_parse_hcsecd_block(std::string_view block) {
  HcsecdDevice dev;
  bool has_addr = false;
  bool has_custom_key = false;

  std::istringstream iss{std::string(block)};
  std::string line;
  while (std::getline(iss, line)) {
    std::string t = trim(line);
    if (t.empty() || t.front() == '#' || t == "device {" || t == "}") continue;
    if (!t.empty() && t.back() == ';') t.pop_back();
    t = trim(t);

    std::size_t sep = 0;
    while (sep < t.size() && !std::isspace(static_cast<unsigned char>(t[sep]))) ++sep;
    if (sep == 0 || sep >= t.size()) continue;
    const std::string key = t.substr(0, sep);
    const std::string val = trim(std::string_view(t).substr(sep));

    if (key == "bdaddr") {
      if (!is_valid_bd_addr(val)) return std::nullopt;
      dev.bd_addr = val;
      has_addr = true;
    } else if (key == "name") {
      if (auto parsed = unescape_quoted(val)) dev.name = *parsed;
    } else if (key == "pin") {
      if (val == "nopin") dev.pin.clear();
      else if (auto parsed = unescape_quoted(val)) dev.pin = *parsed;
      else return std::nullopt;
    } else if (key == "key") {
      if (val != "nokey") has_custom_key = true;
    }
  }
  if (!has_addr || has_custom_key) return std::nullopt;
  return dev;
}

}  // namespace

bool is_valid_bd_addr(std::string_view addr) {
  if (addr.size() != 17) return false;
  for (std::size_t i = 0; i < 17; ++i) {
    if ((i % 3) == 2) {
      if (addr[i] != ':') return false;
    } else {
      if (!std::isxdigit(static_cast<unsigned char>(addr[i]))) return false;
    }
  }
  return true;
}

bool is_valid_bt_node(std::string_view node) {
  if (node.empty() || node.size() > 31 || !node.ends_with("hci")) return false;
  return std::ranges::all_of(node, [](unsigned char c) { return std::isalnum(c) || c == '_'; });
}

bool is_valid_bt_pin(std::string_view pin) {
  if (pin.size() > 16) return false;
  return std::ranges::all_of(pin, [](unsigned char c) { return c >= 0x20 && c <= 0x7e; });
}

std::expected<HcsecdConfig, std::string> HcsecdConfig::parse(std::string_view content) {
  HcsecdConfig cfg;
  bool in_block = false;
  int depth = 0;
  std::string current;

  std::istringstream iss{std::string(content)};
  std::string line;
  while (std::getline(iss, line)) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    const std::string t = trim(line);
    if (!in_block) {
      if (t.starts_with("device") && t.find('{') != std::string::npos) {
        in_block = true;
        depth = 1;
        current = line;
        if (t.find('}') != std::string::npos) {
          in_block = false;
          depth = 0;
          cfg.blocks_.push_back(Block{try_parse_hcsecd_block(current), current});
        }
      } else {
        cfg.header_lines_.push_back(line);
      }
    } else {
      current += '\n' + line;
      for (char c : line) {
        if (c == '#') break;
        if (c == '{') ++depth;
        else if (c == '}') --depth;
      }
      if (depth <= 0) {
        in_block = false;
        depth = 0;
        cfg.blocks_.push_back(Block{try_parse_hcsecd_block(current), current});
      }
    }
  }
  if (in_block) return std::unexpected("Unterminated device {} block in hcsecd.conf");
  return cfg;
}

std::string HcsecdConfig::serialize() const {
  std::string out;
  for (const auto& line : header_lines_) out += line + '\n';
  for (const auto& block : blocks_) {
    if (!out.empty() && out.back() != '\n') out += '\n';
    if (block.managed) out += format_hcsecd_block(*block.managed);
    else out += block.raw;
    out += '\n';
  }
  return out;
}

std::vector<HcsecdDevice> HcsecdConfig::devices() const {
  std::vector<HcsecdDevice> res;
  for (const auto& b : blocks_) {
    if (b.managed) res.push_back(*b.managed);
  }
  return res;
}

std::expected<void, std::string> HcsecdConfig::upsert_device(const HcsecdDevice& dev) {
  if (!is_valid_bd_addr(dev.bd_addr)) return std::unexpected("Invalid Bluetooth BD_ADDR");
  if (!is_valid_bt_pin(dev.pin)) return std::unexpected("Invalid Bluetooth PIN");
  for (auto& b : blocks_) {
    if (b.managed && b.managed->bd_addr == dev.bd_addr) {
      b.managed = dev;
      b.raw.clear();
      return {};
    }
  }
  blocks_.push_back(Block{dev, {}});
  return {};
}

bool HcsecdConfig::remove_device(std::string_view bd_addr) {
  const auto before = blocks_.size();
  std::erase_if(blocks_, [&](const Block& b) { return b.managed && b.managed->bd_addr == bd_addr; });
  return blocks_.size() != before;
}

std::vector<BluetoothScanEntry> parse_hccontrol_inquiry(std::string_view output) {
  std::vector<BluetoothScanEntry> results;
  std::istringstream iss{std::string(output)};
  std::string line;
  while (std::getline(iss, line)) {
    const auto pos = line.find("BD_ADDR:");
    if (pos == std::string::npos) continue;
    const std::string addr = trim(std::string_view(line).substr(pos + 8));
    if (!is_valid_bd_addr(addr)) continue;
    const bool seen = std::ranges::any_of(results, [&](const auto& e) { return e.bd_addr == addr; });
    if (!seen) results.push_back(BluetoothScanEntry{addr, {}});
  }
  return results;
}

std::string parse_hccontrol_remote_name(std::string_view output) {
  std::istringstream iss{std::string(output)};
  std::string line;
  while (std::getline(iss, line)) {
    const auto pos = line.find("Name:");
    if (pos != std::string::npos) return trim(std::string_view(line).substr(pos + 5));
  }
  return {};
}

std::optional<int> parse_hccontrol_handle(std::string_view connection_list, std::string_view bd_addr) {
  std::istringstream iss{std::string(connection_list)};
  std::string line;
  while (std::getline(iss, line)) {
    if (line.find(bd_addr) == std::string::npos) continue;
    std::istringstream fields(line);
    std::string addr_tok, handle_tok;
    if (!(fields >> addr_tok >> handle_tok)) continue;
    int handle = -1;
    const auto res = std::from_chars(handle_tok.data(), handle_tok.data() + handle_tok.size(), handle);
    if (res.ec == std::errc{} && res.ptr == handle_tok.data() + handle_tok.size() && handle >= 0) {
      return handle;
    }
  }
  return std::nullopt;
}

}  // namespace midnight
