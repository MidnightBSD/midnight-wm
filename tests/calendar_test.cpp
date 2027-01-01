// Copyright (c) 2026 Lucas Holt
// SPDX-License-Identifier: BSD-2-Clause
#include "calendar_core.hpp"

#include <cstdio>
#include <cstdlib>
#include <sys/stat.h>
#include <unistd.h>

#include <filesystem>
#include <fstream>
#include <iostream>

using namespace midnight;

namespace {
bool check(bool cond, const char* msg) {
  if (!cond) std::cerr << "FAIL: " << msg << '\n';
  return cond;
}
std::string contents(const std::filesystem::path& path) {
  std::ifstream input(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(input), {}};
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
  auto pattern = (std::filesystem::temp_directory_path() / "midnight-calendar-XXXXXX").string();
  if (!check(mkdtemp(pattern.data()) != nullptr, "private temporary directory")) return 1;
  const auto tmp_dir = std::filesystem::absolute(pattern);
  std::error_code ec;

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

  if (!check(!matches_calendar_date("Easter+2147483647", {2026, 4, 5}) &&
             !is_valid_calendar_date_spec("Easter-2147483647"), "bound Easter offsets")) return 1;
  if (!check(!store.add_entry("Jan 1 garbage", "ignored") &&
             !store.add_entry("01/02", "bad /* comment") &&
             !store.add_entry("01/02", "bad\n#include <calendar.test>") &&
             !store.set_include("bad>\r", true), "reject malformed records")) return 1;

  const auto home = tmp_dir / "home";
  const auto personal = home / ".calendar";
  std::filesystem::create_directories(personal);
  const auto path = personal / "calendar";
  const auto outside = home / "outside";
  std::ofstream(outside) << "05/25\tOutside\n";
  std::filesystem::create_symlink(outside, personal / "link");
  std::filesystem::create_directory_symlink(home, personal / "escape");
  std::filesystem::create_directories(sys_dir / "locale");
  std::ofstream(sys_dir / "locale/calendar.test") << "05/25\tNested\n";
  std::ofstream(path) << "#include <../outside>\n#include <" << outside.string()
                      << ">\n#include <link>\n#include <escape/outside>\n"
                         "#include <locale/calendar.test>\n#include <calendar>\n";
  if (!check(store.load(path, sys_dir) && store.all_entries().size() == 1 &&
             store.all_entries().front().description == "Nested", "confined locale and cyclic includes")) return 1;
  if (!check(!store.load(personal / "link") && store.user_file() == path, "failed load keeps state")) return 1;
  if (!check(mkfifo((personal / "fifo").c_str(), 0600) == 0 &&
             !store.load(personal / "fifo"), "reject FIFO")) return 1;
  std::ofstream(personal / "large").seekp(2 * 1024 * 1024).put('x');
  if (!check(!store.load(personal / "large"), "reject oversized calendar")) return 1;
  std::ofstream(personal / "binary").put('\0');
  if (!check(!store.load(personal / "binary"), "reject binary calendar")) return 1;
  std::ofstream(path) << "05/25\tExternal change\n";
  if (!check(!store.save() && contents(path) == "05/25\tExternal change\n", "preserve external edits")) return 1;

  std::filesystem::create_symlink(outside, personal / "calendar.tmp");
  const std::string header = "LANG=C\n/* keep */\n#include \"local.events\"\nPaskha\tOrthodox Easter\n";
  std::ofstream(path) << header << "05/25\tOriginal\n\tContinued\n 05/25\tIndented\n05/25\tRemove\n\tRemove too\n";
  std::ofstream(personal / "local.events") << "05/25\tLocal include\n";
  if (!check(store.load(path).has_value(), "load CLI format")) return 1;
  const auto day = store.entries_for_date({2026, 5, 25});
  if (!check(day.size() == 4 && day[1].description == "Original\nContinued" &&
             day[2].description == "Indented", "CLI leading tabs and spaces")) return 1;
  if (!check(store.update_entry(day[1].line_index, "05/25*", "Edited") &&
             store.remove_entry(day[3].line_index) && store.add_entry("05/MonLast", "Last Monday") &&
             store.add_entry("*/25", "Monthly") && store.add_entry("Easter+1", "Easter Monday") &&
             store.add_entry("May 25", "Named month") && store.save(), "save CLI records")) return 1;
  struct stat st{};
  if (!check(stat(path.c_str(), &st) == 0 && (st.st_mode & 0777) == 0600 &&
             contents(outside) == "05/25\tOutside\n" && std::filesystem::is_symlink(personal / "calendar.tmp"),
             "private atomic replacement ignores stale temp symlink")) return 1;
  if (!check(contents(path).starts_with(header + "05/25*\tEdited\n\tContinued\n") &&
             !contents(path).contains("Remove") && store.save(), "preserve directives and continuations")) return 1;

#ifdef __MidnightBSD__
  // Exercise the base utility's normal lookup, with no user calendar or cwd in scope.
  const auto cwd = std::filesystem::current_path();
  std::filesystem::current_path(home);
  if (setenv("HOME", home.c_str(), 1) != 0) return 1;
  auto* cli = popen("LC_ALL=C /usr/bin/calendar -t 05.04.2026 -W 51", "r");
  if (!check(cli != nullptr, "launch calendar(1)")) return 1;
  std::string output;
  char line[512];
  while (fgets(line, sizeof(line), cli)) output += line;
  if (!check(pclose(cli) == 0, "calendar(1) exit")) return 1;
  std::filesystem::current_path(cwd);
  for (const auto* marker : {"Edited", "Continued", "Indented", "Local include", "Last Monday",
                             "Monthly", "Easter Monday", "Named month", "Orthodox Easter"}) {
    if (!check(output.contains(marker), marker)) return 1;
  }
  std::cout << "calendar(1) interoperability passed\n";
#endif
  std::filesystem::remove_all(tmp_dir, ec);
  return 0;
}
