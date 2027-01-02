// Copyright (c) 2026 Lucas Holt
// SPDX-License-Identifier: BSD-2-Clause
#include "chat_core.hpp"
#include "private_state.hpp"
#include "chat_rate_limit.hpp"
#include <cmath>
#include <algorithm>
#include <iostream>
#include <stdexcept>
#include <sys/stat.h>
#include <thread>
using namespace midnight::chat;
void require(bool result, const char* message) { if (!result) throw std::runtime_error(message); }
template<class F> void rejects(F f) {
  bool rejected = false;
  try { f(); } catch (const std::exception&) { rejected = true; }
  require(rejected, "Expected rejection");
}
int main(int argc, char** argv) {
  try {
    require(argc >= 4, "usage: chat_test base-url port temporary-directory [live-model]");
    require(estimate_tokens("") == 0 && estimate_tokens("Hello") == 2 && estimate_tokens("Hello world.") == 6 &&
        estimate_tokens("海") == 3 && estimate_tokens(std::string(100, ' ')) == 100, "Token estimate");
    require(compaction_target(800, 1000) == 0 && compaction_target(801, 1000) == 600 && compaction_target(951, 1000) == 400,
        "Compaction policy");
    Settings s; s.url = argv[1]; s.port = std::stoi(argv[2]); s.model = argc > 4 ? argv[4] : "fixture";
    const std::filesystem::path root(argv[3]);
    auto* cancel = g_cancellable_new();
    if (argc == 4) {
      auto blank = s;
      blank.url.insert(blank.url.rfind("/v1"), "/blank");
      for (const char* text : {"", " \t\n\r\v\f", "\u0085\u00a0\u2003\u2028\u3000", "\u200b\u200d\ufeff\u2800"}) {
        Thread pending;
        pending.messages.push_back({"user", text});
        require(!has_message_text(text), "Blank message accepted");
        rejects([&] { complete(blank, pending, cancel); });
      }
      Thread formatted;
      formatted.messages.push_back({"user", "  \t海\n  "});
      complete(s, formatted, cancel);
    }
    const auto available = models(s, cancel);
    require(std::find(available.begin(), available.end(), s.model) != available.end(), "Model missing from discovery");
    std::cout << "Discovered " << available.size() << " models; selected " << s.model << std::endl;
    Thread t; t.id = "1afdb7f8-dff7-414a-b2bc-e0a56f2e8aa4";
    t.messages.push_back({"user", "My name is Robin. Please greet me in one short sentence."});
    s.reply = 128;
    ContextInfo reply_info;
    t = complete(s, t, cancel, &reply_info);
    std::cout << "First reply: " << t.messages.back().text << std::endl;
    if (argc <= 4) {
      require(reply_info.input_tokens == 120 && reply_info.output_tokens == 30 && reply_info.tokens_per_second > 0.0,
          "Usage metrics or fallback throughput missing");
      Settings timed = s; timed.model = "fixture-timings";
      Thread timed_t; timed_t.id = t.id; timed_t.messages.push_back({"user", "Hello"});
      ContextInfo timed_info;
      timed_t = complete(timed, std::move(timed_t), cancel, &timed_info);
      require(timed_info.input_tokens == 120 && timed_info.output_tokens == 30 && timed_info.tokens_per_second == 42.5,
          "Server timings.predicted_per_second not used");
      std::map<std::string, ModelStats> session_stats;
      record_model_stats(session_stats, s.model, reply_info);
      ContextInfo second_reply = reply_info;
      second_reply.input_tokens = 80; second_reply.output_tokens = 20; second_reply.tokens_per_second = 0.0;
      record_model_stats(session_stats, s.model, second_reply);
      record_model_stats(session_stats, timed.model, timed_info);
      require(session_stats[s.model].replies == 2 && session_stats[s.model].input_tokens == 200 &&
          session_stats[s.model].output_tokens == 50 && session_stats[s.model].total_tokens() == 250 &&
          session_stats[s.model].average_tokens_per_second() == reply_info.tokens_per_second &&
          session_stats[timed.model].replies == 1 && session_stats[timed.model].average_tokens_per_second() == 42.5,
          "Per-model session statistics aggregation failed");
    }
    t.messages.push_back({"user", "What name did I tell you? Answer with just the name."});
    t = complete(s, t, cancel);
    std::cout << "Context reply: " << t.messages.back().text << std::endl;
    require(t.messages.back().text.find("Robin") != std::string::npos, "Conversation context lost");
    save_settings(root / "config/settings.json", s);
    require(load_settings(root / "config/settings.json").model == s.model, "Settings roundtrip");
    s.context = 2048;
    t.messages.clear();
    for (int i = 0; i < 7; ++i) {
      t.messages.push_back({"user", "My name is Robin. I enjoy walking by the sea. " + std::string(100, ' ')});
      t.messages.push_back({"assistant", "Hello Robin. Walking by the sea sounds relaxing. " + std::string(100, ' ')});
    }
    t.messages.push_back({"user", "What is my name? Answer briefly."});
    t = complete(s, t, cancel);
    require(t.compacted > 0 && !t.summary.empty(), "Compaction did not run");
    require(t.messages.size() == 16, "Compaction discarded transcript");
    std::cout << "Compacted " << t.compacted << " messages; reply: " << t.messages.back().text << std::endl;
    save_threads(root / "data/threads.json", {t});
    const auto restored = load_threads(root / "data/threads.json");
    require(restored.size() == 1 && restored[0].summary == t.summary && restored[0].messages.size() == 16, "History roundtrip");
    require(t.summary_model == s.model && t.summary_context == 2048 && restored[0].summary_model == s.model &&
        restored[0].summary_context == 2048, "Summary metadata roundtrip");
    struct stat st{};
    require(stat((root / "data/threads.json").c_str(), &st) == 0 && (st.st_mode & 0777) == 0600, "History permissions");
    if (argc > 4) { g_object_unref(cancel); return 0; }
    {
      auto versions = restored.front();
      versions.messages[14].timestamp = 1700000000;
      versions.messages.back().timestamp = 1700000001;
      versions.messages.back().tools.push_back({"id", "fixture", "{}", "first result"});
      rejects([&] { versions.prepare_replacement("  "); });
      versions.prepare_replacement("Revised question");
      versions.messages.push_back({"assistant", "Second answer"});
      versions.select_version(0);
      versions.prepare_replacement("Third question");
      versions.messages.push_back({"assistant", "Third answer"});
      versions.select_version(1);
      const auto path = root / "data/versions.json";
      save_threads(path, {versions});
      versions = load_threads(path).front();
      require(versions.messages[14].text == "Revised question" && versions.messages.back().tools.empty(),
          "Wrong prompt or tools for selected version");
      versions.select_version(0);
      require(versions.messages[14].timestamp == 1700000000 && versions.messages.back().timestamp == 1700000001,
          "Version timestamps lost");
      require(versions.messages.back().tools.at(0).result == "first result", "Lost alternative tool result");
      versions.select_version(2);
      require(versions.messages.back().text == "Third answer", "Lost newest version");
      versions.compacted = versions.messages.size();
      rejects([&] { versions.select_version(1); });
      rejects([&] { versions.prepare_replacement("Outside context"); });
      versions.temporary = true;
      save_threads(path, {versions});
      require(load_threads(path).empty(), "Temporary alternatives saved");
    }
    DailyBudget daily{root / "data/daily.json", 3000};
    auto priced = s;
    priced.input_price = 2000000; priced.output_price = 5000000;
    Thread one; one.messages.push_back({"user", "How much?"});
    auto streamed = priced;
    require(streamed.streaming, "Streaming default off");
    streamed.model = "fixture-stream";
    streamed.overrides[streamed.model] = {4096, 512, 1000000, 3000000};
    DailyBudget stream_day{root / "data/stream-day.json", 3000};
    ContextInfo streamed_info;
    std::vector<std::string> fragments;
    auto result = complete(streamed, one, cancel, &streamed_info, {}, {}, &stream_day,
        [&](std::string_view fragment) { fragments.emplace_back(fragment); });
    require(fragments == std::vector<std::string>{"Hi 海", "!"} && result.messages.back().text == "Hi 海!",
        "Streamed text assembly failed");
    require(stream_day.used() == 150 && !streamed_info.estimated && streamed_info.first_token_seconds > 0 &&
        streamed_info.tokens == 4096 && std::abs(streamed_info.cost_usd - 0.000210) < 1e-10, "Streamed usage or timing wrong");
    // With no provider timing the rate uses the actual request duration.
    require(streamed_info.tokens_per_second > 0 &&
        streamed_info.first_token_seconds + 0.15 < 30.0 / streamed_info.tokens_per_second,
        "First token time includes the delayed completion");
    for (const std::string model : {"fixture-stream-usage", "fixture-json-usage",
                                    "fixture-stream-filtered", "fixture-json-filtered"}) {
      streamed.model = model;
      const auto before = stream_day.used();
      ContextInfo failed;
      std::string error;
      try { complete(streamed, one, cancel, &failed, {}, {}, &stream_day); }
      catch (const std::runtime_error& e) { error = e.what(); }
      require(error.contains(model.ends_with("filtered") ? "provider filtered" : "no choices"),
          "Missing filtered or empty reply diagnosis");
      require(failed.requests == 1 && !failed.estimated && failed.input_tokens == 120 &&
          failed.output_tokens == 30 && stream_day.used() == before + 150 &&
          std::abs(failed.cost_usd - 0.000390) < 1e-10, "Failed reply usage lost or counted twice");
    }
    for (auto suffix : {"drop", "error", "invalid", "huge"}) {
      streamed.model = std::string("fixture-stream-") + suffix;
      ContextInfo partial;
      rejects([&] { complete(streamed, one, cancel, &partial); });
      require(partial.estimated && partial.requests == 1 && partial.output_tokens == estimate_tokens("Hi 海"),
          "Incorrect partial reply token estimate");
    }
    streamed.streaming = false;
    streamed.model = "fixture-buffered";
    save_settings(root / "config/stream.json", streamed);
    auto buffered = load_settings(root / "config/stream.json");
    require(!buffered.streaming && complete(buffered, one, cancel).messages.back().text == "Hello Robin.",
        "Disabled streaming not preserved");
    ContextInfo charged;
    complete(priced, one, cancel, &charged, {}, {}, &daily);
    require(charged.requests == 1 && !charged.estimated && daily.used() == 150 &&
        std::abs(charged.cost_usd - 0.000390) < 1e-10, "Daily usage or price wrong");
    require(stat(daily.path.c_str(), &st) == 0 && (st.st_mode & 0777) == 0600, "Usage permissions");
    DailyBudget reopened{daily.path, 150};
    auto blocked = s; blocked.url.insert(blocked.url.rfind("/v1"), "/over-budget");
    rejects([&] { complete(blocked, one, cancel, nullptr, {}, {}, &reopened); });
    require(reopened.used() == 150, "Budget reset across profiles or restarts");
    require(midnight::write_private_state(daily.path, R"({"date":20000101,"tokens":99999})").has_value() &&
        daily.used() == 0, "Local day did not reset");
    auto capped = s;
    capped.model = "fixture-capped";
    DailyBudget small_day{root / "data/capped.json", 400};
    complete(capped, one, cancel, nullptr, {}, {}, &small_day);
    require(small_day.used() == 150, "Capped request charged for unused output");
    auto unmetered = s; unmetered.model = "fixture-unmetered";
    complete(unmetered, one, cancel, &charged, {}, {}, &daily);
    require(charged.estimated && charged.output_tokens && daily.used() == charged.input_tokens + charged.output_tokens,
        "Unreported usage not estimated");
    for (const auto* route : {"/throttled", "/dated", "/no-delay"}) {
      auto limited = s; limited.url.insert(limited.url.rfind("/v1"), route);
      for (int attempt = 0; attempt < 2; ++attempt) {
        try { complete(limited, one, cancel); require(false, "429 ignored"); }
        catch (const RateLimited& e) {
          const std::string why = e.what();
          require(why.find("429") != std::string::npos, "Unclear rate limit message");
          if (!attempt) {
            const auto seconds = std::stoi(why.substr(why.find("again in ") + 9));
            if (limited.url.find("/dated/") != std::string::npos) require(seconds > 110 && seconds <= 120, "HTTP date ignored");
            else require(seconds == (limited.url.find("/throttled/") != std::string::npos ? 30 : 60), "Retry-After ignored");
          }
        }
      }
    }
    // Discovery is scoped to the selected model and can only lower the cap.
    auto discovered = s; discovered.context = 16384; discovered.model = "fixture-running";
    auto limit = context_limit(discovered, cancel);
    require(limit.tokens == 3072 && limit.source == "Ollama running model", "Runtime allocation not detected");
    discovered.context = 2048;
    require(context_limit(discovered, cancel).tokens == 2048, "Discovery raised the configured cap");
    discovered.context = 16384; discovered.model = "fixture-metadata";
    require(context_limit(discovered, cancel).tokens == 4096, "Gateway metadata not detected");
    discovered.overrides["fixture-metadata"] = {3072, 512, 0, 0};
    const auto model_cap = context_limit(discovered, cancel);
    require(model_cap.tokens == 3072 && model_cap.reported == 4096, "Lost model cap or advertised capacity");
    require(model_cap.capabilities.tools == Capabilities::Yes && model_cap.capabilities.vision == Capabilities::No &&
        model_cap.capabilities.reasoning == Capabilities::Yes, "Model capabilities lost");
    auto image_turn = one;
    image_turn.messages.back().files.push_back({"sample", "data:image/png;base64,eA==", 768, true});
    rejects([&] { complete(discovered, image_turn, cancel); });
    discovered.model = "fixture-invalid";
    require(context_limit(discovered, cancel).tokens == 16384, "Malformed metadata accepted");
    discovered.model = "fixture-unloaded";
    require(context_limit(discovered, cancel).tokens == 16384, "Unrelated running model affected limit");
    discovered.model = "fixture-running";
    discovered.url = std::string(argv[1]);
    discovered.url.insert(discovered.url.rfind("/v1"), "/proxy");
    require(context_limit(discovered, cancel).tokens == 3072, "Reverse proxy prefix lost");
    // Repeated discovery for one server and model is answered from the cache;
    // the fixture counts the /proxy/api/ps requests. Forgetting probes again.
    require(context_limit(discovered, cancel).tokens == 3072 && context_limit(discovered, cancel).tokens == 3072, "Cached discovery");
    forget_context_limits();
    require(context_limit(discovered, cancel).tokens == 3072, "Discovery after cache reset");
    // A llama.cpp /tokenize route calibrates the estimate: prose padded with
    // whitespace that compacts under the local estimate fits once measured.
    Thread padded; padded.id = t.id;
    for (int i = 0; i < 6; ++i) {
      padded.messages.push_back({"user", "My name is Robin. I enjoy walking by the sea. " + std::string(100, ' ')});
      padded.messages.push_back({"assistant", "Hello Robin. Walking by the sea sounds relaxing. " + std::string(100, ' ')});
    }
    padded.messages.push_back({"user", "What is my name? Answer briefly."});
    ContextInfo local_info;
    require(complete(s, padded, cancel, &local_info).compacted > 0 && local_info.tokenizer == "local estimate" && local_info.used > 0,
        "Local estimate did not compact padded prose");
    auto calibrated = s; calibrated.url.insert(calibrated.url.rfind("/v1"), "/tokenizer");
    ContextInfo measured_info;
    require(complete(calibrated, padded, cancel, &measured_info).compacted == 0 && measured_info.tokenizer == "server tokenizer",
        "Server tokenizer did not calibrate the estimate");
    Thread early; early.id = t.id;
    for (int i = 0; i < 3; ++i) {
      early.messages.push_back({"user", std::string(480, 'u')});
      early.messages.push_back({"assistant", std::string(480, 'a')});
    }
    early.messages.push_back({"user", "Continue, Robin"});
    auto small = s; small.context = 8192; small.model = "fixture-small";
    ContextInfo info;
    auto packed = complete(small, early, cancel, &info);
    require(info.summaries > 0 && info.requests == info.summaries + 1 &&
        info.summary_tokens == info.summaries * 150 && info.input_tokens == info.requests * 120 &&
        info.output_tokens == info.requests * 30, "Automatic summary usage missing");
    require(info.tokens == 2048 && packed.compacted > 0, "Did not compact before the discovered limit");
    require(packed.compacted <= 4 && packed.messages[4].text == early.messages[4].text,
        "Compaction failed to preserve newest complete turn");
    // This input fits the hard budget but exceeds the early trigger.
    auto configured_small = s; configured_small.context = 2048;
    require(complete(configured_small, early, cancel).compacted > 0, "Early compaction trigger failed");
    auto manual = early; manual.messages.pop_back();
    std::vector<std::pair<std::size_t, std::size_t>> progress;
    const auto before_summary = daily.used();
    auto compacted = compact(priced, manual, cancel, &charged,
        [&](std::size_t done, std::size_t total) { progress.emplace_back(done, total); }, &daily);
    std::map<std::string, ModelStats> stats;
    record_model_stats(stats, priced.model, charged, false);
    const auto& manual_stats = stats.at(priced.model);
    require(manual_stats.replies == 0 && manual_stats.summaries == 2 &&
        manual_stats.summary_tokens == 300 && daily.used() == before_summary + 300 &&
        std::abs(manual_stats.cost_usd - 0.000780) < 1e-10, "Manual summary usage missing");
    require(compacted.compacted == 4 && compacted.messages.size() == manual.messages.size() &&
        compacted.messages.back().text == manual.messages.back().text, "Manual compaction lost latest turn/transcript");
    require(progress.size() == 2 && progress.back() == std::pair<std::size_t, std::size_t>(4, 6), "Compaction progress not reported");
    require(compacted.summary_model == s.model && compacted.summary_context == 2048, "Summary metadata missing");
    // A summary written for a larger window is condensed instead of failing.
    auto oversized = manual; oversized.summary = std::string(6000, 'S'); oversized.compacted = 2;
    const auto condensed = compact(s, oversized, cancel);
    require(condensed.compacted == 4 && condensed.summary.size() < 100, "Oversized summary was not condensed");
    // An old turn larger than the entire window must be folded in UTF-8 safe chunks.
    auto huge = early;
    huge.messages[0].text.clear();
    for (int i = 0; i < 1800; ++i) huge.messages[0].text += "海";
    huge.messages[1].tools.push_back({"old_tool", "system_information", "{}", std::string(3000, 'T')});
    const auto original = huge.messages[0].text;
    auto chunked = complete(small, huge, cancel);
    require(chunked.compacted >= 2 && chunked.messages[0].text == original &&
        chunked.messages[1].tools[0].result.size() == 3000, "Oversized old turn was lost or not compacted");
    auto stopping = s; stopping.model = "fixture-cancel";
    std::thread compact_stopper([&] { std::this_thread::sleep_for(std::chrono::milliseconds(100)); g_cancellable_cancel(cancel); });
    rejects([&] { compact(stopping, manual, cancel); }); compact_stopper.join();
    require(manual.compacted == 0 && manual.summary.empty(), "Cancelled compaction changed original history");
    g_cancellable_reset(cancel);
    stopping.model = "fixture-fail";
    rejects([&] { compact(stopping, manual, cancel); });
    require(manual.compacted == 0 && manual.summary.empty(), "Failed compaction changed original history");
    auto legacy = s; legacy.authenticate = true; legacy.token = "legacy-secret";
    const auto profile_path = root / "profiles/settings.json";
    save_settings(profile_path, legacy);
    const auto legacy_bytes = midnight::read_private_state(profile_path, 16 * 1024 * 1024);
    auto profiles = load_server_profiles(profile_path);
    require(profiles.servers.size() == 1 && profiles.selected == profiles.servers[0].id &&
        profiles.servers[0].settings.token == legacy.token && profiles.servers[0].settings.model == legacy.model,
        "Legacy server migration lost settings");
    require(midnight::read_private_state(profile_path, 16 * 1024 * 1024) == legacy_bytes,
        "Loading legacy settings rewrote the file");
    auto second = new_server_profile("Second server");
    require(!second.settings.authenticate && second.settings.token.empty() && !second.settings.system_information,
        "New server inherited credentials or tool permissions");
    second.settings.provider = "litellm";
    second.settings.url = "https://localhost/other/v1"; second.settings.port = 4000;
    second.settings.model = "second-model"; second.settings.authenticate = true; second.settings.token = "second-secret";
    second.settings.tls_ca_file = "/etc/ssl/litellm-ca.pem"; second.settings.ignore_tls_errors = true;
    second.settings.context = 16384; second.settings.system_information = true;
    profiles.daily_limit = 120000;
    second.settings.input_price = 1500000; second.settings.output_price = 3500000;
    second.settings.instructions = "Profile guidance";
    profiles.prompts["Explain"] = "Explain {{input}}";
    second.settings.overrides["second-model"] = {4096, 256, 0, 750000, 0, 750, "Specific guidance"};
    profiles.selected = second.id; profiles.servers.push_back(second);
    save_server_profiles(profile_path, profiles);
    const auto reloaded_profiles = load_server_profiles(profile_path);
    auto switched = reloaded_profiles.servers.at(1).settings;
    require(switched.selected_model().context == 4096 && switched.selected_model().reply == 256 &&
        switched.selected_model().input_price == 0 && switched.selected_model().output_price == 750000,
        "Model override lost");
    require(switched.selected_model().temperature == 0 && switched.selected_model().top_p == 750 &&
        switched.selected_model().instructions == "Specific guidance" && switched.instructions == "Profile guidance" &&
        reloaded_profiles.prompts.at("Explain") == "Explain {{input}}", "Lost model settings or templates");
    switched.model = "other";
    require(switched.selected_model().temperature == -1 && switched.selected_model().instructions.empty(),
        "Sampling override leaked across models");
    require(switched.selected_model().context == 16384 && switched.selected_model().input_price == 1500000,
        "Override leaked to another model");
    switched.overrides["bad"] = {2048, 2048, 1, 1};
    rejects([&] { save_settings(root / "invalid-model.json", switched); });
    require(reloaded_profiles.daily_limit == 120000 && reloaded_profiles.servers.at(1).settings.input_price == 1500000 &&
        reloaded_profiles.servers.at(1).settings.output_price == 3500000, "Budget or cost settings lost");
    require(reloaded_profiles.selected == second.id && reloaded_profiles.servers.size() == 2 &&
        reloaded_profiles.servers[0].settings.token == "legacy-secret" &&
        reloaded_profiles.servers[0].settings.provider == "ollama" &&
        reloaded_profiles.servers[0].settings.tls_ca_file.empty() && !reloaded_profiles.servers[0].settings.ignore_tls_errors &&
        reloaded_profiles.servers[1].settings.provider == "litellm" &&
        reloaded_profiles.servers[1].settings.token == "second-secret" &&
        reloaded_profiles.servers[1].settings.port == 4000 && reloaded_profiles.servers[1].settings.model == "second-model" &&
        reloaded_profiles.servers[1].settings.tls_ca_file == "/etc/ssl/litellm-ca.pem" &&
        reloaded_profiles.servers[1].settings.ignore_tls_errors &&
        reloaded_profiles.servers[1].settings.context == 16384 && reloaded_profiles.servers[1].settings.system_information,
        "Server profile roundtrip lost or mixed settings");
    {
      Settings openai; openai.provider = "openai"; openai.url = find_provider_preset("openai")->url;
      openai.port = find_provider_preset("openai")->port; openai.authenticate = find_provider_preset("openai")->authenticate;
      openai.token = "openai-key";
      require(openai.authenticate && endpoint(openai) == "https://api.openai.com/v1/chat/completions", "OpenAI endpoint URL");
      Settings mistral; mistral.provider = "mistral"; mistral.url = find_provider_preset("mistral")->url;
      mistral.port = find_provider_preset("mistral")->port; mistral.authenticate = true; mistral.token = "mistral-key";
      require(endpoint(mistral) == "https://api.mistral.ai/v1/chat/completions", "Mistral endpoint URL");
      Settings google; google.provider = "google"; google.url = find_provider_preset("google")->url;
      google.port = find_provider_preset("google")->port; google.authenticate = true; google.token = "gemini-key";
      require(endpoint(google) == "https://generativelanguage.googleapis.com/v1beta/openai/chat/completions", "Google AI endpoint URL");
      Settings vertex; vertex.provider = "vertex"; vertex.url = find_provider_preset("vertex")->url;
      vertex.port = find_provider_preset("vertex")->port; vertex.authenticate = true; vertex.token = "vertex-token";
      require(endpoint(vertex).ends_with("/endpoints/openapi/chat/completions"), "Vertex AI endpoint URL");
      Settings custom; custom.provider = "custom"; custom.url = "http://127.0.0.1/v1"; custom.port = 9000;
      save_settings(root / "config/custom.json", custom);
      require(load_settings(root / "config/custom.json").provider == "custom", "Custom provider roundtrip");
      Settings bad_provider = custom; bad_provider.provider = "unknown";
      rejects([&] { save_settings(root / "config/bad-provider.json", bad_provider); });
    }
    const auto profile_bytes = midnight::read_private_state(profile_path, 16 * 1024 * 1024);
    auto invalid = profiles; invalid.selected = "missing";
    rejects([&] { save_server_profiles(profile_path, invalid); });
    invalid = profiles; invalid.servers[1].id = invalid.servers[0].id;
    rejects([&] { save_server_profiles(profile_path, invalid); });
    invalid = profiles; invalid.servers[1].name = invalid.servers[0].name;
    rejects([&] { save_server_profiles(profile_path, invalid); });
    invalid = profiles; invalid.servers[1].name = "\n";
    rejects([&] { save_server_profiles(profile_path, invalid); });
    invalid = profiles; invalid.servers.clear();
    rejects([&] { save_server_profiles(profile_path, invalid); });
    invalid = profiles;
    while (invalid.servers.size() <= max_servers)
      invalid.servers.push_back(new_server_profile("Server " + std::to_string(invalid.servers.size())));
    rejects([&] { save_server_profiles(profile_path, invalid); });
    require(midnight::read_private_state(profile_path, 16 * 1024 * 1024) == profile_bytes,
        "Invalid profile save overwrote the previous settings");
    require(stat(profile_path.c_str(), &st) == 0 && (st.st_mode & 0777) == 0600, "Profile permissions");
    // The final reply at the boundary must remain readable. A further pending
    // turn must be rejected before either storage or generation changes it.
    Thread boundary; boundary.id = t.id;
    for (std::size_t i = 0; i < max_thread_messages - 1; ++i)
      boundary.messages.push_back({i % 2 ? "assistant" : "user", "x"});
    boundary.compacted = max_thread_messages - 2;
    boundary.summary = "Earlier conversation.";
    boundary = complete(s, std::move(boundary), cancel);
    require(boundary.messages.size() == max_thread_messages, "Final allowed reply was rejected");
    boundary.prepare_replacement("Regenerate at limit");
    boundary = complete(s, std::move(boundary), cancel);
    require(boundary.messages.size() == max_thread_messages && boundary.versions.size() == 1,
        "Regeneration should reuse the last turn at the message limit");
    const auto boundary_path = root / "data/boundary.json";
    save_threads(boundary_path, {boundary});
    require(load_threads(boundary_path)[0].messages.size() == max_thread_messages, "Boundary history cannot reload");
    const auto saved_boundary = midnight::read_private_state(boundary_path, 16 * 1024 * 1024);
    require(saved_boundary && saved_boundary->has_value(), "Read boundary snapshot");
    boundary.messages.push_back({"user", "Another turn"});
    rejects([&] { save_threads(boundary_path, {boundary}); });
    const auto unchanged = midnight::read_private_state(boundary_path, 16 * 1024 * 1024);
    require(unchanged && *unchanged == *saved_boundary, "Rejected save overwrote valid history");
    rejects([&] { complete(s, boundary, cancel); });
    s.authenticate = true; s.token = "fixture-secret";
    require(!models(s, cancel).empty(), "Authenticated discovery");
    t.messages.push_back({"user", "Say hello"}); t = complete(s, t, cancel);
    s.token = "bad\r\nheader"; rejects([&] { models(s, cancel); });
    s.authenticate = false; s.token.clear();
    if (const char* https_port = std::getenv("MIDNIGHT_TEST_HTTPS_PORT")) {
      const char* https_ca = std::getenv("MIDNIGHT_TEST_HTTPS_CA");
      require(https_ca && *https_ca, "MIDNIGHT_TEST_HTTPS_CA missing");
      Settings tls = s;
      tls.url = "https://127.0.0.1/v1";
      tls.port = std::stoi(https_port);
      tls.authenticate = true;
      tls.token = "fixture-secret";
      rejects([&] { models(tls, cancel); });
      tls.tls_ca_file = (root / "missing-ca.pem").string();
      rejects([&] { models(tls, cancel); });
      tls.tls_ca_file = "bad\npath.pem";
      rejects([&] { models(tls, cancel); });
      tls.tls_ca_file = https_ca;
      require(!models(tls, cancel).empty(), "HTTPS with custom CA failed");
      Thread tls_thread; tls_thread.messages.push_back({"user", "Hello over TLS CA"});
      tls_thread = complete(tls, std::move(tls_thread), cancel);
      require(tls_thread.messages.size() == 2 && tls_thread.messages.back().role == "assistant", "HTTPS completion with custom CA failed");
      tls.tls_ca_file.clear();
      tls.ignore_tls_errors = true;
      require(!models(tls, cancel).empty(), "HTTPS with ignore_tls_errors failed");
      tls_thread.messages.push_back({"user", "Hello over ignored TLS"});
      tls_thread = complete(tls, std::move(tls_thread), cancel);
      require(tls_thread.messages.size() == 4 && tls_thread.messages.back().role == "assistant", "HTTPS completion with ignore_tls_errors failed");
    }
    for (const auto* path : {"/unauthorized", "/malformed", "/oversized", "/redirect", "/wrong-shape"}) {
      s.url = std::string(argv[1]) + path;
      rejects([&] { models(s, cancel); });
    }
    s.url = argv[1];
    t.messages.push_back({"user", std::string(8192, 'x')});
    rejects([&] { complete(s, t, cancel); });
    g_cancellable_cancel(cancel); rejects([&] { models(s, cancel); });
    g_cancellable_reset(cancel);
    s.url = std::string(argv[1]) + "/slow";
    std::thread stopper([&] { std::this_thread::sleep_for(std::chrono::milliseconds(100)); g_cancellable_cancel(cancel); });
    rejects([&] { models(s, cancel); }); stopper.join();
    // Oversized fields are clamped on save so the history always reloads.
    Thread clamped; clamped.id = t.id; clamped.title = std::string(300, 't'); clamped.summary = std::string(max_summary_bytes + 1, 's');
    clamped.messages.push_back({"user", "run a tool"});
    Message reply{"assistant", std::string(max_message_bytes + 10, 'a')};
    reply.tools.push_back({"call_1", "file_search", R"({"query":"x"})", std::string(20000, 'r') + "é"});
    clamped.messages.push_back(std::move(reply));
    save_threads(root / "data/clamped.json", {clamped});
    const auto reloaded = load_threads(root / "data/clamped.json");
    require(reloaded.size() == 1 && reloaded[0].title.size() <= max_title_bytes && reloaded[0].summary.size() <= max_summary_bytes &&
        reloaded[0].messages[1].text.size() <= max_message_bytes, "Clamped fields did not reload");
    const auto& saved_result = reloaded[0].messages[1].tools[0].result;
    require(saved_result.size() <= max_tool_result_bytes && saved_result.ends_with("[Tool output truncated for storage.]") &&
        g_utf8_validate(saved_result.c_str(), -1, nullptr), "Tool result clamp");
    Settings plain; plain.authenticate = true; plain.token = "secret";
    for (const auto* url : {"http://localhost/v1", "http://LOCALHOST:11434/v1", "http://127.0.0.1/v1", "http://[::1]/v1", "http://app.localhost/v1", "https://example.com/v1"}) {
      plain.url = url; require(!cleartext_credentials(plain), "Loopback or TLS endpoint flagged as cleartext");
    }
    for (const auto* url : {"http://example.com/v1", "http://192.168.1.5:8080/v1", "http://[fd00::1]/v1"}) {
      plain.url = url; require(cleartext_credentials(plain), "Remote HTTP endpoint with token not flagged");
    }
    plain.authenticate = false; require(!cleartext_credentials(plain), "Token off still flagged");
    require(midnight::write_private_state(root / "data/bad.json", "{broken").has_value(), "Write malformed fixture");
    rejects([&] { load_threads(root / "data/bad.json"); });
    chmod((root / "config/settings.json").c_str(), 0644);
    rejects([&] { load_settings(root / "config/settings.json"); });
    g_object_unref(cancel);
    std::cout << "PASS: discovery, authentication, context, compaction, storage, malformed/oversized responses, redirects and cancellation\n";
  } catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
