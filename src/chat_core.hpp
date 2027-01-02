// Copyright (c) 2026 Lucas Holt
// SPDX-License-Identifier: BSD-2-Clause
#pragma once
#include <gio/gio.h>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace midnight::chat {
inline constexpr std::size_t max_thread_messages = 100000;
// Saved-history field limits. load_threads rejects larger fields and
// save_threads clamps to them, so a file this program writes always reloads.
inline constexpr std::size_t max_title_bytes = 256, max_summary_bytes = 32768,
    max_message_bytes = 256 * 1024, max_tool_arguments_bytes = 4096, max_tool_result_bytes = 8192;

struct ModelSettings {
  int context, reply, input_price, output_price;
  // Thousandths. Negative values leave sampling to the provider.
  int temperature{-1}, top_p{-1};
  std::string instructions{};
};
struct Settings {
  std::map<std::string, ModelSettings> overrides;
  ModelSettings selected_model() const {
    if (auto it = overrides.find(model); it != overrides.end()) return it->second;
    return {context, reply, input_price, output_price};
  }
  std::string instructions;
  std::string provider{"ollama"};
  std::string url{"http://localhost/v1"}, model, token;
  int port{11434}, context{8192}, reply{1024};
  int tool_rounds{12}, tool_calls{24}, request_timeout{900};
  // USD per million tokens, in millionths of a dollar.
  int input_price{}, output_price{};
  bool authenticate{};
  std::string tls_ca_file;
  bool ignore_tls_errors{};
  bool streaming{true};
  // Request-only binding. Server profiles never store project permissions here.
  std::string project_id, project_identity;
  std::string workspace;
  bool workspace_files{}, workspace_edits{};
  int command_mode{}; // 0 disabled, 1 fixed diagnostics, 2 arbitrary commands with approval
  bool man_page{}, file_search{}, system_information{}, package_queries{}, web_search{};
  std::string search_provider{"brave"}, search_url, search_token;
};
struct ProviderPreset {
  const char* id;
  const char* label;
  const char* url;
  int port;
  bool authenticate;
};
inline const std::vector<ProviderPreset>& provider_presets() {
  static const std::vector<ProviderPreset> presets{
    {"ollama", "Ollama", "http://localhost/v1", 11434, false},
    {"llamacpp", "llama.cpp", "http://localhost/v1", 8080, false},
    {"litellm", "LiteLLM", "https://localhost/v1", 4000, true},
    {"openai", "OpenAI", "https://api.openai.com/v1", 0, true},
    {"mistral", "Mistral AI", "https://api.mistral.ai/v1", 0, true},
    {"google", "Google AI (Gemini)", "https://generativelanguage.googleapis.com/v1beta/openai", 0, true},
    {"vertex", "Google Cloud Vertex AI", "https://us-central1-aiplatform.googleapis.com/v1beta1/projects/PROJECT_ID/locations/us-central1/endpoints/openapi", 0, true},
    {"custom", "Custom", "", 0, false},
  };
  return presets;
}
inline const ProviderPreset* find_provider_preset(const std::string& id) {
  for (const auto& p : provider_presets()) if (p.id == id) return &p;
  return nullptr;
}
inline constexpr std::size_t max_servers = 32;
struct ServerProfile {
  std::string id, name;
  Settings settings;
};
struct Project {
  std::string id, name, root, identity;
  bool reads{}, edits{};
};
inline constexpr std::size_t max_projects = 128;
Project new_project(std::string name, const std::filesystem::path& folder);
struct ServerProfiles {
  std::vector<Project> projects;
  std::string selected_project;
  const Project* project(const std::string& id) const;
  Settings for_conversation(const Settings& server, const std::string& project_id) const;
  std::string selected;
  std::vector<ServerProfile> servers;
  std::map<std::string, std::string> prompts;
  int daily_limit{};
};
ServerProfile new_server_profile(const std::string& name);
ServerProfiles load_server_profiles(const std::filesystem::path& path);
void save_server_profiles(const std::filesystem::path& path, const ServerProfiles& profiles);
struct ToolUse {
  std::string id, name, arguments, result;
  std::string diff{}; // Local confirmation only. Never serialized or returned to the model.
};
struct Attachment {
  std::string name, data; // UTF-8 or a re-encoded image data URL.
  std::size_t tokens{};
  bool image{};
};
struct Message {
  std::string role, text;
  std::vector<ToolUse> tools{};
  std::int64_t timestamp{}; // UTC seconds, zero for legacy messages.
  std::string reasoning{}; // Provider-supplied text, displayed only in this session.
  std::vector<Attachment> files{}; // Pending request only.
};
struct Alternative {
  std::string prompt;
  Message answer;
  std::int64_t prompt_time{};
};
// The selected turn lives in messages. Only that turn can enter API requests,
// summaries and token estimates. Other versions are ordered by creation.
struct Versions {
  std::size_t selected{};
  std::vector<Alternative> others;
};
inline constexpr std::size_t max_versions = 32, reasoning_window = 32;
struct Thread {
  std::string id, title{"New conversation"}, summary;
  std::size_t compacted{};
  // Model and effective context size that wrote the current summary.
  std::string summary_model;
  int summary_context{};
  std::vector<Message> messages;
  // First message included in the summary, excluding pre-reset history.
  std::size_t summary_start{};
  std::map<std::size_t, Versions> versions; // Indexed by assistant message.
  bool can_regenerate() const {
    return messages.size() >= compacted + 2 && messages.size() % 2 == 0;
  }
  std::string project_id;
  bool pinned{}, archived{}, renamed{};
  void update_title();
  Thread branch(std::size_t index) const;
  bool matches(const std::string& query) const;
  void select_version(std::size_t position);
  void prepare_replacement(const std::string& prompt);
  // Per-session state, never written to the transcript.
  bool temporary{};
  std::string approved_destination, retry_prompt;
};
bool has_message_text(std::string_view text);
// Throw std::runtime_error on invalid input, storage, protocol or transport errors.
std::string endpoint(const Settings& settings);
// True when an enabled bearer token would travel over plain HTTP to a host
// other than loopback. False for invalid URLs; validate() reports those.
bool cleartext_credentials(const Settings& settings);
std::vector<std::string> models(const Settings& settings, GCancellable* cancel);
Settings load_settings(const std::filesystem::path& path);
void save_settings(const std::filesystem::path& path, const Settings& settings);
std::vector<Thread> load_threads(const std::filesystem::path& path);
void save_threads(const std::filesystem::path& path, const std::vector<Thread>& threads);
struct DailyBudget {
  std::filesystem::path path;
  int limit{}; // Across all profiles. Zero disables enforcement.
  std::uint64_t used() const;
};
struct Capabilities {
  enum Support { Unknown, Yes, No };
  Support tools{}, vision{}, reasoning{};
  std::string describe() const;
};
struct ContextInfo {
  int tokens{};
  std::string source;
  // Estimated tokens the context occupies after the operation, and how they
  // were counted: the local estimate or the server's tokenizer.
  int used{};
  Capabilities capabilities{};
  int reported{}; // Server context window before applying local caps, zero if unknown.
  std::string tokenizer{"local estimate"};
  std::uint64_t input_tokens{}, output_tokens{}, summary_tokens{};
  std::size_t summaries{}, requests{};
  double cost_usd{};
  bool estimated{}, priced{};
  double tokens_per_second{}, first_token_seconds{};
};
struct ModelStats {
  std::size_t replies{}, summaries{};
  std::uint64_t summary_tokens{};
  double cost_usd{};
  bool estimated{}, priced{}, unpriced{};
  std::uint64_t input_tokens{};
  std::uint64_t output_tokens{};
  double first_token_seconds_sum{};
  std::size_t first_token_samples{};
  double tokens_per_second_sum{};
  std::size_t tokens_per_second_samples{};
  std::uint64_t total_tokens() const { return input_tokens + output_tokens; }
  double average_tokens_per_second() const {
    return tokens_per_second_samples ? tokens_per_second_sum / static_cast<double>(tokens_per_second_samples) : 0.0;
  }
};
inline void record_model_stats(std::map<std::string, ModelStats>& stats, const std::string& model, const ContextInfo& info, bool reply = true) {
  if (model.empty()) return;
  auto& entry = stats[model];
  if (reply) ++entry.replies;
  entry.summaries += info.summaries;
  entry.summary_tokens += info.summary_tokens;
  entry.estimated |= info.estimated;
  entry.priced |= info.priced;
  entry.unpriced |= !info.priced;
  entry.cost_usd += info.cost_usd;
  entry.input_tokens += info.input_tokens;
  entry.output_tokens += info.output_tokens;
  if (reply && info.first_token_seconds > 0) {
    entry.first_token_seconds_sum += info.first_token_seconds;
    ++entry.first_token_samples;
  }
  if (info.tokens_per_second > 0.0) {
    entry.tokens_per_second_sum += info.tokens_per_second;
    ++entry.tokens_per_second_samples;
  }
}
// Best-effort, bounded discovery. The configured context remains an upper bound.
// Answers from a reachable server are cached per server and model for five
// minutes; forget_context_limits() drops the cache after settings change.
ContextInfo context_limit(const Settings& settings, GCancellable* cancel, bool inspect = false);
void forget_context_limits();
// Local token estimate without a server: one token per three ASCII letters or
// digits and one per other byte. Deliberately conservative for non-Latin text.
std::size_t estimate_tokens(const std::string& text);
// Compaction policy. Returns the size to summarize down to, or zero while the
// used context stays below the trigger. Exposed for tests.
std::size_t compaction_target(std::size_t used, std::size_t budget);
// Reports (messages summarized so far, messages eligible) from the worker
// thread after each summarized turn.
using Progress = std::function<void(std::size_t compacted, std::size_t total)>;
Thread compact(const Settings& settings, Thread thread, GCancellable* cancel, ContextInfo* info = nullptr,
    const Progress& progress = {}, const DailyBudget* daily = nullptr);
// Runs off the GTK thread. Updates a copy, committing summaries only on success.
// Each model-requested tool requires explicit authorization before execution.
using ToolConfirm = std::function<bool(const ToolUse& tool, bool has_local_results)>;
// Worker-thread text fragments. An empty fragment clears the tentative
// text when the model requests tools instead of finishing the answer.
using ReplyDelta = std::function<void(std::string_view)>;
Thread complete(const Settings& settings, Thread thread, GCancellable* cancel, ContextInfo* info = nullptr,
    const ToolConfirm& confirm = {}, const Progress& progress = {}, const DailyBudget* daily = nullptr,
    const ReplyDelta& preview = {});
}
