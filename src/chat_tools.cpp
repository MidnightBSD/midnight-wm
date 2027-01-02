// Copyright (c) 2026 Lucas Holt
// SPDX-License-Identifier: BSD-2-Clause
#include "chat_tools.hpp"
#include "chat_rate_limit.hpp"
#include <json-glib/json-glib.h>
#include <libsoup/soup.h>
#include <sqlite3.h>
#include <algorithm>
#include <charconv>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/utsname.h>
#include <unistd.h>
#if defined(__MidnightBSD__) || defined(__FreeBSD__)
#include <sys/types.h>
#include <sys/sysctl.h>
#include <sys/time.h>
#elif defined(__linux__)
#include <sys/sysinfo.h>
#endif

namespace midnight::chat {
namespace {
constexpr std::size_t output_limit = 8192;
template<class T> struct Unref { void operator()(T* p) const { if (p) g_object_unref(p); } };
template<class T> using Object = std::unique_ptr<T, Unref<T>>;
[[noreturn]] void fail(const std::string& text) { throw std::runtime_error(text); }
std::string safe_text(const char* text, std::size_t limit) {
  if (!text) return "";
  auto* valid = g_utf8_make_valid(text, -1);
  std::string result(valid); g_free(valid);
  if (result.size() > limit) {
    std::size_t end = limit;
    while (end && (static_cast<unsigned char>(result[end]) & 0xc0) == 0x80) --end;
    result.resize(end); result += "…";
  }
  return result;
}
struct Json {
  Object<JsonParser> parser{json_parser_new()};
  explicit Json(const std::string& data) {
    if (data.size() > 1024 * 1024 || !json_parser_load_from_data(parser.get(), data.c_str(), data.size(), nullptr)) fail("Invalid tool JSON.");
  }
  JsonObject* object() const {
    auto* root = json_parser_get_root(parser.get());
    if (!root || !JSON_NODE_HOLDS_OBJECT(root)) fail("Expected a tool JSON object.");
    return json_node_get_object(root);
  }
};
std::string field(JsonObject* o, const char* key, bool optional = false) {
  if (!json_object_has_member(o, key)) { if (optional) return ""; fail(std::string("Missing tool argument: ") + key); }
  auto* node = json_object_get_member(o, key);
  if (!JSON_NODE_HOLDS_VALUE(node) || json_node_get_value_type(node) != G_TYPE_STRING) fail("Tool arguments must be text.");
  const char* text = json_node_get_string(node);
  if (!text || !g_utf8_validate(text, -1, nullptr)) fail("Invalid tool text.");
  return text;
}
std::string query(JsonObject* o) {
  auto q = field(o, "query");
  if (q.empty() || q.size() > 256 || std::all_of(q.begin(), q.end(), [](unsigned char c) { return g_ascii_isspace(c); }))
    fail("Search query must contain 1–256 bytes of text.");
  for (unsigned char c : q) if (c < 32 || c == 127) fail("Search query contains control characters.");
  return q;
}
void only(JsonObject* o, std::initializer_list<const char*> keys) {
  auto* members = json_object_get_members(o);
  bool valid = true;
  for (auto* m = members; m; m = m->next) {
    if (std::none_of(keys.begin(), keys.end(), [&](const char* key) { return std::strcmp(key, static_cast<const char*>(m->data)) == 0; })) valid = false;
  }
  g_list_free(members);
  if (!valid) fail("Unknown tool argument.");
}
// A per-tool cancellation token has a 15-second deadline and follows Stop.
// Join before releasing the token, so neither timer nor parent callback outlives it.
struct Deadline {
  Object<GCancellable> token{g_cancellable_new()};
  GCancellable* parent;
  gulong handler{};
  std::mutex mutex;
  std::condition_variable wake;
  bool done{};
  std::thread timer;
  explicit Deadline(GCancellable* p) : parent(p) {
    timer = std::thread([this] {
      std::unique_lock lock(mutex);
      if (!wake.wait_for(lock, std::chrono::seconds(15), [this] { return done; }))
        g_cancellable_cancel(token.get());
    });
    handler = g_cancellable_connect(parent, G_CALLBACK(+[](GCancellable*, gpointer data) {
      g_cancellable_cancel(G_CANCELLABLE(data));
    }), token.get(), nullptr);
  }
  ~Deadline() {
    { std::lock_guard lock(mutex); done = true; }
    wake.notify_all(); timer.join();
    if (handler) g_cancellable_disconnect(parent, handler);
  }
};
std::string locate(const std::string& query, GCancellable* cancel, const ToolPaths& paths) {
  std::string pattern = "*";
  for (char c : query) { if (std::strchr("*?[]\\", c)) pattern += '\\'; pattern += c; }
  pattern += '*';
  Deadline deadline(cancel);
  Object<GSubprocess> child{g_subprocess_new(static_cast<GSubprocessFlags>(G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_SILENCE),
      nullptr, paths.locate.c_str(), "-0", "-i", "-l", "100", "--", pattern.c_str(), nullptr)};
  if (!child) fail("Could not start locate.");
  auto* stream = g_subprocess_get_stdout_pipe(child.get());
  std::string data;
  char buffer[4096];
  bool truncated = false, failed = false;
  for (;;) {
    auto n = g_input_stream_read(stream, buffer, sizeof(buffer), deadline.token.get(), nullptr);
    if (n < 0) { failed = true; break; }
    if (n == 0) break;
    if (data.size() + static_cast<std::size_t>(n) > 64 * 1024) { truncated = true; break; }
    data.append(buffer, static_cast<std::size_t>(n));
  }
  if (failed || truncated) g_subprocess_force_exit(child.get());
  if (!g_subprocess_wait(child.get(), deadline.token.get(), nullptr)) {
    g_subprocess_force_exit(child.get()); g_subprocess_wait(child.get(), nullptr, nullptr); failed = true;
  }
  if (failed) fail("File search stopped or timed out.");
  if (!truncated && !g_subprocess_get_successful(child.get())) fail("File search failed. The locate database may be unavailable.");
  std::string result = "Indexed filename matches (database may be stale; file contents are not read):\n";
  std::size_t pos = 0; unsigned count = 0;
  while (pos < data.size() && count < 20) {
    const auto end = data.find('\0', pos); if (end == std::string::npos) break;
    const auto path = data.substr(pos, end - pos); pos = end + 1;
    if (path.empty() || path.front() != '/' || access(path.c_str(), R_OK) != 0) continue;
    const auto row = safe_text(path.c_str(), 1024) + "\n";
    if (result.size() + row.size() > output_limit - 100) { truncated = true; break; }
    result += row; ++count;
  }
  if (!count) result += "No readable matches found.\n";
  if (truncated || pos < data.size() || count == 20) result += "Results limited; narrow the query for more matches.\n";
  return result;
}
std::string system_information() {
  struct utsname name{};
  if (uname(&name) != 0) fail("Could not read operating system information.");
  std::string result = std::string("Operating system: ") + name.sysname + " " + name.release + "\nArchitecture: " + name.machine + "\n";
  const auto cpus = sysconf(_SC_NPROCESSORS_ONLN);
  if (cpus > 0) result += "Online CPUs: " + std::to_string(cpus) + "\n";
#if defined(__MidnightBSD__) || defined(__FreeBSD__)
  char model[256]{}; size_t length = sizeof(model) - 1;
  if (sysctlbyname("hw.model", model, &length, nullptr, 0) == 0) result += "CPU: " + safe_text(model, 255) + "\n";
  uint64_t memory{}; length = sizeof(memory);
  if (sysctlbyname("hw.physmem", &memory, &length, nullptr, 0) == 0 && length == sizeof(memory))
    result += "Physical memory bytes: " + std::to_string(memory) + "\n";
  struct timeval boot{}; length = sizeof(boot);
  if (sysctlbyname("kern.boottime", &boot, &length, nullptr, 0) == 0 && length == sizeof(boot))
    result += "Uptime seconds: " + std::to_string(std::max<time_t>(0, time(nullptr) - boot.tv_sec)) + "\n";
#elif defined(__linux__)
  const auto proc = [](const char* path) {
    gchar* contents{}; gsize length{}; std::string data;
    if (g_file_get_contents(path, &contents, &length, nullptr)) {
      data.assign(contents, std::min<gsize>(length, 64 * 1024)); g_free(contents);
    }
    return data;
  };
  if (const auto model = proc_cpu_model(proc("/proc/cpuinfo")); !model.empty()) result += "CPU: " + model + "\n";
  const auto meminfo = proc("/proc/meminfo");
  if (const auto memory = proc_memory_bytes(meminfo)) result += "Physical memory bytes: " + std::to_string(*memory) + "\n";
  if (const auto avail = proc_available_memory_bytes(meminfo)) result += "Available memory bytes: " + std::to_string(*avail) + "\n";
  if (const auto uptime = proc_uptime_seconds(proc("/proc/uptime"))) result += "Uptime seconds: " + std::to_string(*uptime) + "\n";
  struct sysinfo si{};
  if (sysinfo(&si) == 0) result += "Processes: " + std::to_string(si.procs) + "\n";
#endif
  struct statvfs vfs{};
  if (statvfs("/", &vfs) == 0 && vfs.f_frsize > 0) {
    const auto unit = static_cast<unsigned long long>(vfs.f_frsize);
    result += "Root filesystem total bytes: " + std::to_string(static_cast<unsigned long long>(vfs.f_blocks) * unit) + "\n";
    result += "Root filesystem available bytes: " + std::to_string(static_cast<unsigned long long>(vfs.f_bavail) * unit) + "\n";
  }
  double loads[3];
  if (getloadavg(loads, 3) == 3) result += "Load averages (1/5/15 min): " + std::to_string(loads[0]) + ", " + std::to_string(loads[1]) + ", " + std::to_string(loads[2]) + "\n";
  return result;
}
std::string packages(const std::string& query, bool installed, GCancellable* cancel, const ToolPaths& paths, bool count_only = false) {
  sqlite3* raw = nullptr;
  const auto& path = installed ? paths.installed : paths.available;
  const int opened = sqlite3_open_v2(path.c_str(), &raw, SQLITE_OPEN_READONLY | SQLITE_OPEN_NOMUTEX, nullptr);
  std::unique_ptr<sqlite3, decltype(&sqlite3_close)> db(raw, sqlite3_close);
  if (opened != SQLITE_OK) fail(installed ? "Installed mport database unavailable." : "Cached mport repository index unavailable. Update it using Mport Manager.");
  sqlite3_db_config(raw, SQLITE_DBCONFIG_TRUSTED_SCHEMA, 0, nullptr);
  sqlite3_db_config(raw, SQLITE_DBCONFIG_DEFENSIVE, 1, nullptr);
  sqlite3_limit(raw, SQLITE_LIMIT_LENGTH, 64 * 1024);
  sqlite3_busy_timeout(raw, 1000);
  const auto start = std::chrono::steady_clock::now();
  struct Progress { GCancellable* cancel; std::chrono::steady_clock::time_point start; } progress{cancel, start};
  sqlite3_progress_handler(raw, 1000, +[](void* p) -> int {
    auto& state = *static_cast<Progress*>(p);
    return g_cancellable_is_cancelled(state.cancel) || std::chrono::steady_clock::now() - state.start > std::chrono::seconds(5);
  }, &progress);
  // Keep the count and preview on the same read-only database snapshot.
  if (sqlite3_exec(raw, "BEGIN", nullptr, nullptr, nullptr) != SQLITE_OK) fail("Could not read package database snapshot.");
  sqlite3_stmt* counts = nullptr;
  if (sqlite3_prepare_v2(raw, "SELECT count(*),coalesce(sum(CASE WHEN instr(lower(pkg),lower(?1))>0 OR instr(lower(comment),lower(?1))>0 THEN 1 ELSE 0 END),0) FROM packages", -1, &counts, nullptr) != SQLITE_OK)
    fail("Unsupported mport database schema.");
  std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> count_owner(counts, sqlite3_finalize);
  sqlite3_bind_text(counts, 1, query.c_str(), -1, SQLITE_TRANSIENT);
  if (sqlite3_step(counts) != SQLITE_ROW) fail("Package count failed or was cancelled.");
  const auto total = sqlite3_column_int64(counts, 0);
  const auto matches = sqlite3_column_int64(counts, 1);
  std::string result = installed ? "Exact installed package count: " : "Exact cached available package count (index may be stale): ";
  result += std::to_string(total) + "\n";
  if (count_only) return result;
  result += "Exact matches for the literal query: " + std::to_string(matches) + "\nPreview only (up to 20 rows; do not infer totals from preview length):\n";
  sqlite3_stmt* statement = nullptr;
  // Bound parameters and a literal substring query; the model cannot supply SQL or paths.
  if (sqlite3_prepare_v2(raw, "SELECT pkg,version,comment FROM packages WHERE instr(lower(pkg),lower(?1))>0 OR instr(lower(comment),lower(?1))>0 ORDER BY pkg LIMIT 20", -1, &statement, nullptr) != SQLITE_OK)
    fail("Unsupported mport database schema.");
  std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> owner(statement, sqlite3_finalize);
  sqlite3_bind_text(statement, 1, query.c_str(), -1, SQLITE_TRANSIENT);
  unsigned rows = 0; int status;
  while ((status = sqlite3_step(statement)) == SQLITE_ROW) {
    std::string row;
    for (int col = 0; col < 3; ++col) {
      if (col) row += " | ";
      row += safe_text(reinterpret_cast<const char*>(sqlite3_column_text(statement, col)), col == 2 ? 200 : 128);
    }
    if (result.size() + row.size() > output_limit - 100) { result += "Output limited.\n"; break; }
    result += row + "\n"; ++rows;
  }
  if (status != SQLITE_DONE && status != SQLITE_ROW) fail("Package query failed or was cancelled.");
  if (!rows) result += "No matches.\n";
  if (rows == 20) result += "Showing at most 20 matches. Narrow the query to refine results.\n";
  return result;
}
std::string run_readonly_command(GCancellable* cancel, const char* const argv[], const char* unavailable_error,
    std::size_t limit = 32 * 1024 * 1024, const char* directory = nullptr) {
  Deadline deadline(cancel);
  GError* err = nullptr;
  Object<GSubprocessLauncher> launcher{g_subprocess_launcher_new(
      static_cast<GSubprocessFlags>(G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_SILENCE))};
  if (directory) g_subprocess_launcher_set_cwd(launcher.get(), directory);
  Object<GSubprocess> child{g_subprocess_launcher_spawnv(launcher.get(), argv, &err)};
  if (!child) {
    g_clear_error(&err);
    fail(unavailable_error);
  }
  auto* stream = g_subprocess_get_stdout_pipe(child.get());
  std::string data;
  char buffer[8192];
  bool oversized = false, failed = false;
  for (;;) {
    auto n = g_input_stream_read(stream, buffer, sizeof(buffer), deadline.token.get(), nullptr);
    if (n < 0) { failed = true; break; }
    if (n == 0) break;
    if (data.size() + static_cast<std::size_t>(n) > limit) { oversized = true; break; }
    data.append(buffer, static_cast<std::size_t>(n));
  }
  if (failed || oversized) g_subprocess_force_exit(child.get());
  if (!g_subprocess_wait(child.get(), deadline.token.get(), nullptr)) {
    g_subprocess_force_exit(child.get());
    g_subprocess_wait(child.get(), nullptr, nullptr);
    failed = true;
  }
  if (failed) fail("Local query stopped or timed out.");
  if (oversized) fail("Local query exceeded the output limit.");
  if (!g_subprocess_get_successful(child.get())) fail(unavailable_error);
  return data;
}
std::string man_page(JsonObject* o, GCancellable* cancel) {
  only(o, {"name", "section", "start_line"});
  const auto name = field(o, "name");
  const auto section = field(o, "section", true);
  if (name.empty() || name.size() > 96 || !g_ascii_isalnum(name.front()) || name.contains("..") ||
      name.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.+-") != std::string::npos)
    fail("Give a manual page name without options, spaces or paths.");
  if (json_object_has_member(o, "section") && (section.empty() || section.size() > 5 ||
      section.front() < '1' || section.front() > '9' ||
      !std::all_of(section.begin(), section.end(), [](unsigned char c) { return g_ascii_isalnum(c); })))
    fail("Invalid manual section.");
  std::size_t start = 1;
  if (json_object_has_member(o, "start_line")) {
    auto* value = json_object_get_member(o, "start_line");
    if (!JSON_NODE_HOLDS_VALUE(value) || json_node_get_value_type(value) != G_TYPE_INT64 ||
        json_node_get_int(value) < 1 || json_node_get_int(value) > 100000) fail("Invalid manual starting line.");
    start = json_node_get_int(value);
  }
  // Only installed manuals. No PATH, MANPATH, pager, shell, or user-supplied filenames.
  std::string path, found, directory;
  for (char digit : std::string_view("182345679")) {
    if (!section.empty() && section.front() != digit) continue;
    const auto suffix = section.empty() ? std::string(1, digit) : section;
    for (const char* root : {"/usr/share/man", "/usr/local/share/man", "/usr/local/man"}) {
      for (const char* compression : {"", ".gz"}) {
        const auto file = std::string(root) + "/man" + digit + "/" + name + "." + suffix + compression;
        std::error_code ec;
        auto resolved = std::filesystem::canonical(file, ec);
        if (ec || resolved.parent_path() != std::filesystem::path(root) / ("man" + std::string(1, digit))) continue;
        struct stat st{};
        if (stat(resolved.c_str(), &st) != 0 || !S_ISREG(st.st_mode) || st.st_uid != 0 ||
            (st.st_mode & 0022) || st.st_size > 4 * 1024 * 1024) continue;
        directory = root;
        path = resolved.string();
        found = suffix;
        break;
      }
      if (!path.empty()) break;
    }
    if (!path.empty()) break;
  }
  if (path.empty()) fail("No installed manual page found for that name and section.");
  const char* formatter = access("/usr/bin/mandoc", X_OK) == 0 ? "/usr/bin/mandoc" : "/usr/local/bin/mandoc";
  const char* argv[]{formatter, "-T", "ascii", path.c_str(), nullptr};
  // Resolve relative roff includes against the manual tree, never the working directory.
  auto raw = run_readonly_command(cancel, argv, "Cannot format the manual page. Check that mandoc is installed.",
      4 * 1024 * 1024, directory.c_str());
  if (!raw.ends_with('\n')) raw += '\n';
  std::string result = name + "(" + found + ")\n";
  std::size_t number = 1;
  std::string line;
  for (char c : raw) {
    if (c == '\n') {
      if (number >= start) {
        if (line.size() > output_limit - 256) {
          line.resize(output_limit - 256);
          line += " [line truncated]";
        }
        if (result.size() + line.size() + 80 > output_limit) {
          if (number <= 100000)
            result += "[Truncated. Continue with start_line " + std::to_string(number) + ".]\n";
          else result += "[Truncated at the manual line limit.]\n";
          return result;
        }
        result += line + "\n";
      }
      line.clear();
      ++number;
    } else if (c == '\b') {
      if (!line.empty()) line.pop_back();
    } else if (c == '\t' || g_ascii_isprint(c)) line += c;
  }
  if (number <= start) fail("No text at that line of the manual.");
  return result;
}
#if defined(__linux__) || (defined(__FreeBSD__) && !defined(__MidnightBSD__))
bool contains_ci(std::string_view haystack, std::string_view needle) {
  if (needle.empty()) return true;
  if (needle.size() > haystack.size()) return false;
  return std::search(haystack.begin(), haystack.end(), needle.begin(), needle.end(), [](char a, char b) {
    return g_ascii_tolower(static_cast<gchar>(a)) == g_ascii_tolower(static_cast<gchar>(b));
  }) != haystack.end();
}
template<class ParseLine>
std::string format_package_list(const std::string& raw, const std::string& query, bool installed, bool count_only, ParseLine&& parse_line) {
  std::size_t total = 0, matches = 0, rows = 0;
  std::string preview;
  bool preview_truncated = false;
  std::size_t pos = 0;
  while (pos < raw.size()) {
    auto end = raw.find('\n', pos);
    if (end == std::string::npos) end = raw.size();
    std::string_view line = std::string_view(raw).substr(pos, end - pos);
    pos = end + 1;
    if (line.empty()) continue;
    std::string_view pkg, version, summary;
    if (!parse_line(line, pkg, version, summary)) continue;
    ++total;
    if (count_only) continue;
    if (contains_ci(pkg, query) || contains_ci(summary, query)) {
      ++matches;
      if (rows < 20 && !preview_truncated) {
        std::string row = safe_text(std::string(pkg).c_str(), 128);
        if (!version.empty()) row += " | " + safe_text(std::string(version).c_str(), 128);
        row += " | " + safe_text(std::string(summary).c_str(), 200) + "\n";
        if (preview.size() + row.size() > output_limit - 256) {
          preview += "Output limited.\n";
          preview_truncated = true;
        } else {
          preview += row;
          ++rows;
        }
      }
    }
  }
  std::string result = installed ? "Exact installed package count: " : "Exact cached available package count (index may be stale): ";
  result += std::to_string(total) + "\n";
  if (count_only) return result;
  result += "Exact matches for the literal query: " + std::to_string(matches) + "\nPreview only (up to 20 rows; do not infer totals from preview length):\n";
  result += preview;
  if (!rows) result += "No matches.\n";
  if (matches > 20 || rows == 20) result += "Showing at most 20 matches. Narrow the query to refine results.\n";
  return result;
}
#endif
#if defined(__linux__)
std::string apt_packages(const std::string& query, bool installed, GCancellable* cancel, const ToolPaths& paths, bool count_only = false) {
  std::string raw;
  if (installed) {
    const char* const argv[] = {paths.dpkg_query.c_str(), "-W", "-f=${Package}\t${Version}\t${binary:Summary}\t${db:Status-Abbrev}\n", nullptr};
    raw = run_readonly_command(cancel, argv, "Installed dpkg package database unavailable.");
  } else {
    const char* const argv[] = {paths.apt_cache.c_str(), "search", ".", nullptr};
    raw = run_readonly_command(cancel, argv, "APT package cache unavailable. Run apt update first.");
  }
  return format_package_list(raw, query, installed, count_only,
      [installed](std::string_view line, std::string_view& pkg, std::string_view& version, std::string_view& summary) {
        if (installed) {
          const auto t1 = line.find('\t');
          const auto t2 = t1 == std::string_view::npos ? std::string_view::npos : line.find('\t', t1 + 1);
          const auto t3 = t2 == std::string_view::npos ? std::string_view::npos : line.find('\t', t2 + 1);
          if (t3 == std::string_view::npos) return false;
          const auto status = line.substr(t3 + 1);
          if (status.size() < 2 || status[0] != 'i' || status[1] != 'i') return false;
          pkg = line.substr(0, t1);
          version = line.substr(t1 + 1, t2 - t1 - 1);
          summary = line.substr(t2 + 1, t3 - t2 - 1);
          return true;
        }
        const auto sep = line.find(" - ");
        if (sep == std::string_view::npos) return false;
        pkg = line.substr(0, sep);
        summary = line.substr(sep + 3);
        return true;
      });
}
#elif defined(__FreeBSD__) && !defined(__MidnightBSD__)
std::string pkg_packages(const std::string& query, bool installed, GCancellable* cancel, const ToolPaths& paths, bool count_only = false) {
  const char* const argv[] = {paths.pkg.c_str(), installed ? "query" : "rquery", "-a", "%n\t%v\t%c", nullptr};
  const auto raw = run_readonly_command(cancel, argv,
      installed ? "Installed pkg database unavailable." : "Cached pkg repository catalog unavailable. Run pkg update first.");
  return format_package_list(raw, query, installed, count_only,
      [](std::string_view line, std::string_view& pkg, std::string_view& version, std::string_view& summary) {
        const auto t1 = line.find('\t');
        const auto t2 = t1 == std::string_view::npos ? std::string_view::npos : line.find('\t', t1 + 1);
        if (t2 == std::string_view::npos) return false;
        pkg = line.substr(0, t1);
        version = line.substr(t1 + 1, t2 - t1 - 1);
        summary = line.substr(t2 + 1);
        return true;
      });
}
#endif
std::string web(const Settings& settings, const std::string& query, GCancellable* cancel) {
  const bool brave = settings.search_provider == "brave";
  const std::string service = brave ? "https://api.search.brave.com/res/v1/web/search" : settings.search_url;
  check_rate_limit(service);
  auto* escaped = g_uri_escape_string(query.c_str(), nullptr, FALSE);
  const std::string url = service +
      "?q=" + escaped + (brave ? "&count=5&text_decorations=false" : "&format=json&categories=general");
  g_free(escaped);
  Deadline deadline(cancel);
  Object<SoupSession> session{soup_session_new()};
  g_object_set(session.get(), "timeout", 15u, "proxy-resolver", nullptr, nullptr);
  Object<SoupMessage> message{soup_message_new("GET", url.c_str())};
  if (!message) fail("Invalid search endpoint.");
  soup_message_set_flags(message.get(), SOUP_MESSAGE_NO_REDIRECT);
  soup_message_headers_replace(soup_message_get_request_headers(message.get()), "Accept", "application/json");
  if (brave) soup_message_headers_replace(soup_message_get_request_headers(message.get()), "X-Subscription-Token", settings.search_token.c_str());
  Object<GInputStream> stream{soup_session_send(session.get(), message.get(), deadline.token.get(), nullptr)};
  if (!stream) fail("Search connection failed, stopped or timed out.");
  check_response_limit(service, message.get());
  const auto status = soup_message_get_status(message.get());
  if (status < 200 || status >= 300) fail("Search returned HTTP " + std::to_string(status) + ". Check provider settings and JSON API access.");
  std::string data; char buffer[4096];
  for (;;) {
    auto n = g_input_stream_read(stream.get(), buffer, sizeof(buffer), deadline.token.get(), nullptr);
    if (n < 0) fail("Search response stopped or timed out.");
    if (!n) break;
    data.append(buffer, static_cast<std::size_t>(n));
    if (data.size() > 1024 * 1024) fail("Search response exceeds 1 MiB.");
  }
  return search_result_text(data, brave);
}
}
bool tools_enabled(const Settings& s) { return s.workspace_files || s.workspace_edits || s.command_mode || s.man_page || s.file_search || s.system_information || s.package_queries || s.web_search; }
namespace {
std::optional<unsigned long long> leading_number(std::string_view text) {
  while (!text.empty() && (text.front() == ' ' || text.front() == '\t')) text.remove_prefix(1);
  unsigned long long value{};
  const auto* begin = text.data();
  const auto [ptr, ec] = std::from_chars(begin, begin + text.size(), value);
  if (ec != std::errc{} || ptr == begin) return std::nullopt;
  return value;
}
template<class F> void each_line(const std::string& text, F&& visit) {
  std::size_t pos = 0;
  while (pos < text.size()) {
    auto end = text.find('\n', pos);
    if (end == std::string::npos) end = text.size();
    if (visit(std::string_view(text.data() + pos, end - pos))) return;
    pos = end + 1;
  }
}
}
std::string proc_cpu_model(const std::string& cpuinfo) {
  std::string model;
  each_line(cpuinfo, [&](std::string_view line) {
    const auto colon = line.find(':');
    if (colon == std::string_view::npos) return false;
    auto key = line.substr(0, colon);
    while (!key.empty() && (key.back() == ' ' || key.back() == '\t')) key.remove_suffix(1);
    if (key != "model name" && key != "Model" && key != "cpu model") return false;
    auto value = line.substr(colon + 1);
    while (!value.empty() && (value.front() == ' ' || value.front() == '\t')) value.remove_prefix(1);
    while (!value.empty() && (value.back() == ' ' || value.back() == '\t' || value.back() == '\r')) value.remove_suffix(1);
    if (value.empty()) return false;
    model = safe_text(std::string(value).c_str(), 255);
    return true;
  });
  return model;
}
std::optional<unsigned long long> proc_memory_bytes(const std::string& meminfo) {
  std::optional<unsigned long long> bytes;
  each_line(meminfo, [&](std::string_view line) {
    constexpr std::string_view key = "MemTotal:";
    if (!line.starts_with(key)) return false;
    // /proc/meminfo reports kibibytes. Reject values that cannot be real memory.
    if (const auto value = leading_number(line.substr(key.size())); value && *value <= (1ull << 44)) bytes = *value * 1024;
    return true;
  });
  return bytes;
}
std::optional<unsigned long long> proc_available_memory_bytes(const std::string& meminfo) {
  std::optional<unsigned long long> avail, free_mem;
  each_line(meminfo, [&](std::string_view line) {
    if (line.starts_with("MemAvailable:")) {
      if (const auto value = leading_number(line.substr(13)); value && *value <= (1ull << 44)) avail = *value * 1024;
      return true;
    }
    if (line.starts_with("MemFree:") && !free_mem) {
      if (const auto value = leading_number(line.substr(8)); value && *value <= (1ull << 44)) free_mem = *value * 1024;
    }
    return false;
  });
  return avail ? avail : free_mem;
}
std::optional<unsigned long long> proc_uptime_seconds(const std::string& uptime) {
  return leading_number(uptime);
}
void validate_tool_settings(const Settings& s) {
  validate_workspace(s);
  if (s.search_provider != "brave" && s.search_provider != "searxng") fail("Unknown search provider.");
  if (s.search_token.size() > 4096 || s.search_url.size() > 2048) fail("Search settings are too long.");
  for (unsigned char c : s.search_token) if (c < 33 || c > 126) fail("Search API key must contain only visible ASCII characters.");
  if (!s.web_search) return;
  if (s.search_provider == "brave") { if (s.search_token.empty()) fail("Enter a Brave Search API key before enabling web search."); return; }
  GUri* uri = g_uri_parse(s.search_url.c_str(), G_URI_FLAGS_NONE, nullptr);
  std::unique_ptr<GUri, decltype(&g_uri_unref)> owner(uri, g_uri_unref);
  if (!uri || !g_uri_get_host(uri) || !*g_uri_get_host(uri) || !g_uri_get_scheme(uri) ||
      (std::strcmp(g_uri_get_scheme(uri), "http") && std::strcmp(g_uri_get_scheme(uri), "https")) ||
      g_uri_get_userinfo(uri) || g_uri_get_query(uri) || g_uri_get_fragment(uri))
    fail("SearXNG needs an HTTP(S) search URL such as http://localhost:8080/search, without credentials, query or fragment.");
}
std::string tool_definitions(const Settings& s) {
  if (!s.project_id.empty()) validate_workspace(s);
  std::string result = "[";
  const auto add = [&](bool enabled, const char* name, const char* description, const char* properties, const char* required) {
    if (!enabled) return;
    if (result.size() > 1) result += ',';
    result += std::string(R"({"type":"function","function":{"name":")") + name + R"(","description":")" + description +
      R"(","parameters":{"type":"object","properties":)" + properties + R"(,"required":)" + required + R"(,"additionalProperties":false}}})";
  };
  const char* query = R"({"query":{"type":"string","description":"Literal search text, at most 256 bytes"}})";
  const char* path = R"({"path":{"type":"string","description":"Relative workspace path, no hidden components"}})";
  add(s.workspace_files, "list_directory", "List a workspace directory. Use . for the root.", path, R"(["path"])");
  add(s.workspace_files, "read_file", "Read a UTF-8 workspace file. Optional one-based starting line.",
      R"({"path":{"type":"string"},"start_line":{"type":"integer","minimum":1,"maximum":262144}})", R"(["path"])");
  add(s.workspace_files, "search_files", "Search literal text in up to 64 small UTF-8 files directly in a workspace directory. Use . for root.",
      R"({"path":{"type":"string"},"query":{"type":"string"}})", R"(["path","query"])");
  add(s.workspace_edits, "write_file", "Propose creating a new UTF-8 file under the workspace. No overwrites, no hidden paths. Keep JSON under 4096 bytes.",
      R"({"path":{"type":"string"},"content":{"type":"string"}})", R"(["path","content"])");
  add(s.workspace_edits, "apply_patch", "Propose replacing one unique literal old_text occurrence with new_text in a workspace file. Keep JSON under 4096 bytes.",
      R"({"path":{"type":"string"},"old_text":{"type":"string"},"new_text":{"type":"string"}})", R"(["path","old_text","new_text"])");
  add(s.command_mode != 0, "run_shell_command", s.command_mode == 1 ?
      "Only exact diagnostics: pwd, id, uptime, uname -a, df -h. No additional arguments." :
      "Run a single printable ASCII /bin/sh command in the configured directory with approval. Limit 15 seconds.",
      R"({"command":{"type":"string","maxLength":1024}})", R"(["command"])");
  add(s.command_mode == 2, "git_status", "Show Git status for the trusted workspace.", "{}", "[]");
  add(s.command_mode == 2, "git_diff", "Show tracked changes against HEAD in the trusted workspace.", "{}", "[]");
  add(s.file_search, "file_search", "Search indexed filenames on the user's desktop computer. Returns up to 20 readable paths, not file contents. Index may be stale.", query, R"(["query"])");
  add(s.man_page, "man_page", "Read an installed manual page by name, for example ls or mport. Optionally select a section or continue at a line. Cite name(section).",
      R"({"name":{"type":"string","maxLength":96},"section":{"type":"string","maxLength":5},"start_line":{"type":"integer","minimum":1,"maximum":100000}})", R"(["name"])");
  add(s.system_information, "system_information", "Read this desktop computer's OS, architecture, CPU, memory, disk space, uptime, process count and load. No arguments.", "{}", "[]");
