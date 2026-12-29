// Copyright (c) 2026 Lucas Holt
// SPDX-License-Identifier: BSD-2-Clause
#include "calendar_core.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cstdlib>
#include <fstream>
#include <set>
#include <sstream>

namespace midnight {
namespace {

std::string trim(std::string_view sv) {
  while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.front()))) sv.remove_prefix(1);
  while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.back()))) sv.remove_suffix(1);
  return std::string(sv);
}

std::string to_lower(std::string_view sv) {
  std::string out(sv);
  std::ranges::transform(out, out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return out;
}

int parse_uint(std::string_view sv) {
  if (sv.empty()) return -1;
  int val = -1;
  const auto res = std::from_chars(sv.data(), sv.data() + sv.size(), val);
  if (res.ec != std::errc{} || res.ptr != sv.data() + sv.size()) return -1;
  return val;
}

int days_in_month(int year, int month) {
  static constexpr int kDays[] = {0, 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  if (month < 1 || month > 12) return 0;
  if (month == 2 && ((year % 4 == 0 && year % 100 != 0) || (year % 400 == 0))) return 29;
  return kDays[month];
}

// Sakamoto's algorithm: 0 = Sunday .. 6 = Saturday
int day_of_week(int y, int m, int d) {
  static constexpr int t[] = {0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4};
  if (m < 3) y -= 1;
  return (y + y / 4 - y / 100 + y / 400 + t[m - 1] + d) % 7;
}

int parse_month_name(std::string_view tok) {
  const std::string low = to_lower(tok);
  static constexpr std::pair<const char*, int> kMonths[] = {
      {"jan", 1}, {"january", 1}, {"feb", 2}, {"february", 2}, {"mar", 3}, {"march", 3},
      {"apr", 4}, {"april", 4}, {"may", 5}, {"jun", 6}, {"june", 6}, {"jul", 7}, {"july", 7},
      {"aug", 8}, {"august", 8}, {"sep", 9}, {"sept", 9}, {"september", 9}, {"oct", 10},
      {"october", 10}, {"nov", 11}, {"november", 11}, {"dec", 12}, {"december", 12},
  };
  for (const auto& [name, num] : kMonths) {
    if (low == name) return num;
  }
  return -1;
}

int parse_weekday_prefix(std::string_view tok, std::size_t& consumed) {
  const std::string low = to_lower(tok);
  static constexpr std::pair<const char*, int> kDays[] = {
      {"sunday", 0}, {"sun", 0}, {"monday", 1}, {"mon", 1}, {"tuesday", 2}, {"tue", 2},
      {"wednesday", 3}, {"wed", 3}, {"thursday", 4}, {"thu", 4}, {"friday", 5}, {"fri", 5},
      {"saturday", 6}, {"sat", 6},
  };
  for (const auto& [name, wday] : kDays) {
    if (low.starts_with(name)) {
      consumed = std::char_traits<char>::length(name);
      return wday;
    }
  }
  return -1;
}

int parse_ordinal(std::string_view sv) {
  const std::string low = to_lower(sv);
  if (low == "first" || low == "1" || low == "+1") return 1;
  if (low == "second" || low == "2" || low == "+2") return 2;
  if (low == "third" || low == "3" || low == "+3") return 3;
  if (low == "fourth" || low == "4" || low == "+4") return 4;
  if (low == "fifth" || low == "5" || low == "+5") return 5;
  if (low == "last" || low == "-1") return -1;
  return 0;
}

std::string strip_c_comments(std::string_view text) {
  std::string out;
  out.reserve(text.size());
  bool in_comment = false;
  for (std::size_t i = 0; i < text.size(); ++i) {
    if (!in_comment) {
      if (i + 1 < text.size() && text[i] == '/' && text[i + 1] == '*') {
        in_comment = true;
        ++i;
      } else {
        out.push_back(text[i]);
      }
    } else {
      if (i + 1 < text.size() && text[i] == '*' && text[i + 1] == '/') {
        in_comment = false;
        ++i;
      } else if (text[i] == '\n') {
        out.push_back('\n');
      }
    }
  }
  return out;
}

CalendarDate add_days(CalendarDate date, int delta) {
  while (delta > 0) {
    const int dim = days_in_month(date.year, date.month);
    if (date.day + delta <= dim) {
      date.day += delta;
      return date;
    }
    delta -= (dim - date.day + 1);
    date.day = 1;
    if (++date.month > 12) {
      date.month = 1;
      ++date.year;
    }
  }
  while (delta < 0) {
    if (date.day + delta >= 1) {
      date.day += delta;
      return date;
    }
    delta += date.day;
    if (--date.month < 1) {
      date.month = 12;
      --date.year;
    }
    date.day = days_in_month(date.year, date.month);
  }
  return date;
}

std::optional<std::string> parse_include_name(std::string_view trimmed) {
  if (!trimmed.starts_with("#include")) return std::nullopt;
  std::string rest = trim(trimmed.substr(8));
  if (rest.size() < 3) return std::nullopt;
  if ((rest.front() == '<' && rest.back() == '>') || (rest.front() == '"' && rest.back() == '"')) {
    return rest.substr(1, rest.size() - 2);
  }
  return std::nullopt;
}

std::expected<std::string, std::string> read_file_text(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return std::unexpected("Cannot open " + path.string());
  std::ostringstream ss;
  ss << in.rdbuf();
  return ss.str();
}

void parse_lines_recursive(const std::vector<std::string>& lines, const std::string& source,
                           bool editable, const std::filesystem::path& current_dir,
                           const std::filesystem::path& user_dir,
                           const std::filesystem::path& system_dir,
                           std::set<std::filesystem::path>& visited, int depth,
                           std::vector<CalendarEntry>& out) {
  if (depth > 8) return;

  // Reconstruct text to strip /* ... */ comments while preserving line indices.
  std::string joined;
  for (std::size_t i = 0; i < lines.size(); ++i) {
    joined += lines[i];
    if (i + 1 < lines.size()) joined += '\n';
  }
  const std::string cleaned = strip_c_comments(joined);

  std::istringstream stream(cleaned);
  std::string line;
  std::size_t line_idx = 0;
  while (std::getline(stream, line)) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    const std::string trimmed = trim(line);

    if (!trimmed.empty() && trimmed.front() == '#') {
      if (const auto inc = parse_include_name(trimmed)) {
        std::filesystem::path resolved;
        for (const auto& base : {current_dir, user_dir, system_dir}) {
          if (base.empty()) continue;
          const auto candidate = base / *inc;
          std::error_code ec;
          if (std::filesystem::is_regular_file(candidate, ec)) {
            resolved = std::filesystem::weakly_canonical(candidate, ec);
            if (resolved.empty()) resolved = candidate;
            break;
          }
        }
        if (!resolved.empty() && !visited.contains(resolved)) {
          visited.insert(resolved);
          if (auto content = read_file_text(resolved)) {
            std::vector<std::string> inc_lines;
            std::istringstream iss(*content);
            std::string l;
            while (std::getline(iss, l)) {
              if (!l.empty() && l.back() == '\r') l.pop_back();
              inc_lines.push_back(std::move(l));
            }
            parse_lines_recursive(inc_lines, resolved.filename().string(), false,
                                  resolved.parent_path(), user_dir, system_dir,
                                  visited, depth + 1, out);
          }
        }
      }
      ++line_idx;
      continue;
    }

    if (trimmed.empty()) {
      ++line_idx;
      continue;
    }

    // Continuation line (starts with tab or space)
    if ((line.front() == '\t' || line.front() == ' ') && !out.empty()) {
      out.back().description += "\n" + trimmed;
      ++line_idx;
      continue;
    }

    const auto tab = line.find('\t');
    if (tab == std::string::npos) {
      ++line_idx;
      continue;
    }
    std::string spec = trim(std::string_view(line).substr(0, tab));
    std::string desc = trim(std::string_view(line).substr(tab + 1));
    if (spec.empty() || desc.empty()) {
      ++line_idx;
      continue;
    }
    const bool variable = !spec.empty() && spec.back() == '*';
    out.push_back(CalendarEntry{
        .date_spec = std::move(spec),
        .description = std::move(desc),
        .source = source,
        .editable = editable,
        .variable = variable,
        .line_index = line_idx,
    });
    ++line_idx;
  }
}

}  // namespace

