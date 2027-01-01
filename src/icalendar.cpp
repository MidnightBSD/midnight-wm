// Copyright (c) 2026 Lucas Holt
// SPDX-License-Identifier: BSD-2-Clause
#include "icalendar.hpp"
#include "display_text.hpp"

#include <libical/ical.h>

#include <algorithm>
#include <chrono>
#include <format>
#include <memory>
#include <set>
#include <strings.h>

namespace midnight {
namespace {

using namespace std::chrono;

std::string_view without_preamble(std::string_view text) {
  if (text.starts_with("\xef\xbb\xbf")) text.remove_prefix(3);
  const auto first = text.find_first_not_of(" \t\r\n");
  return first == text.npos ? std::string_view{} : text.substr(first);
}

// Unfold before checking nesting, so even split component names count.
std::expected<std::string, std::string> prepare(std::string_view text) {
  if (!is_icalendar(text) || text.contains('\0')) return std::unexpected("Expected an iCalendar (.ics) file.");
  text = without_preamble(text);
  std::string input;
  std::vector<std::string> stack;
  std::size_t lines = 0;
  while (!text.empty()) {
    std::string line;
    do {
      const auto end = text.find('\n');
      auto part = text.substr(0, end);
      if (part.ends_with('\r')) part.remove_suffix(1);
      if (!line.empty() && !part.empty()) part.remove_prefix(1);
      line += part;
      if (++lines > 65536 || line.size() > 65536 || line.contains('\r'))
        return std::unexpected("Invalid or oversized iCalendar line.");
      if (end == text.npos) text = {};
      else text.remove_prefix(end + 1);
    } while (text.starts_with(' ') || text.starts_with('\t'));
    if (line.empty()) continue;
    if (strncasecmp(line.c_str(), "BEGIN:", 6) == 0) {
      if (stack.size() >= 8 || (stack.empty() && !input.empty()))
        return std::unexpected("Expected a single calendar with limited nesting.");
      stack.push_back(line.substr(6));
    } else if (strncasecmp(line.c_str(), "END:", 4) == 0) {
      if (stack.empty() || strcasecmp(stack.back().c_str(), line.c_str() + 4) != 0)
        return std::unexpected("Mismatched iCalendar components.");
      stack.pop_back();
    } else if (stack.empty()) {
      return std::unexpected("Unexpected text outside the calendar.");
    }
    input += line + "\r\n";
  }
  if (!stack.empty()) return std::unexpected("Incomplete iCalendar file.");
  return input;
}

std::string field(const char* value) {
  if (!value) return {};
  std::string text(value);
  for (auto& c : text) {
    if (c == '\t' || c == '\r' || c == '\n') c = ' ';
  }
  const auto first = text.find_first_not_of(' ');
  if (first == text.npos) return {};
  text = sanitize_display_text(std::string_view(text).substr(first, text.find_last_not_of(' ') - first + 1));
  // Keep calendar(1) comment delimiters inert, leaving URL schemes intact.
  for (std::size_t i = 0; i + 1 < text.size(); ++i) {
    if (text[i] == '/' && (text[i + 1] == '*' ||
        (text[i + 1] == '/' && (i == 0 || text[i - 1] == ' ')))) {
      text[i] = '|';
    }
  }
  return text;
}

year_month_day date_of(icaltimetype t) {
  return year{t.year} / month{static_cast<unsigned>(t.month)} / day{static_cast<unsigned>(t.day)};
}

bool valid(icaltimetype t) {
  return t.year >= 1 && t.year <= 9999 && t.month >= 1 && t.month <= 12 &&
      t.day >= 1 && t.day <= 31 && date_of(t).ok() && t.hour >= 0 && t.hour < 24 &&
      t.minute >= 0 && t.minute < 60 && t.second >= 0 && t.second < 60;
}

std::string date_text(year_month_day date) {
  return std::format("{:04}/{:02}/{:02}", int(date.year()), unsigned(date.month()), unsigned(date.day()));
}

std::string time_text(icalproperty* prop, icaltimetype t) {
  std::string text = std::format("{:02}:{:02}", t.hour, t.minute);
  if (t.second) text += std::format(":{:02}", t.second);
  if (icaltime_is_utc(t)) text += " UTC";
  else if (const auto* zone = icalproperty_get_parameter_as_string(prop, "TZID")) text += " " + field(zone);
  return text;
}

std::string description(icalcomponent* event, icalproperty* start_prop, icaltimetype start) {
  std::string result = field(icalcomponent_get_summary(event));
  const auto notes = field(icalcomponent_get_description(event));
  const bool include_notes = !result.empty() && !notes.empty() && result != notes;
  if (result.empty()) result = notes;
  if (result.empty()) return {};
  if (auto location = field(icalcomponent_get_location(event)); !location.empty()) result += " @ " + location;
  if (include_notes) result += " — " + notes;
  std::string when;
  if (!start.is_date) when = time_text(start_prop, start);
  if (auto* end_prop = icalcomponent_get_first_property(event, ICAL_DTEND_PROPERTY)) {
    const auto end = icalproperty_get_dtend(end_prop);
    if (!valid(end) || start.is_date != end.is_date) return {};
    if (start.is_date) {
      // DATE-valued DTEND is exclusive.
      if (date_of(end) <= date_of(start)) return {};
      const year_month_day last{sys_days{date_of(end)} - days{1}};
      if (last != date_of(start)) when = "Through " + date_text(last);
    } else {
      when += " – ";
      if (date_of(end) != date_of(start)) when += date_text(date_of(end)) + " ";
      when += time_text(end_prop, end);
    }
  }
  return when.empty() ? result : when + "  " + result;
}

// A single annual reminder and finite daily/weekly sequences have direct,
// bounded representations. Never turn an unknown recurrence into a one-off.
bool dates_for(icalcomponent* event, icaltimetype start, std::vector<std::string>& dates) {
  const auto date = date_of(start);
  auto* prop = icalcomponent_get_first_property(event, ICAL_RRULE_PROPERTY);
  if (!prop) {
    dates.push_back(date_text(date));
    return true;
  }
  if (icalcomponent_count_properties(event, ICAL_RRULE_PROPERTY) != 1) return false;
  const auto rule = icalproperty_get_rrule(prop);
  constexpr auto none = ICAL_RECURRENCE_ARRAY_MAX;
  if (rule.rscale || rule.interval < 1 || rule.by_second[0] != none || rule.by_minute[0] != none ||
      rule.by_hour[0] != none || rule.by_day[0] != none || rule.by_year_day[0] != none ||
      rule.by_week_no[0] != none || rule.by_set_pos[0] != none || !icaltime_is_null_time(rule.until))
    return false;
  if (auto* end = icalcomponent_get_first_property(event, ICAL_DTEND_PROPERTY)) {
    const auto end_date = date_of(icalproperty_get_dtend(end));
    if (end_date != date && !(start.is_date && sys_days(end_date) == sys_days(date) + days{1})) return false;
  }
  if (rule.freq == ICAL_YEARLY_RECURRENCE && rule.interval == 1 && rule.count == 0) {
    if ((rule.by_month[0] != none && (rule.by_month[0] != start.month || rule.by_month[1] != none)) ||
        (rule.by_month_day[0] != none && (rule.by_month_day[0] != start.day || rule.by_month_day[1] != none)))
      return false;
    dates.push_back(format_calendar_date_spec(start.month, start.day));
    return true;
  }
  if ((rule.freq != ICAL_DAILY_RECURRENCE && rule.freq != ICAL_WEEKLY_RECURRENCE) ||
      rule.by_month[0] != none || rule.by_month_day[0] != none || rule.count < 1 || rule.count > 366)
    return false;
  const days step{rule.interval * (rule.freq == ICAL_WEEKLY_RECURRENCE ? 7 : 1)};
  for (int i = 0; i < rule.count; ++i) {
    const auto next = sys_days(date) + step * i;
    if (next > sys_days(year{9999}/December/31)) return false;
    const year_month_day occurrence{next};
    dates.push_back(date_text(occurrence));
  }
  return true;
}

}  // namespace

bool is_icalendar(std::string_view text) {
  const auto line = without_preamble(text);
  constexpr std::string_view header = "BEGIN:VCALENDAR";
  return line.size() >= header.size() && strncasecmp(line.data(), header.data(), header.size()) == 0;
}

std::expected<CalendarImport, std::string> convert_icalendar(std::string_view text) {
  auto input = prepare(text);
  if (!input) return std::unexpected(input.error());
  std::unique_ptr<icalcomponent, decltype(&icalcomponent_free)> calendar(
      icalcomponent_new_from_string(input->c_str()), icalcomponent_free);
  auto* root = calendar.get();
  if (!root || icalcomponent_isa(root) != ICAL_VCALENDAR_COMPONENT)
    return std::unexpected("Could not parse the iCalendar file.");
  if (icalcomponent_get_method(root) == ICAL_METHOD_CANCEL)
    return std::unexpected("A cancellation cannot be imported as a reminder.");

  std::set<std::string> exceptions;
  std::vector<icalcomponent*> events;
  for (auto* e = icalcomponent_get_first_component(root, ICAL_VEVENT_COMPONENT); e;
       e = icalcomponent_get_next_component(root, ICAL_VEVENT_COMPONENT)) {
    if (events.size() >= 4096) return std::unexpected("More than 4096 events in one import.");
    events.push_back(e);
    if (icalcomponent_get_first_property(e, ICAL_RECURRENCEID_PROPERTY)) {
      if (const auto* uid = icalcomponent_get_uid(e)) exceptions.insert(uid);
    }
  }
  CalendarImport result;
  std::size_t bytes = 0;
  for (auto* event : events) {
    if (icalcomponent_get_status(event) == ICAL_STATUS_CANCELLED) {
      ++result.cancelled;
      continue;
    }
    const auto* uid = icalcomponent_get_uid(event);
    if ((uid && exceptions.contains(uid)) || icalcomponent_get_first_property(event, ICAL_RECURRENCEID_PROPERTY) ||
        icalcomponent_get_first_property(event, ICAL_EXDATE_PROPERTY) ||
        icalcomponent_get_first_property(event, ICAL_RDATE_PROPERTY) ||
        icalcomponent_get_first_property(event, ICAL_EXRULE_PROPERTY)) {
      ++result.unsupported;
      continue;
    }
    auto* prop = icalcomponent_get_first_property(event, ICAL_DTSTART_PROPERTY);
    if (!prop || icalcomponent_count_properties(event, ICAL_DTSTART_PROPERTY) != 1 ||
        icalcomponent_count_errors(event)) {
      ++result.invalid;
      continue;
    }
    const auto start = icalproperty_get_dtstart(prop);
    const auto summary = valid(start) ? description(event, prop, start) : std::string{};
    if (summary.empty() || summary.size() > 4096) {
      ++result.invalid;
      continue;
    }
    std::vector<std::string> dates;
    if (!dates_for(event, start, dates)) {
      ++result.unsupported;
      continue;
    }
    for (const auto& date : dates) {
      bytes += date.size() + 1 + summary.size() + 1;
      if (bytes > 2 * 1024 * 1024 || result.lines.size() >= 4096)
        return std::unexpected("Too many reminders for a single import.");
      result.lines.push_back(date + "\t" + summary);
    }
  }
  return result;
}

}  // namespace midnight
