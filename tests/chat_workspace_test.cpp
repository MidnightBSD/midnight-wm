// Copyright (c) 2027 Lucas Holt
// SPDX-License-Identifier: BSD-2-Clause
#include "chat_tools.hpp"
#include <fstream>
#include <grp.h>
#include <iostream>
#include <pwd.h>
#include <thread>
#include <sys/stat.h>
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
    auto root = tmp.path / "usr/home/project";
    fs::create_directory_symlink("usr/home", tmp.path / "home");
    fs::create_directories(root / "src");
    fs::permissions(root, fs::perms::owner_all);
    std::ofstream(root / "src/example") << "first\nneedle\n";
    std::ofstream(tmp.path / "outside") << "private";
    fs::create_symlink(tmp.path / "outside", root / "link");
    fs::create_directory_symlink(tmp.path, root / "escape");
    fs::create_hard_link(tmp.path / "outside", root / "hard");
    auto* cancel = g_cancellable_new();
    Settings s;
    s.workspace = (tmp.path / "home/project").string();
    auto alias = s.workspace;
    bool allow = true;
    std::string review, diff;
    std::function<bool()> on_diff = [] { return true; };
    auto invoke = [&](std::string name, std::string args = "{}") {
      return run_workspace_tool(s, {"id", name, args, ""}, cancel, [&](const ToolUse& request, bool) {
        review = request.result;
        diff = request.diff;
        return allow && (diff.empty() || on_diff());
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
    require(shell("pwd").contains(root.string()) && review.contains(root.string()) && review.contains(alias),
        "Approval must show the configured alias and actual working directory");
    fs::create_directory_symlink("/", tmp.path / "filesystem");
    s.workspace = (tmp.path / "filesystem").string();
    rejects([&] { shell("pwd"); });
    s.workspace = alias;
    s.command_mode = 2;
    require(tool_definitions(s).contains("git_status"), "Git tool unavailable");
    allow = false;
    rejects([&] { shell("touch forbidden"); });
    require(!fs::exists(root / "forbidden") && review.contains("touch forbidden") &&
        review.contains(root.string()), "Declined command ran or preview missing");
    allow = true;
    {
      auto first = new_project("Read only", alias);
      first.reads = true;
      auto other = tmp.path / "separate";
      fs::create_directory(other);
      fs::permissions(other, fs::perms::owner_all);
      auto second = new_project("Edits", other);
      second.edits = true;
      auto profiles = load_server_profiles(tmp.path / "profiles.json");
      profiles.projects = {first, second};
      profiles.selected_project = first.id;
      save_server_profiles(tmp.path / "profiles.json", profiles);
      profiles = load_server_profiles(tmp.path / "profiles.json");
      require(profiles.selected_project == first.id && profiles.project(first.id)->root == root.string(),
          "Project alias or selection was lost");
      auto invalid = profiles;
      invalid.projects.push_back(new_project("Nested", root / "src"));
      rejects([&] { save_server_profiles(tmp.path / "profiles.json", invalid); });
      invalid.projects.back() = new_project("Duplicate", root);
      rejects([&] { save_server_profiles(tmp.path / "profiles.json", invalid); });
      rejects([&] { new_project("Filesystem", fs::path("/")); });
      rejects([&] { profiles.for_conversation(s, "missing"); });
      const auto original = s;
      s.file_search = s.system_information = s.web_search = s.man_page = s.package_queries = s.workspace_edits = true;
      auto host = s;
      s = profiles.for_conversation(host, first.id);
      rejects([&] { save_settings(tmp.path / "wrong.json", s); });
      require(s.command_mode == 0 && !s.workspace_edits && !s.file_search && !s.web_search &&
          !s.package_queries && !s.system_information && !s.man_page && s.workspace_files, "Server grant leaked");
      require(invoke("read_file", R"({"path":"src/example","start_line":2})") == "needle\n", "Project read failed");
      rejects([&] { shell("pwd"); });
      rejects([&] { invoke("git_diff"); });
      rejects([&] { invoke("write_file", R"({"path":"file","content":"forbidden"})"); });
      rejects([&] { invoke("read_file", R"({"path":"escape/outside"})"); });
      rejects([&] { execute_tool(s, "system_information", "{}", cancel); });
      close(open_project_attachment(first, fs::path(alias) / "src/example"));
      for (auto bad : {root / "link", root / "hard", root / "escape/outside", tmp.path / "outside"})
        rejects([&] { close(open_project_attachment(first, bad)); });
      fs::rename(root, tmp.path / "previous");
      fs::create_directory(root);
      rejects([&] { invoke("list_directory", R"({"path":"."})"); });
      rejects([&] { close(open_project_attachment(first, root / "src/example")); });
      fs::remove(root);
      fs::rename(tmp.path / "previous", root);
      s = profiles.for_conversation(host, second.id);
      rejects([&] { invoke("list_directory", R"({"path":"."})"); });
      rejects([&] { invoke("write_file", R"({"path":"../outside","content":"forbidden"})"); });
      require(invoke("write_file", R"({"path":"file","content":"project two"})").starts_with("Created") &&
          fs::exists(other / "file") && !fs::exists(root / "file"), "Wrote into a different project");
      s = original;
    }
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
    s.command_mode = 0;
    s.workspace_files = false;
    auto create = [&] { return invoke("write_file", R"({"path":"new.txt","content":"one\ntwo\nthree\n"})"); };
    auto patch = [&] { return invoke("apply_patch", R"({"path":"new.txt","old_text":"two","new_text":"updated"})"); };
    rejects(create);
    rejects(patch);
    s.workspace_edits = true;
    require(tools_enabled(s) && tool_definitions(s).contains("apply_patch") &&
        !tool_definitions(s).contains("run_shell_command"), "Edit-only settings leaked");
    save_settings(tmp.path / "settings.json", s);
    require(load_settings(tmp.path / "settings.json").workspace_edits, "Edit setting lost");
    const auto target = root / "new.txt";
    auto contents = [&] {
      std::ifstream file(target);
      return std::string(std::istreambuf_iterator<char>(file), {});
    };
    allow = false;
    rejects(create);
    require(!fs::exists(target), "Declined file creation ran");
    allow = true;
    require(create().starts_with("Created") && diff.contains("+ two") && contents() == "one\ntwo\nthree\n",
        "Create preview or contents missing");
    struct stat st{};
    require(!stat(target.c_str(), &st) && (st.st_mode & 0777) == 0600, "New file permissions");
    rejects(create);
    rejects([&] { invoke("write_file", R"({"path":"escape/other","content":"x"})"); });
    rejects([&] { invoke("write_file", R"({"path":"../other","content":"x"})"); });
    rejects([&] { invoke("write_file", R"({"path":".hidden","content":"x"})"); });
    rejects([&] { invoke("write_file", R"({"path":"bad","content":"x\u202ey"})"); });
    rejects([&] { invoke("apply_patch", R"({"path":"new.txt","old_text":"e","new_text":"X"})"); });
    rejects([&] { invoke("apply_patch", R"({"path":"link","old_text":"private","new_text":"X"})"); });
    rejects([&] { invoke("apply_patch", R"({"path":"hard","old_text":"private","new_text":"X"})"); });
    on_diff = [&] {
      fs::create_directories(tmp.path / "other/project");
      fs::remove(tmp.path / "home");
      fs::create_directory_symlink("other", tmp.path / "home");
      return true;
    };
    rejects(patch);
    require(contents() == "one\ntwo\nthree\n", "Patch survived workspace redirection");
    fs::remove(tmp.path / "home");
    fs::create_directory_symlink("usr/home", tmp.path / "home");
    on_diff = [] { return false; };
    rejects(patch);
    require(diff == "@@ line 2 @@\n- two\n+ updated\n" && contents() == "one\ntwo\nthree\n", "Failed diff review");
    on_diff = [&] { std::ofstream(target, std::ios::app) << "external\n"; return true; };
    rejects(patch);
    require(contents().ends_with("external\n"), "External edit overwritten");
    on_diff = [] { return true; };
    require(!chmod(target.c_str(), 0740) && patch().starts_with("Patched") &&
        contents() == "one\nupdated\nthree\nexternal\n", "Patch failed");
    require(!stat(target.c_str(), &st) && (st.st_mode & 0777) == 0740, "Mode lost");
    on_diff = [&] {
      fs::rename(target, root / "backup");
      fs::create_symlink(root / "backup", target);
      return true;
    };
    rejects([&] { invoke("apply_patch", R"({"path":"new.txt","old_text":"one","new_text":"error"})"); });
    require(contents().starts_with("one\n"), "Symlink substitution succeeded");
    for (auto& entry : fs::directory_iterator(root))
      require(!entry.path().filename().string().starts_with(".chat-edit-"), "Left staged file behind");
    s.command_mode = 2;
    std::jthread stop([&] { g_usleep(150000); g_cancellable_cancel(cancel); });
    rejects([&] { shell("sleep 30"); });
    stop.join();
    g_object_unref(cancel);
    std::cout << "PASS: workspace tools\n";
    return 0;
  } catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