CalendarDate western_easter(int year) {
  const int a = year % 19;
  const int b = year / 100;
  const int c = year % 100;
  const int d = b / 4;
  const int e = b % 4;
  const int f = (b + 8) / 25;
  const int g = (b - f + 1) / 3;
  const int h = (19 * a + b - d - g + 15) % 30;
  const int i = c / 4;
  const int k = c % 4;
  const int l = (32 + 2 * e + 2 * i - h - k) % 7;
  const int m = (a + 11 * h + 22 * l) / 451;
  const int month = (h + l - 7 * m + 114) / 31;
  const int day = ((h + l - 7 * m + 114) % 31) + 1;
  return CalendarDate{year, month, day};
}

std::string format_calendar_date_spec(int month, int day) {
  std::string out;
  if (month < 10) out.push_back('0');
  out += std::to_string(month);
  out.push_back('/');
  if (day < 10) out.push_back('0');
  out += std::to_string(day);
  return out;
}

bool matches_calendar_date(std::string_view date_spec, CalendarDate date) {
  std::string spec = trim(date_spec);
  if (spec.empty()) return false;
  if (spec.back() == '*') spec.pop_back();
  spec = trim(spec);
  if (spec.empty()) return false;

  const std::string low = to_lower(spec);
  if (low.starts_with("easter")) {
    int offset = 0;
    const std::string rest = trim(std::string_view(low).substr(6));
    if (!rest.empty()) {
      if (rest.front() != '+' && rest.front() != '-') return false;
      const int sign = rest.front() == '-' ? -1 : 1;
      const int val = parse_uint(trim(std::string_view(rest).substr(1)));
      if (val < 0) return false;
      offset = sign * val;
    }
    return add_days(western_easter(date.year), offset) == date;
  }

  const auto slash = spec.find('/');
  if (slash != std::string::npos) {
    const std::string m_part = trim(std::string_view(spec).substr(0, slash));
    const std::string d_part = trim(std::string_view(spec).substr(slash + 1));

    int target_month = 0;  // 0 = wildcard
    if (m_part != "*") {
      target_month = parse_uint(m_part);
      if (target_month < 0) target_month = parse_month_name(m_part);
      if (target_month < 1 || target_month > 12) return false;
    }
    if (target_month != 0 && target_month != date.month) return false;

    if (d_part == "*") return true;
    const int target_day = parse_uint(d_part);
    if (target_day >= 1 && target_day <= 31) return target_day == date.day;

    // Weekday + ordinal, e.g. MonThird, MonLast, SunSecond
    std::size_t consumed = 0;
    const int wday = parse_weekday_prefix(d_part, consumed);
    if (wday >= 0) {
      const int ord = parse_ordinal(std::string_view(d_part).substr(consumed));
      if (ord == 0) return false;
      if (day_of_week(date.year, date.month, date.day) != wday) return false;
      if (ord > 0) {
        const int occurrence = (date.day - 1) / 7 + 1;
        return occurrence == ord;
      }
      // Last occurrence in month
      const int dim = days_in_month(date.year, date.month);
      return date.day + 7 > dim;
    }
    return false;
  }

  // Space-separated "Jan 1" or "1 Jan"
  std::istringstream iss(spec);
  std::string a, b;
  if (!(iss >> a >> b)) return false;
  int month = parse_month_name(a);
  int day = parse_uint(b);
  if (month < 1) {
    day = parse_uint(a);
    month = parse_month_name(b);
  }
  if (month < 1 || month > 12 || day < 1 || day > 31) return false;
  return date.month == month && date.day == day;
}

