// Copyright (c) 2027 Lucas Holt
// SPDX-License-Identifier: BSD-2-Clause
#include "chat_tools.hpp"
#include "display_text.hpp"
#include <json-glib/json-glib.h>
#include <algorithm>
#include <optional>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <dirent.h>
#include <fcntl.h>
#include <filesystem>
#include <memory>
#include <poll.h>
#include <stdexcept>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <utility>

namespace midnight::chat {
namespace {
[[noreturn]] void fail(const char* message) { throw std::runtime_error(message); }
void check(GCancellable* cancel) {
  if (g_cancellable_is_cancelled(cancel)) fail("Tool cancelled.");
}
struct Fd {
  int fd;
  explicit Fd(int value) : fd(value) { if (fd < 0) fail("Cannot open workspace resource."); }
  Fd(const Fd&) = delete;
  Fd(Fd&& other) noexcept : fd(std::exchange(other.fd, -1)) {}
  ~Fd() { if (fd >= 0) close(fd); }
};
// Only the user-selected root may contain aliases such as /home -> usr/home.
// Model-supplied paths still go through descriptor-relative no-follow traversal.
std::string resolve_workspace(const std::string& configured) {
  std::error_code ec;
  auto path = std::filesystem::canonical(configured, ec).string();
  if (ec || path.size() < 2 || path.front() != '/' || sanitize_display_text(path) != path)
    fail("Choose an accessible project directory other than the filesystem root.");
  return path;
}
constexpr int folder_flags = O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC;
bool component(std::string_view name) {
  return !name.empty() && name.front() != '.' && name.size() <= 255 &&
      name.find('/') == name.npos && sanitize_display_text(name) == name;
}
// Traverse one component at a time. Never resolve a symlink or ".." through
// the process working directory, even if the tree changes during approval.
Fd directory(int root, std::string_view path, bool workspace = false) {
  Fd dir(openat(root, ".", folder_flags));
  if (path == ".") return dir;
  while (true) {
    auto end = path.find('/');
    std::string name(path.substr(0, end));
    if (!component(name) && !(workspace && name.starts_with('.') && name != "." && name != ".."))
      fail("Use a relative path without hidden files or dot components.");
    Fd child(openat(dir.fd, name.c_str(), folder_flags));
    std::swap(child.fd, dir.fd);
    if (end == path.npos) return dir;
    path.remove_prefix(end + 1);
  }
}
std::string directory_identity(int fd) {
  struct stat st{};
  if (fstat(fd, &st) || !S_ISDIR(st.st_mode)) fail("Project folder unavailable.");
  return std::to_string(static_cast<std::uintmax_t>(st.st_dev)) + ":" +
      std::to_string(static_cast<std::uintmax_t>(st.st_ino));
}
void check_binding(int fd, const std::string& identity) {
  if (identity.empty() || directory_identity(fd) != identity)
    fail("The project folder changed. Check its location and rebind it in project settings.");
}
std::pair<Fd, std::string> parent_of(int root, const std::string& path) {
  auto slash = path.rfind('/');
  auto name = path.substr(slash == path.npos ? 0 : slash + 1);
  if (!component(name)) fail("Use a visible file name.");
  return {directory(root, slash == path.npos ? "." : path.substr(0, slash)), name};
}
constexpr std::size_t max_file = 256 * 1024;
std::string read_text(int parent, const std::string& name, GCancellable* cancel,
    struct stat* snapshot = nullptr, std::optional<Fd>* pinned = nullptr) {
  struct stat st{};
  if (fstatat(parent, name.c_str(), &st, AT_SYMLINK_NOFOLLOW) || !S_ISREG(st.st_mode))
    fail("Only regular files are supported.");
  Fd file(openat(parent, name.c_str(), O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC));
  if (fstat(file.fd, &st) || !S_ISREG(st.st_mode) || st.st_nlink != 1 || st.st_size > off_t(max_file))
    fail("Use a single-link text file up to 256 KiB.");
  std::string text;
  char buf[8192];
  while (true) {
    check(cancel);
    auto count = read(file.fd, buf, sizeof(buf));
    if (count < 0 || text.size() + count > max_file) fail("Cannot read file within size limit.");
    if (!count) break;
    text.append(buf, count);
  }
  if (!g_utf8_validate(text.data(), text.size(), nullptr)) fail("Expected UTF-8 text.");
  if (snapshot) *snapshot = st;
  if (pinned) pinned->emplace(std::move(file));
  return text;
}
std::string bounded(std::string text) {
  if (text.size() > 7800) {
    std::size_t pos = 7800;
    while (pos && (static_cast<unsigned char>(text[pos]) & 0xc0) == 0x80) --pos;
    text.resize(pos);
    text += "\n[Output truncated]";
  }
  return text;
}
std::string browse(int root, const std::string& path, const std::string& query, GCancellable* cancel) {
  auto dir = directory(root, path);
  auto* stream = fdopendir(dir.fd);
  if (!stream) fail("Cannot list directory.");
  dir.fd = -1;
  std::unique_ptr<DIR, decltype(&closedir)> owner(stream, closedir);
  std::string result;
  int seen = 0, files = 0;
  while (auto* entry = readdir(stream)) {
    check(cancel);
    if (++seen > 512 || result.size() > 7600) { result += "[Scan truncated]"; break; }
    std::string name(entry->d_name);
    if (!component(name)) continue;
    struct stat st{};
    if (fstatat(dirfd(stream), name.c_str(), &st, AT_SYMLINK_NOFOLLOW)) continue;
    if (query.empty()) {
      if (S_ISREG(st.st_mode) || S_ISDIR(st.st_mode)) result += name + (S_ISDIR(st.st_mode) ? "/\n" : "\n");
      continue;
    }
    if (!S_ISREG(st.st_mode)) continue;
    if (++files > 64) { result += "[Scan truncated]"; break; }
    std::string text;
    try { text = read_text(dirfd(stream), name, cancel); }
    catch (const std::runtime_error&) { check(cancel); continue; }
    std::size_t line = 1;
    std::string_view rest(text);
    while (!rest.empty() && result.size() < 7600) {
      auto end = rest.find('\n');
      auto part = rest.substr(0, end);
      if (part.contains(query)) result += name + ":" + std::to_string(line) + ": " + std::string(part) + "\n";
      if (end == rest.npos) break;
      rest.remove_prefix(end + 1);
      ++line;
    }
  }
  return result.empty() ? "No visible entries or matching lines." : bounded(result);
}
struct Pipe {
  int ends[2];
  Pipe() {
    if (pipe2(ends, O_CLOEXEC)) fail("Cannot create command pipe.");
    if (fcntl(ends[0], F_SETFL, O_NONBLOCK) < 0) {
      close(ends[0]); close(ends[1]); fail("Cannot configure command pipe.");
    }
  }
  Pipe(const Pipe&) = delete;
  ~Pipe() { close(ends[0]); if (ends[1] >= 0) close(ends[1]); }
  void finish() { close(std::exchange(ends[1], -1)); }
};
struct Process {
  pid_t pid;
  int finish() {
    // The leader remains unreaped until after the group signal, preventing PID reuse.
    kill(-pid, SIGKILL);
    kill(pid, SIGKILL);
    int status{};
    pid_t waited;
    do { waited = waitpid(pid, &status, 0); } while (waited < 0 && errno == EINTR);
    pid = -1;
    return waited < 0 ? -1 : status;
  }
  ~Process() { if (pid > 0) finish(); }
};
std::string run(int dir, const std::vector<std::string>& args, GCancellable* cancel) {
  std::vector<char*> argv;
  for (auto& arg : args) argv.push_back(const_cast<char*>(arg.c_str()));
  argv.push_back(nullptr);
  char path[] = "PATH=/usr/bin:/bin:/usr/local/bin", lang[] = "LC_ALL=C", git[] = "GIT_OPTIONAL_LOCKS=0";
  char* env[]{path, lang, git, nullptr};
  Fd input(open("/dev/null", O_RDONLY | O_CLOEXEC));
  Pipe out, err;
  check(cancel);
  auto pid = fork();
  if (pid < 0) fail("Cannot start command.");
  if (pid == 0) {
    if (setsid() < 0 || fchdir(dir) || dup2(input.fd, 0) < 0 || dup2(out.ends[1], 1) < 0 ||
        dup2(err.ends[1], 2) < 0) _exit(126);
    closefrom(3);
    execve(argv[0], argv.data(), env);
    _exit(127);
  }
  Process process{pid};
  out.finish(); err.finish();
  pollfd streams[]{{out.ends[0], POLLIN, 0}, {err.ends[0], POLLIN, 0}};
  std::string output[2], stop;
  const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(15);
  while (true) {
    check(cancel);
    if (std::chrono::steady_clock::now() >= until) { stop = "Timeout"; break; }
    if (poll(streams, 2, 40) < 0 && errno != EINTR) fail("Command poll failed.");
    for (int i = 0; i < 2; ++i) {
      if (streams[i].fd < 0) continue;
      char buffer[4096];
      auto count = read(streams[i].fd, buffer, sizeof(buffer));
      if (count > 0) output[i].append(buffer, count);
      else if (!count) streams[i].fd = -1;
      else if (errno != EAGAIN && errno != EINTR) fail("Command read failed.");
    }
    if (output[0].size() + output[1].size() > 7400) { stop = "Output limit reached"; break; }
    siginfo_t info{};
    if (waitid(P_PID, pid, &info, WEXITED | WNOHANG | WNOWAIT) < 0) {
      if (errno == EINTR) continue;
      if (errno == ECHILD) process.pid = -1;
      fail("Command wait failed.");
    }
    if (info.si_pid == pid && streams[0].fd < 0 && streams[1].fd < 0) break;
  }
  auto status = process.finish();
  if (status < 0) fail("Cannot collect command status.");
  if (stop.empty()) stop = WIFEXITED(status) ? "Exit " + std::to_string(WEXITSTATUS(status)) :
      "Signal " + std::to_string(WTERMSIG(status));
  for (auto& text : output) {
    auto* valid = g_utf8_make_valid(text.data(), text.size());
    text = valid;
    g_free(valid);
  }
  return bounded(stop + "\nstdout:\n" + output[0] + "\nstderr:\n" + output[1]);
}
struct Arguments {
  std::unique_ptr<JsonParser, decltype(&g_object_unref)> parser{json_parser_new(), g_object_unref};
  JsonObject* object;
  explicit Arguments(const std::string& json) {
    if (json.size() > max_tool_arguments_bytes ||
        !json_parser_load_from_data(parser.get(), json.data(), json.size(), nullptr) ||
        !JSON_NODE_HOLDS_OBJECT(json_parser_get_root(parser.get()))) fail("Invalid workspace arguments.");
    object = json_node_get_object(json_parser_get_root(parser.get()));
  }
  void count(unsigned expected) const {
    if (json_object_get_size(object) != expected) fail("Unexpected workspace arguments.");
  }
  std::string text(const char* name) const {
    auto* value = json_object_get_member(object, name);
    if (!value || !JSON_NODE_HOLDS_VALUE(value) || json_node_get_value_type(value) != G_TYPE_STRING)
      fail("Missing workspace text argument.");
    return json_node_get_string(value);
  }
};
// Show complete affected lines, including unchanged text on each side of
// a partial-line edit. Reject changes too large to review instead of clipping.
std::string preview(std::string_view before, std::string_view after) {
  std::size_t start = 0, line = 1;
  while (true) {
    auto end = before.find('\n', start);
    if (end == before.npos || before.substr(start, end + 1 - start) != after.substr(start, end + 1 - start)) break;
    start = end + 1;
    ++line;
  }
  before.remove_prefix(start);
  after.remove_prefix(start);
  std::size_t common = 0, suffix = 0;
  while (common < std::min(before.size(), after.size()) &&
         before[before.size() - common - 1] == after[after.size() - common - 1]) {
    ++common;
    auto boundary = [common](std::string_view s) { return s.size() == common || s[s.size() - common - 1] == '\n'; };
    if (boundary(before) && boundary(after)) suffix = common;
  }
  before.remove_suffix(suffix);
  after.remove_suffix(suffix);
  if (before.size() + after.size() > 16384) fail("Affected lines exceed the diff review limit.");
  std::string diff = "@@ line " + std::to_string(line) + " @@\n";
  auto append = [&](std::string_view lines, char sign) {
    while (!lines.empty()) {
      auto end = lines.find('\n');
      auto part = lines.substr(0, end);
      if (part.ends_with('\r')) {
        part.remove_suffix(1);
        if (end == lines.npos) fail("Unsupported carriage return.");
      }
      diff += sign;
      diff += ' ';
      for (char c : part) {
        if (c == '\t') diff += "\\t";
        else if (c == '\\') diff += "\\\\";
        else diff += c;
      }
      if (end == lines.npos) { diff += "\n\\ No newline at end of file\n"; break; }
      if (end && lines[end - 1] == '\r') diff += "\\r";
      diff += '\n';
      lines.remove_prefix(end + 1);
    }
  };
  append(before, '-');
  append(after, '+');
  return diff;
}
void reviewable(const std::string& text) {
  if (text.size() > max_file || !g_utf8_validate(text.data(), text.size(), nullptr))
    fail("Edits require UTF-8 text up to 256 KiB.");
  for (const char* p = text.c_str(); *p; p = g_utf8_next_char(p)) {
    auto c = g_utf8_get_char(p);
    if (c == '\n' || c == '\t' || (c == '\r' && p[1] == '\n')) continue;
    if (is_display_unsafe(c) || !g_unichar_isprint(c) || g_unichar_type(c) == G_UNICODE_FORMAT)
      fail("Cannot safely display control or formatting characters.");
  }
}
struct StagedFile {
  int dir;
  std::string name;
  Fd file;
  static std::string temporary_name() {
    auto* uuid = g_uuid_string_random();
    std::string result = std::string(".chat-edit-") + uuid;
    g_free(uuid);
    return result;
  }
  explicit StagedFile(int parent) : dir(parent), name(temporary_name()),
      file(openat(dir, name.c_str(), O_CREAT | O_EXCL | O_NOFOLLOW | O_WRONLY | O_CLOEXEC, 0600)) {}
  ~StagedFile() { if (!name.empty()) unlinkat(dir, name.c_str(), 0); }
  void fill(std::string_view text) const {
    while (!text.empty()) {
      auto n = write(file.fd, text.data(), text.size());
      if (n < 0 && errno == EINTR) continue;
      if (n <= 0) fail("Cannot stage file.");
      text.remove_prefix(n);
    }
  }
};
bool same_file(const struct stat& a, const struct stat& b) {
  return a.st_dev == b.st_dev && a.st_ino == b.st_ino;
}
std::string edit_file(int root, std::string_view workspace, const std::string& path, const Arguments& args,
    ToolUse& review, GCancellable* cancel, const std::function<void()>& approve) {
  if (!geteuid() || geteuid() != getuid() || getegid() != getgid()) fail("Run Chat as a regular user.");
  const bool create = review.name == "write_file";
  args.count(create ? 2 : 3);
  std::string before, after = args.text(create ? "content" : "new_text");
  reviewable(after);
  struct stat snapshot{};
  std::optional<Fd> pinned;
  const auto heading = review.result;
  if (create) {
    if (after.empty()) fail("No changes proposed.");
    review.result = heading + "\nCreate new file (0600)";
    review.diff = preview("", after);
    approve();
  } else {
    review.result = heading + "\nRead this file locally to prepare a diff? Applying requires a separate approval.";
    approve();
  }
  auto [parent, name] = parent_of(root, path);
  struct stat parent_stat{};
  if (fstat(parent.fd, &parent_stat) || parent_stat.st_uid != geteuid() || (parent_stat.st_mode & 0022))
    fail("Select a user-owned directory without group or other write access.");
  if (!create) {
    auto old = args.text("old_text");
    if (old.empty()) fail("Provide the existing text to replace.");
    before = read_text(parent.fd, name, cancel, &snapshot, &pinned);
    if (snapshot.st_uid != geteuid() || !(snapshot.st_mode & S_IWUSR) || (snapshot.st_mode & 07022))
      fail("Only user-owned, writable files without special bits or shared write access can be patched.");
    reviewable(before);
    auto index = before.find(old);
    if (index == before.npos || before.find(old, index + 1) != before.npos)
      fail("Expected exactly one occurrence. Include more surrounding text.");
    after = before.substr(0, index) + after + before.substr(index + old.size());
    reviewable(after);
    if (after == before) fail("No changes proposed.");
    review.result = heading + "\nReplace matching text";
    review.diff = preview(before, after);
    approve();
  }

  // Re-resolve the visible path after the modal dialog, then perform all
  // writes through the pinned parent. Never create through a link.
  Fd slash(open("/", folder_flags));
  auto current = directory(slash.fd, workspace.substr(1), true);
  auto current_parent = parent_of(current.fd, path);
  struct stat now{};
  if (fstat(current_parent.first.fd, &now) || !same_file(now, parent_stat) ||
      now.st_uid != geteuid() || (now.st_mode & 0022)) fail("Directory changed during review.");
  // Keep the original inode pinned through review. Never open a substituted
  // device or FIFO for writing. Stage privately until the last validation.
  if (!create && (!pinned || flock(pinned->fd, LOCK_EX | LOCK_NB)))
    fail("The original file is busy.");
  StagedFile staged(parent.fd);
  staged.fill(after);
  if (fsync(staged.file.fd)) fail("Cannot sync proposed changes.");
  check(cancel);
  if (create) {
    if (linkat(parent.fd, staged.name.c_str(), parent.fd, name.c_str(), 0))
      fail("Cannot create file. Existing files are never overwritten.");
    return "Created " + path;
  }
  if (fstat(pinned->fd, &now) || !same_file(now, snapshot) ||
      now.st_mode != snapshot.st_mode || now.st_gid != snapshot.st_gid || now.st_uid != snapshot.st_uid ||
      read_text(parent.fd, name, cancel) != before ||
      fstatat(parent.fd, name.c_str(), &now, AT_SYMLINK_NOFOLLOW) || !same_file(now, snapshot) || now.st_nlink != 1)
    fail("File changed during review or is busy. Request a new diff.");
  check(cancel);
  if (fchown(staged.file.fd, geteuid(), snapshot.st_gid) ||
      fchmod(staged.file.fd, snapshot.st_mode & 0777)) fail("Cannot preserve file permissions.");
  if (renameat(parent.fd, staged.name.c_str(), parent.fd, name.c_str())) fail("Cannot apply reviewed patch.");
  staged.name.clear();
  return "Patched " + path;
}
std::vector<std::string> command(const ToolUse& tool, const Arguments& args, int mode) {
  if (tool.name == "run_shell_command") {
    args.count(1);
    auto cmd = args.text("command");
    if (mode == 1) {
      if (cmd == "pwd") return {"/bin/pwd"};
      if (cmd == "id") return {"/usr/bin/id"};
      if (cmd == "uptime") return {"/usr/bin/uptime"};
      if (cmd == "uname -a") return {"/usr/bin/uname", "-a"};
      if (cmd == "df -h") return {"/bin/df", "-h"};
      fail("Only pwd, id, uptime, uname -a and df -h are allowed.");
    }
    if (mode != 2 || !has_message_text(cmd) || cmd.size() > 1024 ||
        std::ranges::any_of(cmd, [](unsigned char c) { return c < 32 || c > 126; }))
      fail("Shell disabled or command exceeds one printable ASCII line of 1024 bytes.");
    return {"/bin/sh", "-c", cmd};
  }
  args.count(0);
  if (mode != 2 || (tool.name != "git_diff" && tool.name != "git_status")) fail("Git tool disabled.");
  std::vector<std::string> argv{access("/usr/local/bin/git", X_OK) ? "/usr/bin/git" : "/usr/local/bin/git",
      "--no-pager", "-c", "core.fsmonitor=false", "-c", "core.hooksPath=/dev/null"};
  if (tool.name == "git_diff")
    argv.insert(argv.end(), {"diff", "--no-ext-diff", "--no-textconv", "--ignore-submodules=all", "HEAD", "--"});
  else argv.insert(argv.end(), {"status", "--short", "--ignore-submodules=all"});
  return argv;
}
}
Project new_project(std::string name, const std::filesystem::path& folder) {
  if (!folder.is_absolute()) fail("Choose an absolute project folder.");
  auto path = resolve_workspace(folder.string());
  Fd slash(open("/", folder_flags));
  auto root = directory(slash.fd, std::string_view(path).substr(1), true);
  auto* uuid = g_uuid_string_random();
  Project project{uuid, std::move(name), path, directory_identity(root.fd)};
  g_free(uuid);
  return project;
}
int open_project_attachment(const Project& project, const std::filesystem::path& path) {
  if (!project.reads || !path.is_absolute() || resolve_workspace(project.root) != project.root)
    fail("Project attachments require read access to the original project folder.");
  Fd slash(open("/", folder_flags));
  auto root = directory(slash.fd, std::string_view(project.root).substr(1), true);
  check_binding(root.fd, project.identity);
  // Accept a desktop alias of the root, but never resolve a symlink below it.
  auto base = path.parent_path();
  while (base != base.root_path()) {
    std::error_code ec;
    if (std::filesystem::canonical(base, ec) == project.root && !ec) break;
    base = base.parent_path();
  }
  if (base == base.root_path()) fail("Choose a file inside this project.");
  auto [parent, name] = parent_of(root.fd, path.lexically_relative(base).string());
  struct stat st{};
  if (fstatat(parent.fd, name.c_str(), &st, AT_SYMLINK_NOFOLLOW) || !S_ISREG(st.st_mode))
    fail("Only project files can be attached.");
  Fd file(openat(parent.fd, name.c_str(), O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC));
  if (fstat(file.fd, &st) || !S_ISREG(st.st_mode) || st.st_nlink != 1)
    fail("Linked files cannot be attached in projects.");
  return std::exchange(file.fd, -1);
}
void validate_workspace(const Settings& s) {
  if (!s.project_id.empty() && (s.project_identity.empty() || s.command_mode || s.file_search ||
      s.system_information || s.man_page || s.package_queries || s.web_search))
    fail("Project chats only allow project file tools.");
  if (s.command_mode < 0 || s.command_mode > 2) fail("Invalid command mode.");
  if (s.workspace.size() > 1024 || sanitize_display_text(s.workspace) != s.workspace)
    fail("Invalid workspace path.");
  if ((s.workspace_files || s.workspace_edits || s.command_mode) && (s.workspace.size() < 2 || s.workspace.front() != '/'))
    fail("Set an absolute project directory on the Workspace tab.");
}
bool workspace_tool(const std::string& name) {
  return name == "write_file" || name == "apply_patch" || name == "read_file" || name == "list_directory" || name == "search_files" ||
      name == "run_shell_command" || name == "git_status" || name == "git_diff";
}
std::string run_workspace_tool(const Settings& s, const ToolUse& tool, GCancellable* cancel,
    const ToolConfirm& confirm, bool local) {
  check(cancel);
  validate_workspace(s);
  if (!workspace_tool(tool.name) || s.workspace.empty() || !confirm) fail("Workspace tool or approval unavailable.");
  Arguments args(tool.arguments);
  if (s.workspace.front() != '/') fail("Select an absolute project directory.");
  const auto root_path = resolve_workspace(s.workspace);
  Fd slash(open("/", folder_flags));
  auto root = directory(slash.fd, std::string_view(root_path).substr(1), true);
  if (!s.project_id.empty()) {
    if (root_path != s.workspace) fail("Project folder redirected. Check project settings.");
    check_binding(root.fd, s.project_identity);
  }
  ToolUse review = tool;
  review.result = "Working directory: " + root_path + "\n";
  if (root_path != s.workspace) review.result += "Configured path: " + s.workspace + "\n";
  const auto approve = [&] {
    check(cancel);
    if (!confirm(review, local)) fail("Tool declined by the user.");
    check(cancel);
    if (resolve_workspace(s.workspace) != root_path)
      fail("Workspace changed during approval. Review the new destination.");
    auto current = directory(slash.fd, std::string_view(root_path).substr(1), true);
    struct stat pinned{}, now{};
    if (fstat(root.fd, &pinned) || fstat(current.fd, &now) || !same_file(pinned, now))
      fail("Workspace directory replaced during approval.");
  };
  if (tool.name == "run_shell_command" || tool.name == "git_diff" || tool.name == "git_status") {
    auto argv = command(tool, args, s.command_mode);
    if (s.command_mode == 2) {
      if (geteuid() == 0 || geteuid() != getuid() || getegid() != getgid()) fail("Run Chat as a regular user.");
      review.result += "Unrestricted user access. Code can change files outside this folder, read secrets and use the network. Git may run repository helpers.\n";
    }
    review.result += "Command:\n";
    if (argv.front() == "/bin/sh") review.result += argv.back();
    else for (auto& arg : argv) review.result += arg + " ";
    approve();
    return run(root.fd, argv, cancel);
  }
  const bool editing = tool.name == "write_file" || tool.name == "apply_patch";
  if (editing ? !s.workspace_edits : !s.workspace_files) fail("Workspace file access disabled.");
  auto path = args.text("path");
  if (path.empty() || path.size() > 1024 || path.starts_with('/') || sanitize_display_text(path) != path)
    fail("Invalid relative path.");
  review.result += "Path: " + path;
  if (editing) return edit_file(root.fd, root_path, path, args, review, cancel, approve);
  if (tool.name == "read_file") {
    auto* line = json_object_get_member(args.object, "start_line");
    args.count(line ? 2 : 1);
    if (line && (!JSON_NODE_HOLDS_VALUE(line) || json_node_get_value_type(line) != G_TYPE_INT64 ||
        json_node_get_int(line) < 1 || json_node_get_int(line) > 262144)) fail("Invalid starting line.");
    approve();
    auto [parent, name] = parent_of(root.fd, path);
    auto text = read_text(parent.fd, name, cancel);
    std::size_t pos = 0;
    for (auto left = line ? json_node_get_int(line) : 1; left > 1; --left) {
      pos = text.find('\n', pos);
      if (pos == text.npos) return "End of file.";
      ++pos;
    }
    return bounded(text.substr(pos));
  }
  const bool search = tool.name == "search_files";
  args.count(search ? 2 : 1);
  auto query = search ? args.text("query") : "";
  if (search && (!has_message_text(query) || query.size() > 256 || sanitize_display_text(query) != query))
    fail("Expected a literal single-line search query up to 256 bytes.");
  approve();
  return browse(root.fd, path, query, cancel);
}
}
