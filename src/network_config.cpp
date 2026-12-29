// Copyright (c) 2026 Lucas Holt
// SPDX-License-Identifier: BSD-2-Clause
#include "network_config.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>

#include <algorithm>
#include <cctype>
#include <charconv>
#include <map>
#include <sstream>

namespace midnight {
namespace {

std::string trim(std::string_view sv) {
  while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.front()))) sv.remove_prefix(1);
  while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.back()))) sv.remove_suffix(1);
  return std::string(sv);
}

std::string escape_wpa_quoted(std::string_view text) {
  std::string out;
  out.reserve(text.size() + 4);
  for (char c : text) {
    if (c == '\\' || c == '"') out.push_back('\\');
    out.push_back(c);
  }
  return out;
}

std::expected<std::string, std::string> unescape_wpa_quoted(std::string_view quoted) {
  if (quoted.size() < 2 || quoted.front() != '"' || quoted.back() != '"')
    return std::unexpected("Expected quoted string");
  std::string out;
  out.reserve(quoted.size() - 2);
  for (std::size_t i = 1; i + 1 < quoted.size(); ++i) {
    if (quoted[i] == '\\' && i + 2 < quoted.size()) {
      ++i;
      out.push_back(quoted[i]);
    } else {
      out.push_back(quoted[i]);
    }
  }
  return out;
}

bool is_hex_64(std::string_view s) {
  if (s.size() != 64) return false;
  return std::ranges::all_of(s, [](unsigned char c) { return std::isxdigit(c) != 0; });
}

std::string format_managed_block(const WifiNetworkEntry& entry) {
  std::string out = "network={\n";
  out += "\tssid=\"" + escape_wpa_quoted(entry.ssid) + "\"\n";
  if (entry.hidden) out += "\tscan_ssid=1\n";
  if (entry.open) {
    out += "\tkey_mgmt=NONE\n";
  } else if (is_hex_64(entry.psk)) {
    out += "\tpsk=" + entry.psk + "\n";
  } else {
    out += "\tpsk=\"" + escape_wpa_quoted(entry.psk) + "\"\n";
  }
  out += "}";
  return out;
}

std::optional<WifiNetworkEntry> try_parse_network_block(std::string_view block) {
  WifiNetworkEntry entry;
  bool has_ssid = false;
  bool has_psk = false;
  bool is_enterprise = false;
  bool unsupported_key = false;

  std::size_t pos = 0;
  while (pos < block.size()) {
    const std::size_t end = block.find('\n', pos);
    const std::string line = trim(end == std::string_view::npos ? block.substr(pos) : block.substr(pos, end - pos));
    pos = (end == std::string_view::npos) ? block.size() : end + 1;

    if (line.empty() || line.front() == '#') continue;
    if (line == "network={" || line == "}") continue;

    const std::size_t eq = line.find('=');
    if (eq == std::string::npos) continue;
    const std::string key = trim(std::string_view(line).substr(0, eq));
    const std::string val = trim(std::string_view(line).substr(eq + 1));

    if (key == "ssid") {
      auto parsed = unescape_wpa_quoted(val);
      if (!parsed) return std::nullopt;
      entry.ssid = *parsed;
      has_ssid = true;
    } else if (key == "psk") {
      if (!val.empty() && val.front() == '"') {
        auto parsed = unescape_wpa_quoted(val);
        if (!parsed) return std::nullopt;
        entry.psk = *parsed;
      } else if (is_hex_64(val)) {
        entry.psk = val;
      } else {
        return std::nullopt;
      }
      has_psk = true;
    } else if (key == "key_mgmt") {
      if (val == "NONE") entry.open = true;
      else if (val == "WPA-PSK" || val == "WPA-PSK-SHA256" || val == "SAE") entry.open = false;
      else is_enterprise = true;
    } else if (key == "scan_ssid") {
      entry.hidden = (val == "1");
    } else if (key == "eap" || key == "identity" || key == "ca_cert" || key == "client_cert") {
      is_enterprise = true;
    } else if (key == "priority" || key == "proto" || key == "pairwise" || key == "group") {
      // Preserve blocks with custom crypto/priority settings as raw to avoid losing fields.
      unsupported_key = true;
    }
  }

  if (is_enterprise || unsupported_key || !has_ssid) return std::nullopt;
  if (!entry.open && !has_psk) return std::nullopt;
  return entry;
}

bool is_bssid(std::string_view token) {
  if (token.size() != 17) return false;
  for (std::size_t i = 0; i < 17; ++i) {
    if ((i % 3) == 2) {
      if (token[i] != ':') return false;
    } else {
      if (!std::isxdigit(static_cast<unsigned char>(token[i]))) return false;
    }
  }
  return true;
}

int parse_int_prefix(std::string_view s, int fallback = 0) {
  int value = fallback;
  std::from_chars(s.data(), s.data() + s.size(), value);
  return value;
}

}  // namespace

bool is_valid_interface_name(std::string_view name) {
  if (name.empty() || name.size() > 15) return false;
  if (name.front() < 'a' || name.front() > 'z') return false;
  return std::ranges::all_of(name, [](char c) {
    return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
  });
}

