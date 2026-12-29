// Copyright (c) 2026 Lucas Holt
// SPDX-License-Identifier: BSD-2-Clause
#include "calendar_core.hpp"

#include <filesystem>
#include <fstream>
#include <iostream>

using namespace midnight;

namespace {
bool check(bool cond, const char* msg) {
  if (!cond) std::cerr << "FAIL: " << msg << '\n';
  return cond;
}
}  // namespace

int main() {
  // Date matching tests
  if (!check(matches_calendar_date("12/25", {2026, 12, 25}), "MM/DD match")) return 1;
  if (!check(!matches_calendar_date("12/25", {2026, 12, 24}), "MM/DD non-match")) return 1;
  if (!check(matches_calendar_date("03/20*", {2026, 3, 20}), "MM/DD* variable match")) return 1;
  if (!check(matches_calendar_date("Dec 25", {2026, 12, 25}), "Month DD match")) return 1;
  if (!check(matches_calendar_date("*/15", {2026, 7, 15}), "wildcard month match")) return 1;

  // US Thanksgiving: 4th Thursday in November 2026 is Nov 26, 2026
  if (!check(matches_calendar_date("11/ThuFourth", {2026, 11, 26}), "11/ThuFourth 2026")) return 1;
  if (!check(!matches_calendar_date("11/ThuFourth", {2026, 11, 19}), "11/ThuFourth non-match")) return 1;

  // Memorial Day: Last Monday of May 2026 is May 25, 2026
  if (!check(matches_calendar_date("05/MonLast", {2026, 5, 25}), "05/MonLast 2026")) return 1;

  // Easter 2026 is April 5, 2026
  if (!check(western_easter(2026) == CalendarDate{2026, 4, 5}, "Easter 2026")) return 1;
  if (!check(matches_calendar_date("Easter-2", {2026, 4, 3}), "Good Friday 2026")) return 1;
  if (!check(matches_calendar_date("Easter+1", {2026, 4, 6}), "Easter Monday 2026")) return 1;

  if (!check(is_valid_calendar_date_spec("07/04") && is_valid_calendar_date_spec("Easter") &&
             !is_valid_calendar_date_spec("") && !is_valid_calendar_date_spec("99/99"),
             "date spec validation")) return 1;

  // File load / include / edit / save roundtrip in temp dir
  const auto tmp_dir = std::filesystem::temp_directory_path() / "midnight_calendar_test";
  std::error_code ec;
  std::filesystem::remove_all(tmp_dir, ec);
  std::filesystem::create_directories(tmp_dir, ec);

  const auto sys_dir = tmp_dir / "sys";
  std::filesystem::create_directories(sys_dir, ec);
  {
    std::ofstream out(sys_dir / "calendar.test");
    out << "/* comment */\n07/04\tIndependence Day\n";
  }

  const auto user_file = tmp_dir / "calendar";
  {
    std::ofstream out(user_file);
    out << "#include <calendar.test>\n"
        << "/* keep this comment */\n"
        << "12/25\tChristmas\n";
  }

  CalendarStore store;
  if (!check(store.load(user_file, sys_dir).has_value(), "load user calendar")) return 1;
  if (!check(store.has_include("calendar.test"), "detect include")) return 1;
  if (!check(store.entries_for_date({2026, 7, 4}).size() == 1, "included entry resolved")) return 1;
  if (!check(!store.entries_for_date({2026, 7, 4})[0].editable, "included entry is read-only")) return 1;

  const auto dec = store.entries_for_date({2026, 12, 25});
  if (!check(dec.size() == 1 && dec[0].editable && dec[0].description == "Christmas", "personal entry")) return 1;

  if (!check(store.add_entry("01/01", "New Year").has_value(), "add entry")) return 1;
  if (!check(store.update_entry(dec[0].line_index, "12/25", "Christmas Day").has_value(), "update entry")) return 1;
  if (!check(store.save().has_value(), "save calendar")) return 1;

  CalendarStore reloaded;
  if (!check(reloaded.load(user_file, sys_dir).has_value(), "reload saved calendar")) return 1;
  if (!check(reloaded.entries_for_date({2026, 1, 1}).size() == 1, "added entry persisted")) return 1;
  if (!check(reloaded.entries_for_date({2026, 12, 25})[0].description == "Christmas Day", "updated entry persisted")) return 1;

  const auto marks = reloaded.marked_days_in_month(2026, 12);
  if (!check(marks.size() == 1 && marks[0] == 25, "marked days in month")) return 1;

  std::filesystem::remove_all(tmp_dir, ec);
  return 0;
}
