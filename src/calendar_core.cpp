// Copyright (c) 2026 Lucas Holt
// SPDX-License-Identifier: BSD-2-Clause
#include "calendar_core.hpp"
#include "icalendar.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cstdlib>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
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

// MidnightBSD calendar(1) accepts YYYY/MM/DD for a single occurrence.
std::optional<CalendarDate> fixed_date(std::string_view spec) {
  if (spec.size() != 10 || spec[4] != '/' || spec[7] != '/') return std::nullopt;
  CalendarDate date{parse_uint(spec.substr(0, 4)), parse_uint(spec.substr(5, 2)), parse_uint(spec.substr(8))};
  if (date.year < 1 || date.day < 1 || date.day > days_in_month(date.year, date.month)) return std::nullopt;
  return date;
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
      if (text.substr(i).starts_with("//") && (i == 0 || std::isspace(static_cast<unsigned char>(text[i - 1])))) {
        const auto end = text.find('\n', i);
        if (end == std::string_view::npos) break;
        i = end;
        out.push_back('\n');
      } else if (text.substr(i).starts_with("/*")) {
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

constexpr std::size_t max_file_bytes = 2 * 1024 * 1024;
constexpr std::size_t max_lines = 65536;
constexpr std::size_t max_spec_bytes = 256;

struct Descriptor {
  int fd;
  ~Descriptor() { if (fd >= 0) close(fd); }
};

struct IncludeBudget {
  std::size_t attempts = 256;
  std::size_t bytes = 8 * 1024 * 1024;
  std::size_t lines = max_lines;
  std::set<std::filesystem::path> visited;
};

// Resolve relative to an already opened directory. In particular, locale
// subdirectories are legal in calendar(1) includes, but escaping is not.
std::expected<std::optional<std::string>, std::string> read_calendar(
    int directory, const std::filesystem::path& name, std::size_t limit) {
  Descriptor file{openat(directory, name.c_str(),
      O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC | O_RESOLVE_BENEATH | O_NOCTTY)};
  if (file.fd < 0) {
    if (errno == ENOENT) return std::nullopt;
    return std::unexpected(std::strerror(errno));
  }
  struct stat st{};
  if (fstat(file.fd, &st) != 0 || !S_ISREG(st.st_mode))
    return std::unexpected("Expected a regular calendar file");
  if (st.st_size < 0 || static_cast<std::size_t>(st.st_size) > limit)
    return std::unexpected("Calendar file too large");
  std::string text;
  char buffer[8192];
  for (;;) {
    const auto n = read(file.fd, buffer, sizeof(buffer));
    if (n < 0 && errno == EINTR) continue;
    if (n < 0) return std::unexpected(std::strerror(errno));
    if (n == 0) break;
    if (text.size() + n > limit) return std::unexpected("Calendar file too large");
    text.append(buffer, n);
  }
  if (text.find('\0') != std::string::npos) return std::unexpected("Binary calendar file");
  return text;
}

std::vector<std::string> split_lines(const std::string& text) {
  std::vector<std::string> lines;
  std::istringstream input(text);
  std::string line;
  while (std::getline(input, line)) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    lines.push_back(std::move(line));
    if (lines.size() > max_lines) break;
  }
  return lines;
}

bool safe_include(const std::filesystem::path& path) {
  const auto& name = path.native();
  return !path.empty() && !path.is_absolute() && name.find_first_of("\r\n<>\"") == std::string::npos &&
      !name.contains('\0') && !name.contains("/*") &&
      std::ranges::none_of(path, [](const auto& part) { return part == ".." || part == "."; });
}

void parse_lines_recursive(const std::vector<std::string>& lines, const std::string& source,
                           bool editable, const std::vector<std::filesystem::path>& roots,
                           IncludeBudget& budget, int depth, std::vector<CalendarEntry>& out) {
  std::optional<std::size_t> previous;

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

    if (line.starts_with('#')) {
      if (depth < 8 && budget.attempts && budget.bytes && budget.lines) {
        if (const auto inc = parse_include_name(trimmed); inc && safe_include(*inc)) {
          --budget.attempts;
          for (const auto& base : roots) {
            const auto candidate = base / *inc;
            if (budget.visited.contains(candidate)) break;
            Descriptor dir{open(base.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW)};
            if (dir.fd < 0) continue;
            auto content = read_calendar(dir.fd, *inc, std::min(max_file_bytes, budget.bytes));
            if (!content) break;
            if (!*content) continue;
            budget.visited.insert(candidate);
            budget.bytes -= (**content).size();
            const auto included = split_lines(**content);
            if (included.size() > budget.lines) {
              budget.lines = 0;
              break;
            }
            budget.lines -= included.size();
            parse_lines_recursive(included, candidate.filename().string(), false, roots,
                                  budget, depth + 1, out);
            break;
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

    // calendar(1) only continues a preceding record in this file on a tab.
    if (line.front() == '\t') {
      if (previous) {
        auto& entry = out[*previous];
        entry.description += "\n" + trimmed;
        entry.continuations.push_back(line_idx);
        if (line != lines[line_idx]) entry.editable = false;
      }
      ++line_idx;
      continue;
    }

    const auto tab = line.find('\t');
    if (tab == std::string::npos) {
      ++line_idx;
      continue;
    }
    previous.reset();
    std::string spec = trim(std::string_view(line).substr(0, tab));
    std::string desc = trim(std::string_view(line).substr(tab + 1));
    if (spec.empty() || desc.empty()) {
      ++line_idx;
      continue;
    }
    const bool variable = !spec.empty() && spec.back() == '*';
    previous = out.size();
    out.push_back(CalendarEntry{
        .date_spec = std::move(spec),
        .description = std::move(desc),
        .source = source,
        // Rewriting part of a block comment could expose hidden directives.
        .editable = editable && line == lines[line_idx],
        .variable = variable,
        .line_index = line_idx,
        .continuations = {},
    });
    ++line_idx;
  }
}

std::expected<std::string, std::string> event_line(std::string_view date_spec, std::string_view description) {
  if (!is_valid_calendar_date_spec(date_spec)) return std::unexpected("Invalid calendar(1) date specification");
  const auto desc = trim(description);
  if (desc.empty() || description.contains('\0') || description.find_first_of("\r\n") != std::string_view::npos)
    return std::unexpected("Description must be a non-empty single line");
  auto line = trim(date_spec) + "\t" + desc;
  if (strip_c_comments(line) != line)
    return std::unexpected("Description contains a calendar(1) comment delimiter");
  return line;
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
  if (date_spec.size() > max_spec_bytes || date.year < 1 || date.year > 65535 ||
      date.day < 1 || date.day > days_in_month(date.year, date.month)) return false;
  std::string spec = trim(date_spec);
  if (spec.empty()) return false;
  if (spec.back() == '*') spec.pop_back();
  spec = trim(spec);
  if (spec.empty()) return false;

  if (auto fixed = fixed_date(spec)) return *fixed == date;
  const std::string low = to_lower(spec);
  if (low.starts_with("easter")) {
    int offset = 0;
    const std::string rest = trim(std::string_view(low).substr(6));
    if (!rest.empty()) {
      if (rest.front() != '+' && rest.front() != '-') return false;
      const int sign = rest.front() == '-' ? -1 : 1;
      const int val = parse_uint(trim(std::string_view(rest).substr(1)));
      if (val < 0 || val > 366) return false;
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
  std::string extra;
  if (!(iss >> a >> b) || (iss >> extra)) return false;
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
  if (spec.size() > max_spec_bytes || spec.contains('\0') || spec.find_first_of("\t\n\r") != std::string_view::npos)
    return false;
  std::string trimmed = trim(spec);
  if (trimmed.empty()) return false;
  if (fixed_date(trimmed)) return true;
  // Test against a leap year.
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
  for (std::filesystem::directory_iterator it(system_dir, ec), end; !ec && it != end; it.increment(ec)) {
    const auto& entry = *it;
    if (!std::filesystem::is_regular_file(entry.symlink_status(ec))) continue;
    const std::string name = entry.path().filename().string();
    if (name.starts_with("calendar.") && name != "calendar.all" && safe_include(name)) {
      names.push_back(name);
    }
  }
  std::ranges::sort(names);
  return names;
}

std::expected<void, std::string> CalendarStore::load(const std::filesystem::path& user_file,
                                                     const std::filesystem::path& system_dir) {
  std::error_code ec;
  auto path = std::filesystem::absolute(user_file, ec);
  if (ec || path.filename().empty()) return std::unexpected("Invalid calendar path");
  Descriptor dir{open(path.parent_path().c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC)};
  std::optional<std::string> original;
  if (dir.fd < 0) {
    if (errno != ENOENT) return std::unexpected(std::strerror(errno));
  } else {
    auto text = read_calendar(dir.fd, path.filename(), max_file_bytes);
    if (!text) return std::unexpected(text.error());
    original = std::move(*text);
  }
  if (original && is_icalendar(*original))
    return std::unexpected("Use Import to convert an iCalendar file into reminders.");
  auto lines = original ? split_lines(*original) : std::vector<std::string>{};
  if (lines.size() > max_lines) return std::unexpected("Too many calendar lines");
  user_file_ = std::move(path);
  system_dir_ = system_dir;
  original_ = std::move(original);
  user_lines_ = std::move(lines);
  reparse_loaded();
  return {};
}

std::expected<CalendarImport, std::string> CalendarStore::import_icalendar(const std::filesystem::path& source) {
  if (user_file_.empty()) return std::unexpected("Open a calendar before importing.");
  std::error_code ec;
  const auto path = std::filesystem::absolute(source, ec);
  if (ec || path.filename().empty()) return std::unexpected("Invalid iCalendar path");
  Descriptor dir{open(path.parent_path().c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC)};
  if (dir.fd < 0) return std::unexpected(std::strerror(errno));
  auto text = read_calendar(dir.fd, path.filename(), max_file_bytes);
  if (!text) return std::unexpected(text.error());
  if (!*text) return std::unexpected("iCalendar file not found");
  auto result = convert_icalendar(**text);
  if (!result) return result;

  std::set<std::string> seen;
  std::size_t size = 0;
  for (const auto& line : user_lines_) size += line.size() + 1;
  for (const auto& entry : entries_) {
    if (entry.editable) seen.insert(entry.date_spec + "\t" + entry.description);
  }
  std::erase_if(result->lines, [&](const auto& line) {
    if (seen.insert(line).second) return false;
    ++result->duplicates;
    return true;
  });
  if (result->lines.empty()) return result;
  for (const auto& line : result->lines) {
    const auto tab = line.find('\t');
    if (tab == std::string::npos) return std::unexpected("Invalid converted reminder");
    const std::string_view record(line);
    auto checked = event_line(record.substr(0, tab), record.substr(tab + 1));
    if (!checked || *checked != line) return std::unexpected("Invalid converted reminder");
    size += line.size() + 1;
  }
  if (size > max_file_bytes || user_lines_.size() + result->lines.size() > max_lines)
    return std::unexpected("The imported reminders would exceed the calendar file limits.");
  const auto first = user_lines_.size();
  user_lines_.insert(user_lines_.end(), result->lines.begin(), result->lines.end());
  reparse_loaded();
  const auto added = std::ranges::count_if(entries_, [first](const CalendarEntry& e) {
    return e.editable && e.line_index >= first;
  });
  if (static_cast<std::size_t>(added) != result->lines.size()) {
    user_lines_.resize(first);
    reparse_loaded();
    return std::unexpected("Check the destination calendar for an unclosed comment.");
  }
  return result;
}

void CalendarStore::reparse_loaded() {
  entries_.clear();
  IncludeBudget budget;
  budget.visited.insert(user_file_);
  std::vector<std::filesystem::path> roots{user_file_.parent_path()};
  if (system_dir_ == "/usr/share/calendar") roots.emplace_back("/usr/local/share/calendar");
  roots.push_back(system_dir_);
  parse_lines_recursive(user_lines_, user_file_.filename().string(), true, roots, budget, 0, entries_);
}

std::expected<void, std::string> CalendarStore::save() {
  if (user_file_.empty()) return std::unexpected("No calendar loaded");
  std::string text;
  if (user_lines_.size() > max_lines) return std::unexpected("Too many calendar lines");
  for (const auto& line : user_lines_) {
    if (text.size() + line.size() + 1 > max_file_bytes) return std::unexpected("Calendar file too large");
    text += line;
    text += '\n';
  }
  const auto parent = user_file_.parent_path();
  if (mkdir(parent.c_str(), 0700) != 0 && errno != EEXIST) return std::unexpected(std::strerror(errno));
  Descriptor dir{open(parent.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC)};
  if (dir.fd < 0) return std::unexpected(std::strerror(errno));
  const auto name = user_file_.filename();
  auto current = read_calendar(dir.fd, name, max_file_bytes);
  if (!current || *current != original_)
    return std::unexpected("Calendar changed or became inaccessible. Reload before saving.");
  if (original_ && faccessat(dir.fd, name.c_str(), W_OK, 0) != 0)
    return std::unexpected("Calendar is read-only");

  char temporary[] = ".calendar.XXXXXXXX";
  int fd = mkostempsat(dir.fd, temporary, 0, O_CLOEXEC);
  if (fd < 0) return std::unexpected(std::strerror(errno));
  std::size_t offset = 0;
  int error = 0;
  while (offset < text.size()) {
    const auto n = write(fd, text.data() + offset, text.size() - offset);
    if (n < 0 && errno == EINTR) continue;
    if (n <= 0) { error = n < 0 ? errno : EIO; break; }
    offset += n;
  }
  if (!error && fsync(fd) != 0) error = errno;
  if (close(fd) != 0 && !error) error = errno;
  if (!error && renameat(dir.fd, temporary, dir.fd, name.c_str()) != 0) error = errno;
  if (error) {
    unlinkat(dir.fd, temporary, 0);
    return std::unexpected(std::strerror(error));
  }
  original_ = std::move(text);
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
  auto line = event_line(date_spec, description);
  if (!line) return std::unexpected(line.error());
  user_lines_.push_back(std::move(*line));
  reparse_loaded();
  return {};
}

std::expected<void, std::string> CalendarStore::update_entry(std::size_t line_index,
                                                             std::string_view date_spec,
                                                             std::string_view description) {
  const auto entry = std::ranges::find_if(entries_, [&](const CalendarEntry& e) {
    return e.editable && e.line_index == line_index;
  });
  if (entry == entries_.end()) return std::unexpected("Invalid entry index");
  auto line = event_line(date_spec, description);
  if (!line) return std::unexpected(line.error());
  user_lines_[line_index] = std::move(*line);
  reparse_loaded();
  return {};
}

std::expected<void, std::string> CalendarStore::remove_entry(std::size_t line_index) {
  const auto entry = std::ranges::find_if(entries_, [&](const CalendarEntry& e) {
    return e.editable && e.line_index == line_index;
  });
  if (entry == entries_.end()) return std::unexpected("Invalid entry index");
  std::size_t index = 0;
  std::erase_if(user_lines_, [&](const std::string&) {
    const auto current = index++;
    return current == line_index || std::ranges::binary_search(entry->continuations, current);
  });
  reparse_loaded();
  return {};
}

bool CalendarStore::has_include(std::string_view name) const {
  const std::string target = "#include <" + std::string(name) + ">";
  const std::string target_q = "#include \"" + std::string(name) + "\"";
  return std::ranges::any_of(user_lines_, [&](const std::string& line) {
    if (!line.starts_with('#')) return false;
    const std::string t = trim(line);
    return t == target || t == target_q;
  });
}

std::expected<void, std::string> CalendarStore::set_include(std::string_view name, bool enabled) {
  if (!safe_include(name) || name.find('/') != std::string::npos) {
    return std::unexpected("Invalid calendar include name");
  }
  const std::string target = "#include <" + std::string(name) + ">";
  const std::string target_q = "#include \"" + std::string(name) + "\"";
  std::erase_if(user_lines_, [&](const std::string& line) {
    if (!line.starts_with('#')) return false;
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