bool is_valid_calendar_date_spec(std::string_view spec) {
  std::string trimmed = trim(spec);
  if (trimmed.empty()) return false;
  if (trimmed.find('\t') != std::string::npos || trimmed.find('\n') != std::string::npos ||
      trimmed.find('\r') != std::string::npos) {
    return false;
  }
  // Test against a leap year and common year to validate syntax.
  for (int m = 1; m <= 12; ++m) {
    const int dim = days_in_month(2024, m);
    for (int d = 1; d <= dim; ++d) {
      if (matches_calendar_date(trimmed, CalendarDate{2024, m, d})) return true;
    }
  }
  return false;
}

std::filesystem::path CalendarStore::default_user_calendar_path() {
  const char* home = std::getenv("HOME");
  if (!home || !*home) return ".calendar/calendar";
  return std::filesystem::path(home) / ".calendar" / "calendar";
}

std::vector<std::string> CalendarStore::list_system_calendars(const std::filesystem::path& system_dir) {
  std::vector<std::string> names;
  std::error_code ec;
  if (!std::filesystem::is_directory(system_dir, ec)) return names;
  for (const auto& entry : std::filesystem::directory_iterator(system_dir, ec)) {
    if (!entry.is_regular_file(ec)) continue;
    const std::string name = entry.path().filename().string();
    if (name.starts_with("calendar.") && name != "calendar.all") {
      names.push_back(name);
    }
  }
  std::ranges::sort(names);
  return names;
}

std::expected<void, std::string> CalendarStore::load(const std::filesystem::path& user_file,
                                                     const std::filesystem::path& system_dir) {
  user_file_ = user_file;
  system_dir_ = system_dir;
  user_lines_.clear();
  entries_.clear();

  std::error_code ec;
  if (std::filesystem::exists(user_file_, ec)) {
    auto text = read_file_text(user_file_);
    if (!text) return std::unexpected(text.error());
    std::istringstream iss(*text);
    std::string line;
    while (std::getline(iss, line)) {
      if (!line.empty() && line.back() == '\r') line.pop_back();
      user_lines_.push_back(std::move(line));
    }
  }
  reparse_loaded();
  return {};
}

