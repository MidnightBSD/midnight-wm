// Copyright (c) 2026 Lucas Holt
// SPDX-License-Identifier: BSD-2-Clause
#include "audio_mixer.hpp"
#include "bluetooth_config.hpp"

#include <iostream>

using namespace midnight;

namespace {
bool check(bool cond, const char* msg) {
  if (!cond) std::cerr << "FAIL: " << msg << '\n';
  return cond;
}
}  // namespace

int main() {
  const char* sndstat =
      "Installed devices:\n"
      "pcm0: <Tempo 92HD95B (Analog 2.0+HP/2.0)> (play/rec) default\n"
      "pcm1: <Intel Panther Point (HDMI/DP 8ch)> (play)\n"
      "No devices installed from userspace.\n";
  const auto devs = parse_sndstat(sndstat);
  if (!check(devs.size() == 2, "parse_sndstat count")) return 1;
  if (!check(devs[0].unit == 0 && devs[0].can_play && devs[0].can_record && devs[0].is_default,
             "pcm0 default play/rec")) return 1;
  if (!check(devs[1].unit == 1 && devs[1].can_play && !devs[1].can_record && !devs[1].is_default,
             "pcm1 play only")) return 1;

  if (!check(is_valid_bd_addr("00:11:22:aa:bb:cc") && !is_valid_bd_addr("00:11:22:zz:bb:cc") &&
             !is_valid_bd_addr("short"), "bd_addr validation")) return 1;
  if (!check(is_valid_bt_node("ubt0hci") && !is_valid_bt_node("ubt0") && !is_valid_bt_node("../hci"),
             "bt node validation")) return 1;
  if (!check(is_valid_bt_pin("0000") && is_valid_bt_pin("") && !is_valid_bt_pin(std::string(17, '1')),
             "bt pin validation")) return 1;

  const char* inquiry =
      "Inquiry result, num_responses=2\n"
      "Inquiry result #0\n"
      "\tBD_ADDR: 00:11:22:33:44:55\n"
      "\tPage Scan Rep. Mode: 0x1\n"
      "Inquiry result #1\n"
      "\tBD_ADDR: aa:bb:cc:dd:ee:ff\n"
      "Inquiry complete. Status: No error [00]\n";
  const auto scanned = parse_hccontrol_inquiry(inquiry);
  if (!check(scanned.size() == 2 && scanned[0].bd_addr == "00:11:22:33:44:55" &&
             scanned[1].bd_addr == "aa:bb:cc:dd:ee:ff", "parse hccontrol inquiry")) return 1;

  if (!check(parse_hccontrol_remote_name("BD_ADDR: 00:11:22:33:44:55\nName: My Headphones\n") == "My Headphones",
             "parse remote name")) return 1;

  const char* conns =
      "Remote BD_ADDR    Handle Type Mode Role Encrypt Pending Queue State\n"
      "00:11:22:33:44:55     12  ACL    0 MAST    NONE       0     0 OPEN\n";
  const auto handle = parse_hccontrol_handle(conns, "00:11:22:33:44:55");
  if (!check(handle && *handle == 12, "parse connection handle")) return 1;

  const char* hcsecd_sample =
      "# hcsecd.conf\n"
      "device {\n"
      "\tbdaddr\t11:22:33:44:55:66;\n"
      "\tname\t\"Custom Key\";\n"
      "\tkey\t0xdeadbeef;\n"
      "\tpin\tnopin;\n"
      "}\n";
  auto cfg = HcsecdConfig::parse(hcsecd_sample);
  if (!check(cfg.has_value() && cfg->devices().empty(), "preserve custom key block")) return 1;
  if (!check(cfg->upsert_device({"00:11:22:33:44:55", "My \"BT\" Speaker", "1234"}).has_value(),
             "upsert bt device")) return 1;
  const auto out = cfg->serialize();
  if (!check(out.find("0xdeadbeef") != std::string::npos &&
             out.find("\"My \\\"BT\\\" Speaker\"") != std::string::npos &&
             out.find("\"1234\"") != std::string::npos, "serialize hcsecd.conf")) return 1;
  auto reparsed = HcsecdConfig::parse(out);
  if (!check(reparsed && reparsed->devices().size() == 1 &&
             reparsed->devices()[0].name == "My \"BT\" Speaker" &&
             reparsed->remove_device("00:11:22:33:44:55") &&
             reparsed->devices().empty(), "roundtrip & remove hcsecd")) return 1;

  return 0;
}
