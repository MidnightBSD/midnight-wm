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

struct CalendarDate {
  int year{};
  int month{};  // 1..12
  int day{};    // 1..31
  bool operator==(const CalendarDate&) const = default;
};

struct CalendarEntry {
  std::string date_spec;
  std::string description;
  std::string source;
  bool editable{false};
  bool variable{false};
  std::size_t line_index{0};
  std::vector<std::size_t> continuations;
};

struct CalendarImport {
  std::vector<std::string> lines;
  std::size_t duplicates{};
  std::size_t cancelled{};
  std::size_t unsupported{};
  std::size_t invalid{};
};

class CalendarStore {
 public:
  CalendarStore() = default;

  static std::filesystem::path default_user_calendar_path();
  static std::vector<std::string> list_system_calendars(
      const std::filesystem::path& system_dir = "/usr/share/calendar");

  std::expected<void, std::string> load(
      const std::filesystem::path& user_file = default_user_calendar_path(),
      const std::filesystem::path& system_dir = "/usr/share/calendar");

  std::expected<void, std::string> save();

  // Stage on a copy of the store. Only save() commits the preview to disk.
  std::expected<CalendarImport, std::string> import_icalendar(const std::filesystem::path& source);

  std::vector<CalendarEntry> entries_for_date(CalendarDate date) const;
  std::vector<int> marked_days_in_month(int year, int month) const;
  const std::vector<CalendarEntry>& all_entries() const { return entries_; }

  std::expected<void, std::string> add_entry(std::string_view date_spec, std::string_view description);
  std::expected<void, std::string> update_entry(std::size_t line_index, std::string_view date_spec,
                                                std::string_view description);
  std::expected<void, std::string> remove_entry(std::size_t line_index);

  bool has_include(std::string_view name) const;
  std::expected<void, std::string> set_include(std::string_view name, bool enabled);

  const std::filesystem::path& user_file() const { return user_file_; }

 private:
  std::filesystem::path user_file_;
  std::filesystem::path system_dir_{"/usr/share/calendar"};
  std::optional<std::string> original_;
  std::vector<std::string> user_lines_;
  std::vector<CalendarEntry> entries_;

  void reparse_loaded();
};

bool is_valid_calendar_date_spec(std::string_view spec);
bool matches_calendar_date(std::string_view date_spec, CalendarDate date);
CalendarDate western_easter(int year);
std::string format_calendar_date_spec(int month, int day);

}  // namespace midnight
