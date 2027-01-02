// Copyright (c) 2027 Lucas Holt
// SPDX-License-Identifier: BSD-2-Clause
#include "chat_tools.hpp"
#include <fstream>
#include <grp.h>
#include <iostream>
#include <pwd.h>
#include <thread>
#include <unistd.h>

using namespace midnight::chat;
namespace fs = std::filesystem;
namespace {
void require(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
template<class F> void rejects(F f) {
  try { f(); } catch (const std::runtime_error&) { return; }
  throw std::runtime_error("Unexpected workspace access");
}
struct Temp {
  fs::path path;
  ~Temp() { std::error_code ec; fs::remove_all(path, ec); }
};
}
int main() {
  try {
    // Exercise the real unprivileged path even on root-run build hosts.
    if (geteuid() == 0) {
      auto* user = getpwnam("nobody");
      require(user && !setgroups(0, nullptr) && !setgid(user->pw_gid) && !setuid(user->pw_uid) &&
          geteuid() != 0, "Cannot drop privileges");
    }
    char pattern[] = "/tmp/chat-workspace-XXXXXX";
    require(mkdtemp(pattern), "Cannot create temporary workspace");
    Temp tmp{pattern};
    auto root = tmp.path / "project";
    fs::create_directories(root / "src");
    std::ofstream(root / "src/example") << "first\nneedle\n";
    std::ofstream(tmp.path / "outside") << "private";
    fs::create_symlink(tmp.path / "outside", root / "link");
    fs::create_directory_symlink(tmp.path, root / "escape");
    fs::create_hard_link(tmp.path / "outside", root / "hard");
    auto* cancel = g_cancellable_new();
    Settings s;
    s.workspace = root.string();
    bool allow = true;
    std::string review;
    auto invoke = [&](std::string name, std::string args = "{}") {
      return run_workspace_tool(s, {"id", name, args, ""}, cancel, [&](const ToolUse& request, bool) {
        review = request.result;
        return allow;
      }, false);
    };
    auto shell = [&](const std::string& cmd) { return invoke("run_shell_command", "{\"command\":\"" + cmd + "\"}"); };
    require(!tools_enabled(s) && tool_definitions(s) == "[]", "Workspace enabled by default");
    rejects([&] { shell("pwd"); });
    rejects([&] { invoke("list_directory", R"({"path":"."})"); });
    s.workspace_files = true;
    s.command_mode = 1;
    save_settings(tmp.path / "settings.json", s);
    auto settings = load_settings(tmp.path / "settings.json");
    require(settings.workspace == s.workspace && settings.command_mode == 1 && settings.workspace_files &&
        !tool_definitions(settings).contains("git_diff"), "Settings isolation failed");
    require(invoke("list_directory", R"({"path":"."})").contains("src/"), "Missing directory");
    require(invoke("read_file", R"({"path":"src/example","start_line":2})") == "needle\n", "Wrong line");
    require(invoke("search_files", R"({"path":"src","query":"needle"})").contains("example:2:"), "Missing match");
    for (auto bad : {"../outside", "/etc/passwd", ".env", "link", "hard", "escape/outside", "src/../../outside"})
      rejects([&] { invoke("read_file", std::string("{\"path\":\"") + bad + "\"}"); });
    for (auto cmd : {"pwd; id", "id -u", "df -h /", "uname -a | cat", "pwd\\nwhoami"})
      rejects([&] { shell(cmd); });
    rejects([&] { invoke("git_status"); });
    require(shell("pwd").contains(root.string()), "Wrong working directory");
    s.command_mode = 2;
    require(tool_definitions(s).contains("git_status"), "Git tool unavailable");
    allow = false;
    rejects([&] { shell("touch forbidden"); });
    require(!fs::exists(root / "forbidden") && review.contains("touch forbidden") &&
        review.contains(root.string()), "Declined command ran or preview missing");
    allow = true;
    setenv("CHAT_SECRET_TEST", "parent-private", 1);
    require(!shell("env").contains("parent-private"), "Leaked process environment");
    auto result = shell("echo out; echo err >&2; exit 7");
    require(result.contains("Exit 7") && result.contains("stdout:\nout") && result.contains("stderr:\nerr"), "Missing output");
    require(shell("yes x").contains("Output limit"), "No output cap");
    if (!access("/usr/local/bin/git", X_OK) || !access("/usr/bin/git", X_OK)) {
      require(shell("git init -q && git add src/example && git -c user.name=Test -c user.email=test@example.invalid commit -qm fixture").contains("Exit 0"), "Git fixture failed");
      std::ofstream(root / "src/example") << "changed\n";
      require(invoke("git_status").contains("src/example") && invoke("git_diff").contains("+changed"), "Git inspection failed");
    }
    std::jthread stop([&] { g_usleep(150000); g_cancellable_cancel(cancel); });
    rejects([&] { shell("sleep 30"); });
    stop.join();
    g_object_unref(cancel);
    std::cout << "PASS: workspace tools\n";
    return 0;
  } catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