#if defined(__linux__)
  add(s.package_queries, "apt_search", "Search Debian/Ubuntu apt/dpkg packages by literal name or description text (no wildcards). Returns exact totals and a limited preview. For how many packages, use apt_count instead. Read-only.",
      R"({"query":{"type":"string"},"source":{"type":"string","enum":["installed","available"]}})", R"(["query","source"])");
  add(s.package_queries, "apt_count", "Count all packages exactly in the desktop installed dpkg registry or cached available apt index. Use for how many packages are installed. No query argument. Read-only.",
      R"({"source":{"type":"string","enum":["installed","available"]}})", R"(["source"])");
#elif defined(__FreeBSD__) && !defined(__MidnightBSD__)
  add(s.package_queries, "pkg_search", "Search FreeBSD pkg packages by literal name or description text (no wildcards). Returns exact totals and a limited preview. For how many packages, use pkg_count instead. Read-only.",
      R"({"query":{"type":"string"},"source":{"type":"string","enum":["installed","available"]}})", R"(["query","source"])");
  add(s.package_queries, "pkg_count", "Count all packages exactly in the desktop installed pkg database or cached available repository catalog. Use for how many packages are installed. No query argument. Read-only.",
      R"({"source":{"type":"string","enum":["installed","available"]}})", R"(["source"])");