bool is_valid_ipv4(std::string_view address) {
  if (address.empty() || address.size() > INET_ADDRSTRLEN) return false;
  std::string copy(address);
  in_addr out{};
  return inet_pton(AF_INET, copy.c_str(), &out) == 1;
}

bool is_valid_ipv6(std::string_view address) {
  if (address.empty() || address.size() >= INET6_ADDRSTRLEN) return false;
  std::string copy(address);
  in6_addr out{};
  return inet_pton(AF_INET6, copy.c_str(), &out) == 1;
}

bool is_valid_ip(std::string_view address) {
  return is_valid_ipv4(address) || is_valid_ipv6(address);
}

bool is_valid_ipv6_prefixlen(std::string_view prefix) {
  const int val = parse_int_prefix(prefix, -1);
  if (val < 1 || val > 128) return false;
  return std::to_string(val) == prefix;
}

bool is_valid_netmask(std::string_view netmask) {
  if (!is_valid_ipv4(netmask)) return false;
  std::string copy(netmask);
  in_addr out{};
  if (inet_pton(AF_INET, copy.c_str(), &out) != 1) return false;
  const std::uint32_t host = ntohl(out.s_addr);
  if (host == 0) return false;
  // Valid netmask has contiguous leading 1s followed by 0s.
  const std::uint32_t inv = ~host;
  return (inv & (inv + 1)) == 0;
}

bool is_valid_country_code(std::string_view code) {
  if (code.empty()) return true;
  if (code.size() != 2) return false;
  return (code[0] >= 'A' && code[0] <= 'Z') && (code[1] >= 'A' && code[1] <= 'Z');
}

bool is_valid_ssid(std::string_view ssid) {
  if (ssid.empty() || ssid.size() > 32) return false;
  return std::ranges::none_of(ssid, [](unsigned char c) { return c == 0 || c == '\r' || c == '\n'; });
}

bool is_valid_wpa_psk(std::string_view psk) {
  if (is_hex_64(psk)) return true;
  if (psk.size() < 8 || psk.size() > 63) return false;
  return std::ranges::all_of(psk, [](unsigned char c) { return c >= 0x20 && c <= 0x7e; });
}

std::string hex_encode(std::string_view input) {
  constexpr char digits[] = "0123456789abcdef";
  std::string out;
  out.reserve(input.size() * 2);
  for (unsigned char c : input) {
    out.push_back(digits[c >> 4]);
    out.push_back(digits[c & 0x0f]);
  }
  return out;
}

std::expected<std::string, std::string> hex_decode(std::string_view hex) {
  if ((hex.size() % 2) != 0) return std::unexpected("Invalid hex length");
  std::string out;
  out.reserve(hex.size() / 2);
  auto nibble = [](char c) -> int {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
  };
  for (std::size_t i = 0; i < hex.size(); i += 2) {
    const int hi = nibble(hex[i]);
    const int lo = nibble(hex[i + 1]);
    if (hi < 0 || lo < 0) return std::unexpected("Invalid hex character");
    out.push_back(static_cast<char>((hi << 4) | lo));
  }
  return out;
}

std::expected<WpaSupplicantConfig, std::string> WpaSupplicantConfig::parse(std::string_view content) {
  WpaSupplicantConfig config;
  bool in_block = false;
  int brace_depth = 0;
  std::string current_block;

  std::size_t pos = 0;
  while (pos < content.size()) {
    const std::size_t end = content.find('\n', pos);
    std::string line(end == std::string_view::npos ? content.substr(pos) : content.substr(pos, end - pos));
    if (!line.empty() && line.back() == '\r') line.pop_back();
    pos = (end == std::string_view::npos) ? content.size() : end + 1;

    const std::string trimmed = trim(line);
    if (!in_block) {
      if (trimmed.rfind("network=", 0) == 0 && trimmed.find('{') != std::string::npos) {
        in_block = true;
        brace_depth = 1;
        current_block = line;
        if (trimmed.find('}') != std::string::npos) {
          in_block = false;
          brace_depth = 0;
          Block b;
          b.managed = try_parse_network_block(current_block);
          b.raw = std::move(current_block);
          config.blocks_.push_back(std::move(b));
        }
      } else {
        config.header_lines_.push_back(std::move(line));
      }
    } else {
      current_block += '\n';
      current_block += line;
      bool in_quotes = false;
      for (std::size_t i = 0; i < line.size(); ++i) {
        const char c = line[i];
        if (c == '\\' && in_quotes && i + 1 < line.size()) {
          ++i;
          continue;
        }
        if (c == '"') {
          in_quotes = !in_quotes;
        } else if (!in_quotes) {
          if (c == '#') break;
          if (c == '{') ++brace_depth;
          else if (c == '}') --brace_depth;
        }
      }
      if (brace_depth <= 0) {
        in_block = false;
        brace_depth = 0;
        Block b;
        b.managed = try_parse_network_block(current_block);
        b.raw = std::move(current_block);
        config.blocks_.push_back(std::move(b));
      }
    }
  }
  if (in_block) return std::unexpected("Unterminated network={} block in wpa_supplicant.conf");
  return config;
}

