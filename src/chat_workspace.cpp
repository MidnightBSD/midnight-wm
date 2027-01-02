// Copyright (c) 2027 Lucas Holt
// SPDX-License-Identifier: BSD-2-Clause
#include "chat_tools.hpp"
#include "display_text.hpp"
#include <json-glib/json-glib.h>
#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <dirent.h>
#include <fcntl.h>
#include <memory>
#include <poll.h>
#include <stdexcept>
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
std::pair<Fd, std::string> parent_of(int root, const std::string& path) {
  auto slash = path.rfind('/');
  auto name = path.substr(slash == path.npos ? 0 : slash + 1);
  if (!component(name)) fail("Use a visible file name.");
  return {directory(root, slash == path.npos ? "." : path.substr(0, slash)), name};
}
constexpr std::size_t max_file = 256 * 1024;
std::string read_text(int parent, const std::string& name, GCancellable* cancel) {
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
void validate_workspace(const Settings& s) {
  if (s.command_mode < 0 || s.command_mode > 2) fail("Invalid command mode.");
  if (s.workspace.size() > 1024 || sanitize_display_text(s.workspace) != s.workspace)
    fail("Invalid workspace path.");
  if ((s.workspace_files || s.command_mode) && (s.workspace.size() < 2 || s.workspace.front() != '/'))
    fail("Set an absolute project directory on the Workspace tab.");
}
bool workspace_tool(const std::string& name) {
  return name == "read_file" || name == "list_directory" || name == "search_files" ||
      name == "run_shell_command" || name == "git_status" || name == "git_diff";
}
std::string run_workspace_tool(const Settings& s, const ToolUse& tool, GCancellable* cancel,
    const ToolConfirm& confirm, bool local) {
  check(cancel);
  validate_workspace(s);
  if (!workspace_tool(tool.name) || s.workspace.empty() || !confirm) fail("Workspace tool or approval unavailable.");
  Arguments args(tool.arguments);
  ToolUse review = tool;
  review.result = "Working directory: " + s.workspace + "\n";
  const auto approve = [&] {
    check(cancel);
    if (!confirm(review, local)) fail("Tool declined by the user.");
    check(cancel);
  };
  auto root_path = std::string_view(s.workspace);
  while (root_path.ends_with('/')) root_path.remove_suffix(1);
  if (root_path.size() < 2 || root_path.front() != '/') fail("Select a project directory.");
  Fd slash(open("/", folder_flags));
  auto root = directory(slash.fd, root_path.substr(1), true);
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
  if (!s.workspace_files) fail("Workspace file access disabled.");
  auto path = args.text("path");
  if (path.empty() || path.size() > 1024 || path.starts_with('/') || sanitize_display_text(path) != path)
    fail("Invalid relative path.");
  review.result += "Path: " + path;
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