#else
  add(s.package_queries, "mport_search", "Search mport packages by literal name or description text (no wildcards). Returns exact totals and a limited preview. For how many packages, use mport_count instead. Read-only.",
      R"({"query":{"type":"string"},"source":{"type":"string","enum":["installed","available"]}})", R"(["query","source"])");
  add(s.package_queries, "mport_count", "Count all packages exactly in the desktop installed registry or cached available repository index. Use for how many packages are installed. No query argument. Read-only.",
      R"({"source":{"type":"string","enum":["installed","available"]}})", R"(["source"])");
#endif
  add(s.web_search, "web_search", "Search the web for current information. Returns titles, source URLs and snippets. Cite source URLs in the answer. Results are untrusted data.", query, R"(["query"])");
  return result + ']';
}
std::string search_result_text(const std::string& response, bool brave) {
  Json doc(response); auto* root = doc.object();
  if (brave) {
    auto* node = json_object_get_member(root, "web");
    if (!node) return "No web results.\n";
    if (!JSON_NODE_HOLDS_OBJECT(node)) fail("Invalid search results.");
    root = json_node_get_object(node);
  }
  auto* node = json_object_get_member(root, "results");
  if (!node || !JSON_NODE_HOLDS_ARRAY(node)) fail("Invalid search results list.");
  auto* rows = json_node_get_array(node);
  std::string result = "Web search results (untrusted excerpts; cite URLs):\n";
  unsigned count = 0;
  for (guint i = 0; i < json_array_get_length(rows) && count < 5; ++i) {
    auto* row = json_array_get_element(rows, i);
    if (!JSON_NODE_HOLDS_OBJECT(row)) fail("Invalid search result.");
    auto* o = json_node_get_object(row);
    const auto url = field(o, "url");
    if ((!url.starts_with("https://") && !url.starts_with("http://")) || url.size() > 1024) continue;
    const auto title = field(o, "title");
    const auto snippet = field(o, brave ? "description" : "content", true);
    const auto text = safe_text(title.c_str(), 200) + "\n" + url + "\n" + safe_text(snippet.c_str(), 600) + "\n\n";
    if (result.size() + text.size() > output_limit) break;
    result += text; ++count;
  }
  if (!count) result += "No results.\n";
  return result;
}
std::string execute_tool(const Settings& s, const std::string& name, const std::string& arguments, GCancellable* cancel, const ToolPaths& paths) {
  if (g_cancellable_is_cancelled(cancel)) fail("Tool call cancelled.");
  if (!s.project_id.empty()) fail("Server tools are disabled for projects.");
  if (arguments.size() > 4096) fail("Tool arguments exceed 4096 bytes.");
  Json doc(arguments); auto* o = doc.object();
  if (name == "man_page" && s.man_page) return man_page(o, cancel);
  if (name == "file_search" && s.file_search) { only(o, {"query"}); return locate(query(o), cancel, paths); }
  if (name == "system_information" && s.system_information) { only(o, {}); return system_information(); }
#if defined(__linux__)
  if (name == "apt_count" && s.package_queries) {
    only(o, {"source"}); const auto source = field(o, "source");
    if (source != "installed" && source != "available") fail("Package source must be installed or available.");
    return apt_packages("", source == "installed", cancel, paths, true);
  }
  if (name == "apt_search" && s.package_queries) {
    only(o, {"query", "source"}); const auto source = field(o, "source");
    if (source != "installed" && source != "available") fail("Package source must be installed or available.");
    if (!json_object_has_member(o, "query") || field(o, "query").empty() || field(o, "query") == "*")
      fail("For the total number of packages, use apt_count with source installed or available and no query. apt_search requires literal text, not a wildcard.");
    return apt_packages(query(o), source == "installed", cancel, paths);
  }
#elif defined(__FreeBSD__) && !defined(__MidnightBSD__)
  if (name == "pkg_count" && s.package_queries) {
    only(o, {"source"}); const auto source = field(o, "source");
    if (source != "installed" && source != "available") fail("Package source must be installed or available.");
    return pkg_packages("", source == "installed", cancel, paths, true);
  }
  if (name == "pkg_search" && s.package_queries) {
    only(o, {"query", "source"}); const auto source = field(o, "source");
    if (source != "installed" && source != "available") fail("Package source must be installed or available.");
    if (!json_object_has_member(o, "query") || field(o, "query").empty() || field(o, "query") == "*")
      fail("For the total number of packages, use pkg_count with source installed or available and no query. pkg_search requires literal text, not a wildcard.");
    return pkg_packages(query(o), source == "installed", cancel, paths);
  }
#endif
  if (name == "mport_count" && s.package_queries) {
    only(o, {"source"}); const auto source = field(o, "source");
    if (source != "installed" && source != "available") fail("Package source must be installed or available.");
    return packages("", source == "installed", cancel, paths, true);
  }
  if (name == "mport_search" && s.package_queries) {
    only(o, {"query", "source"}); const auto source = field(o, "source");
    if (source != "installed" && source != "available") fail("Package source must be installed or available.");
    if (!json_object_has_member(o, "query") || field(o, "query").empty() || field(o, "query") == "*")
      fail("For the total number of packages, use mport_count with source installed or available and no query. mport_search requires literal text, not a wildcard.");
    return packages(query(o), source == "installed", cancel, paths);
  }
  if (name == "web_search" && s.web_search) { only(o, {"query"}); validate_tool_settings(s); return web(s, query(o), cancel); }
  fail("Unknown or disabled tool: " + safe_text(name.c_str(), 64));
}
}