std::string WpaSupplicantConfig::serialize() const {
  std::string out;
  if (header_lines_.empty()) {
    out += "ctrl_interface=/var/run/wpa_supplicant\n";
    out += "ctrl_interface_group=wheel\n";
    out += "eapol_version=2\n";
    out += "ap_scan=1\n";
    out += "fast_reauth=1\n";
  } else {
    for (const auto& line : header_lines_) {
      out += line;
      out += '\n';
    }
  }
  for (const auto& block : blocks_) {
    if (!out.empty() && out.back() != '\n') out += '\n';
    if (block.managed) out += format_managed_block(*block.managed);
    else out += block.raw;
    out += '\n';
  }
  return out;
}

std::vector<WifiNetworkEntry> WpaSupplicantConfig::networks() const {
  std::vector<WifiNetworkEntry> result;
  for (const auto& block : blocks_) {
    if (block.managed) result.push_back(*block.managed);
  }
  return result;
}

std::expected<void, std::string> WpaSupplicantConfig::upsert_network(const WifiNetworkEntry& entry) {
  if (!is_valid_ssid(entry.ssid)) return std::unexpected("Invalid Wi-Fi SSID");
  if (!entry.open && !is_valid_wpa_psk(entry.psk))
    return std::unexpected("Passphrase must be 8 to 63 printable ASCII characters (or 64 hex digits)");
  for (auto& block : blocks_) {
    if (block.managed && block.managed->ssid == entry.ssid) {
      block.managed = entry;
      block.raw.clear();
      return {};
    }
  }
  blocks_.push_back(Block{.managed = entry, .raw = {}});
  return {};
}

bool WpaSupplicantConfig::remove_network(std::string_view ssid) {
  const auto before = blocks_.size();
  std::erase_if(blocks_, [&](const Block& block) {
    return block.managed && block.managed->ssid == ssid;
  });
  return blocks_.size() != before;
}

std::vector<WifiScanResult> parse_wifi_scan(std::string_view output) {
  std::map<std::string, WifiScanResult> best_by_ssid;
  std::size_t pos = 0;
  bool past_header = false;
  while (pos < output.size()) {
    const std::size_t end = output.find('\n', pos);
    const std::string line(end == std::string_view::npos ? output.substr(pos) : output.substr(pos, end - pos));
    pos = (end == std::string_view::npos) ? output.size() : end + 1;

    if (!past_header) {
      if (line.find("BSSID") != std::string::npos && line.find("CHAN") != std::string::npos) past_header = true;
      continue;
    }

    // Find the BSSID token (xx:xx:xx:xx:xx:xx) so SSIDs containing spaces work reliably.
    std::size_t bssid_pos = std::string::npos;
    for (std::size_t i = 0; i + 17 <= line.size(); ++i) {
      if ((i == 0 || std::isspace(static_cast<unsigned char>(line[i - 1]))) &&
          (i + 17 == line.size() || std::isspace(static_cast<unsigned char>(line[i + 17]))) &&
          is_bssid(std::string_view(line).substr(i, 17))) {
        bssid_pos = i;
        break;
      }
    }
    if (bssid_pos == std::string::npos) continue;

    WifiScanResult item;
    item.ssid = trim(std::string_view(line).substr(0, bssid_pos));
    if (item.ssid.empty()) continue;
    item.bssid = line.substr(bssid_pos, 17);

    std::istringstream rest(line.substr(bssid_pos + 17));
    std::string chan, rate, sn, interval, caps;
    if (!(rest >> chan >> rate >> sn >> interval >> caps)) continue;
    item.channel = parse_int_prefix(chan);

    const std::size_t colon = sn.find(':');
    if (colon != std::string::npos) {
      item.signal_dbm = parse_int_prefix(std::string_view(sn).substr(0, colon));
      item.noise_dbm = parse_int_prefix(std::string_view(sn).substr(colon + 1));
    }

    std::string tail;
    std::getline(rest, tail);
    if (tail.find("RSN") != std::string::npos) item.security = WifiSecurity::wpa2;
    else if (tail.find("WPA") != std::string::npos) item.security = WifiSecurity::wpa;
    else if (caps.find('P') != std::string::npos) item.security = WifiSecurity::wep;
    else item.security = WifiSecurity::open;

    auto it = best_by_ssid.find(item.ssid);
    if (it == best_by_ssid.end() || item.signal_dbm > it->second.signal_dbm)
      best_by_ssid[item.ssid] = std::move(item);
  }

  std::vector<WifiScanResult> results;
  results.reserve(best_by_ssid.size());
  for (auto& [_, entry] : best_by_ssid) results.push_back(std::move(entry));
  std::ranges::sort(results, [](const WifiScanResult& a, const WifiScanResult& b) {
    return a.signal_dbm > b.signal_dbm;
  });
  return results;
}

std::vector<std::string> parse_wlan_devices(std::string_view sysctl_value) {
  std::vector<std::string> devices;
  std::istringstream in{std::string(sysctl_value)};
  std::string token;
  while (in >> token) {
    if (is_valid_interface_name(token)) devices.push_back(std::move(token));
  }
  return devices;
}

}  // namespace midnight