void CalendarStore::reparse_loaded() {
  entries_.clear();
  std::set<std::filesystem::path> visited;
  std::error_code ec;
  const auto canon = std::filesystem::weakly_canonical(user_file_, ec);
  if (!canon.empty()) visited.insert(canon);
  parse_lines_recursive(user_lines_, user_file_.filename().string(), true,
                        user_file_.parent_path(), user_file_.parent_path(), system_dir_,
                        visited, 0, entries_);
}

std::expected<void, std::string> CalendarStore::save() const {
  std::error_code ec;
  if (!user_file_.parent_path().empty()) {
    std::filesystem::create_directories(user_file_.parent_path(), ec);
    if (ec) return std::unexpected("Cannot create directory: " + ec.message());
  }
  const std::filesystem::path tmp = user_file_.string() + ".tmp";
  {
    std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
    if (!out) return std::unexpected("Cannot write " + tmp.string());
    for (const auto& line : user_lines_) {
      out << line << '\n';
    }
    if (!out.good()) return std::unexpected("Write error on " + tmp.string());
  }
  std::filesystem::rename(tmp, user_file_, ec);
  if (ec) {
    std::filesystem::remove(tmp, ec);
    return std::unexpected("Cannot replace " + user_file_.string());
  }
  return {};
}

std::vector<CalendarEntry> CalendarStore::entries_for_date(CalendarDate date) const {
  std::vector<CalendarEntry> result;
  for (const auto& entry : entries_) {
    if (matches_calendar_date(entry.date_spec, date)) result.push_back(entry);
  }
  return result;
}

std::vector<int> CalendarStore::marked_days_in_month(int year, int month) const {
  std::vector<int> days;
  const int dim = days_in_month(year, month);
  for (int d = 1; d <= dim; ++d) {
    const CalendarDate date{year, month, d};
    const bool any = std::ranges::any_of(entries_, [&](const CalendarEntry& e) {
      return matches_calendar_date(e.date_spec, date);
    });
    if (any) days.push_back(d);
  }
  return days;
}

std::expected<void, std::string> CalendarStore::add_entry(std::string_view date_spec,
                                                          std::string_view description) {
  const std::string spec = trim(date_spec);
  const std::string desc = trim(description);
  if (!is_valid_calendar_date_spec(spec)) return std::unexpected("Invalid calendar(1) date specification");
  if (desc.empty() || desc.find('\n') != std::string::npos || desc.find('\r') != std::string::npos) {
    return std::unexpected("Description must be a non-empty single line");
  }
  user_lines_.push_back(spec + "\t" + desc);
  reparse_loaded();
  return {};
}

std::expected<void, std::string> CalendarStore::update_entry(std::size_t line_index,
                                                             std::string_view date_spec,
                                                             std::string_view description) {
  if (line_index >= user_lines_.size()) return std::unexpected("Invalid entry index");
  const std::string spec = trim(date_spec);
  const std::string desc = trim(description);
  if (!is_valid_calendar_date_spec(spec)) return std::unexpected("Invalid calendar(1) date specification");
  if (desc.empty() || desc.find('\n') != std::string::npos || desc.find('\r') != std::string::npos) {
    return std::unexpected("Description must be a non-empty single line");
  }
  user_lines_[line_index] = spec + "\t" + desc;
  reparse_loaded();
  return {};
}

std::expected<void, std::string> CalendarStore::remove_entry(std::size_t line_index) {
  if (line_index >= user_lines_.size()) return std::unexpected("Invalid entry index");
  user_lines_.erase(user_lines_.begin() + static_cast<std::ptrdiff_t>(line_index));
  reparse_loaded();
  return {};
}

bool CalendarStore::has_include(std::string_view name) const {
  const std::string target = "#include <" + std::string(name) + ">";
  const std::string target_q = "#include \"" + std::string(name) + "\"";
  return std::ranges::any_of(user_lines_, [&](const std::string& line) {
    const std::string t = trim(line);
    return t == target || t == target_q;
  });
}

std::expected<void, std::string> CalendarStore::set_include(std::string_view name, bool enabled) {
  if (name.empty() || name.find('/') != std::string::npos || name.find('\n') != std::string::npos) {
    return std::unexpected("Invalid calendar include name");
  }
  const std::string target = "#include <" + std::string(name) + ">";
  const std::string target_q = "#include \"" + std::string(name) + "\"";
  std::erase_if(user_lines_, [&](const std::string& line) {
    const std::string t = trim(line);
    return t == target || t == target_q;
  });
  if (enabled) {
    user_lines_.insert(user_lines_.begin(), target);
  }
  reparse_loaded();
  return {};
}

}  // namespace midnight
