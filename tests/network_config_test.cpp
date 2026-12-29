// Copyright (c) 2026 Lucas Holt
// SPDX-License-Identifier: BSD-2-Clause
#include "network_config.hpp"

#include <iostream>

using namespace midnight;

namespace {
bool check(bool cond, const char* msg) {
  if (!cond) std::cerr << "FAIL: " << msg << '\n';
  return cond;
}
}  // namespace

int main() {
  if (!check(is_valid_interface_name("em0") && is_valid_interface_name("wlan0") &&
             is_valid_interface_name("iwlwifi0"), "valid interface names")) return 1;
  if (!check(!is_valid_interface_name("") && !is_valid_interface_name("wlan0;rm") &&
             !is_valid_interface_name("0em") && !is_valid_interface_name("../em0"), "reject bad interface names")) return 1;

  if (!check(is_valid_ipv4("192.168.1.50") && !is_valid_ipv4("999.1.1.1") && !is_valid_ipv4("1.2.3"), "ipv4 validation")) return 1;
  if (!check(is_valid_ipv6("2001:db8::1") && is_valid_ipv6("::1") &&
             !is_valid_ipv6("2001:db8:::1") && !is_valid_ipv6("not-an-ip"), "ipv6 validation")) return 1;
  if (!check(is_valid_ip("192.168.1.1") && is_valid_ip("2620:fe::fe") && !is_valid_ip("bad"), "ip validation")) return 1;
  if (!check(is_valid_ipv6_prefixlen("64") && is_valid_ipv6_prefixlen("128") &&
             !is_valid_ipv6_prefixlen("0") && !is_valid_ipv6_prefixlen("129") &&
             !is_valid_ipv6_prefixlen("64/"), "ipv6 prefixlen validation")) return 1;
  if (!check(is_valid_netmask("255.255.255.0") && is_valid_netmask("255.255.0.0") &&
             !is_valid_netmask("255.0.255.0") && !is_valid_netmask("0.0.0.0"), "netmask validation")) return 1;
  if (!check(is_valid_country_code("US") && is_valid_country_code("") &&
             !is_valid_country_code("us") && !is_valid_country_code("USA"), "country code validation")) return 1;
  if (!check(is_valid_ssid("My WiFi") && !is_valid_ssid("") &&
             !is_valid_ssid("bad\nssid") && !is_valid_ssid(std::string(33, 'a')), "ssid validation")) return 1;
  if (!check(is_valid_wpa_psk("12345678") && !is_valid_wpa_psk("short") &&
             is_valid_wpa_psk(std::string(64, 'a')), "psk validation")) return 1;

  const std::string raw = "My \"Quoted\" \\ Net";
  const auto enc = hex_encode(raw);
  const auto dec = hex_decode(enc);
  if (!check(dec && *dec == raw, "hex roundtrip")) return 1;

  const char* sample_wpa =
      "ctrl_interface=/var/run/wpa_supplicant\n"
      "ctrl_interface_group=wheel\n\n"
      "network={\n"
      "\tssid=\"eduroam\"\n"
      "\tkey_mgmt=WPA-EAP\n"
      "\teap=PEAP\n"
      "\tidentity=\"user@example.edu\"\n"
      "}\n\n"
      "network={\n"
      "\tssid=\"HomeNet\"\n"
      "\tpsk=\"oldsecret\"\n"
      "}\n";

  auto cfg = WpaSupplicantConfig::parse(sample_wpa);
  if (!check(cfg.has_value(), "parse wpa_supplicant.conf")) return 1;
  if (!check(cfg->networks().size() == 1 && cfg->networks()[0].ssid == "HomeNet", "only PSK block managed")) return 1;
  if (!check(cfg->upsert_network({.ssid = "HomeNet", .psk = "new\"pass\\word", .open = false, .hidden = true}).has_value(),
             "upsert existing network")) return 1;
  if (!check(cfg->upsert_network({.ssid = "Cafe", .psk = "", .open = true, .hidden = false}).has_value(),
             "upsert open network")) return 1;

  const auto serialized = cfg->serialize();
  if (!check(serialized.find("key_mgmt=WPA-EAP") != std::string::npos &&
             serialized.find("identity=\"user@example.edu\"") != std::string::npos,
             "preserve enterprise block")) return 1;
  if (!check(serialized.find("psk=\"new\\\"pass\\\\word\"") != std::string::npos &&
             serialized.find("scan_ssid=1") != std::string::npos &&
             serialized.find("key_mgmt=NONE") != std::string::npos,
             "escaped psk and open network serialized")) return 1;

  auto reparsed = WpaSupplicantConfig::parse(serialized);
  if (!check(reparsed.has_value() && reparsed->networks().size() == 2 &&
             reparsed->networks()[0].psk == "new\"pass\\word", "roundtrip escaped psk")) return 1;
  if (!check(reparsed->remove_network("Cafe") && reparsed->networks().size() == 1, "remove network")) return 1;

  const char* scan_output =
      "SSID/MESH ID                      BSSID              CHAN RATE    S:N     INT CAPS\n"
      "Coffee Shop WiFi                  aa:bb:cc:dd:ee:ff    6   54M  -62:-95  100 EPS  RSN WME\n"
      "Coffee Shop WiFi                  11:22:33:44:55:66   11   54M  -78:-95  100 EPS  RSN\n"
      "LegacyNet                         22:33:44:55:66:77    1   54M  -50:-95  100 EPS  WPA\n"
      "Guest                             33:44:55:66:77:88   36   54M  -70:-95  100 ES   WME\n";
  const auto scanned = parse_wifi_scan(scan_output);
  if (!check(scanned.size() == 3, "deduplicated scan count")) return 1;
  if (!check(scanned[0].ssid == "LegacyNet" && scanned[0].security == WifiSecurity::wpa, "strongest first")) return 1;
  if (!check(scanned[1].ssid == "Coffee Shop WiFi" && scanned[1].signal_dbm == -62 &&
             scanned[1].security == WifiSecurity::wpa2, "deduplicate by strongest signal and parse spaces")) return 1;
  if (!check(scanned[2].ssid == "Guest" && scanned[2].security == WifiSecurity::open, "open network")) return 1;

  const auto devs = parse_wlan_devices("iwlwifi0 ath0\n");
  if (!check(devs.size() == 2 && devs[0] == "iwlwifi0" && devs[1] == "ath0", "parse wlan devices")) return 1;

  return 0;
}
