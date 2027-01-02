// Copyright (c) 2026 Lucas Holt
// SPDX-License-Identifier: BSD-2-Clause
// Exercise the real GTK conversation actions with a local streaming fixture.
#define main midnight_chat_application_main
#include "../src/chat.cpp"
#undef main
#include <cairo-pdf.h>
#include <cstring>
#include <iostream>
#include <fstream>
#include <sys/stat.h>

namespace {
void require(bool condition, const char* message) {
  if (!condition) throw std::runtime_error(message);
}
GtkWidget* control(GtkWidget*, const char*);
void click(Chat& chat, const char* name) {
  auto* button = control(chat.transcript, name);
  if (!button || !gtk_widget_is_sensitive(button)) throw std::runtime_error(std::string("Missing button ") + name);
  gtk_button_clicked(GTK_BUTTON(button));
}
void check_markdown(Chat& chat) {
  const std::string raw =
      "# 計画\n\n**Bold** and *italic*, ~~obsolete~~ and `inline`.\n\n"
      "> Quote\n\n1. First\n2. Second\n   - Nested\n\n---\n\n"
      "```sh\n  echo '<b>**literal**</b>'  \n\techo 海\n```\n\n"
      "| Item | Qty |\n| --- | ---: |\n| 海 | 1 |\n\n"
      "[Docs](https://example.org/help) [Unsafe](file:///tmp/test) "
      "![Alt](https://example.org/pixel.png) <b>literal</b>";
  auto& messages = chat.current()->messages;
  messages = {{"user", "**literal user**"}, {"assistant", raw,
      {{"fixture", "test", "{}", "**literal tool**"}}}};
  chat.render();
  const auto text = contents(chat.transcript);
  require(text.contains("**literal user**") && text.contains("**literal tool**") &&
      text.contains("Bold and italic, obsolete and inline.") && text.contains("▎ Quote") &&
      text.contains("2. Second\n    • Nested") && text.contains("海   │ 1") &&
      text.contains("Docs (https://example.org/help)") && text.contains("[Image: Alt]") &&
      !text.contains("pixel.png") && text.contains("<b>literal</b>"), "Markdown rendering failed");
  auto* buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(chat.transcript));
  const auto offset = [&](const char* value) {
    GtkTextIter first, last;
    gtk_text_buffer_get_bounds(buffer, &first, &last);
    auto* slice = gtk_text_buffer_get_slice(buffer, &first, &last, TRUE);
    const std::string text(slice); // Include GTK child anchors in character offsets.
    g_free(slice);
    const auto pos = text.find(value);
    require(pos != std::string::npos, "Missing transcript text");
    return static_cast<int>(g_utf8_strlen(text.data(), pos));
  };
  const auto styled = [&](const char* value, const char* name) {
    GtkTextIter iter;
    gtk_text_buffer_get_iter_at_offset(buffer, &iter, offset(value));
    return gtk_text_iter_has_tag(&iter, gtk_text_tag_table_lookup(gtk_text_buffer_get_tag_table(buffer), name));
  };
  require(styled("計画", "h1") && styled("Bold", "strong") && styled("italic", "emphasis") &&
      styled("obsolete", "strike") && styled("inline", "inline-code") && styled("echo", "code") &&
      styled("echo", "syntax-keyword") && styled("<b>**literal", "syntax-string") &&
      styled("Item", "table") && styled("**literal tool**", "tool"), "Missing GTK text tags");
  require(chat.display.link(offset("Docs")) == "https://example.org/help" &&
      chat.display.link(offset("Unsafe")).empty(), "Invalid link action");
  const auto syntax = format_reply("~~~python\n# comment\nif x == 42:\n    print('海')\n~~~");
  for (const std::string_view style : {"syntax-keyword", "syntax-comment", "syntax-number", "syntax-string"})
    require(std::any_of(syntax.spans.begin(), syntax.spans.end(), [&](const auto& span) {
      return span.style == style;
    }), "Missing syntax token");
  const auto unknown = format_reply("~~~unknown\nif x == 42\n~~~");
  require(unknown.spans.size() == 1 && unknown.text == "if x == 42", "Unexpected highlighting for unknown language");
  const auto strike = format_reply(R"(海 \~\~literal\~\~ &amp; ~~active~~ \\~~even~~ \~~single\~~)");
  require(strike.text == R"(海 ~~literal~~ & active \even ~~single~~)" && strike.spans.size() == 2,
      "Escaped tildes confused with active delimiters");
  for (auto url : {"javascript:alert(1)", "data:text/html,test", "https://u@example.org/", "http:///bad", "HtTpS://u@example.org/", "FiLe:///tmp/test"}) {
    auto reply = format_reply(std::string("[Label](") + url + ")");
    for (const auto& span : reply.spans) require(span.destination.empty(), "Unsafe link enabled");
  }
  // Simulate releasing the mouse over the visible link. Decline the dialog
  // without opening a browser or contacting a remote server.
  auto* view = GTK_TEXT_VIEW(chat.transcript);
  while (g_main_context_iteration(nullptr, FALSE)) {}
  GtkTextIter link;
  gtk_text_buffer_get_iter_at_offset(buffer, &link, offset("Docs"));
  GdkRectangle rect;
  gtk_text_view_get_iter_location(view, &link, &rect);
  int x, y;
  gtk_text_view_buffer_to_window_coords(view, GTK_TEXT_WINDOW_TEXT, rect.x, rect.y, &x, &y);
  auto* release = gdk_event_new(GDK_BUTTON_RELEASE);
  release->button.window = GDK_WINDOW(g_object_ref(gtk_text_view_get_window(view, GTK_TEXT_WINDOW_TEXT)));
  release->button.button = 1;
  release->button.x = x + rect.width / 2;
  release->button.y = y + rect.height / 2;
  bool prompted = false;
  auto source = g_idle_add(+[](gpointer p) -> gboolean {
    auto* windows = gtk_window_list_toplevels();
    for (auto* item = windows; item; item = item->next) {
      if (!GTK_IS_DIALOG(item->data)) continue;
      *static_cast<bool*>(p) = !g_strcmp0(gtk_window_get_title(GTK_WINDOW(item->data)), "Open link in browser?");
      gtk_dialog_response(GTK_DIALOG(item->data), GTK_RESPONSE_CANCEL);
    }
    g_list_free(windows);
    return G_SOURCE_REMOVE;
  }, &prompted);
  g_signal_emit_by_name(view, "event-after", release);
  gdk_event_free(release);
  if (g_main_context_find_source_by_id(nullptr, source)) g_source_remove(source);
  require(prompted, "Link click did not request confirmation");
  auto* popup = gtk_menu_new();
  g_object_ref_sink(popup);
  chat.popup_offset = offset("echo");
  g_signal_emit_by_name(chat.transcript, "populate-popup", popup);
  auto* items = gtk_container_get_children(GTK_CONTAINER(popup));
  int checked = 0;
  for (auto* item = items; item; item = item->next) {
    auto* menu_item = GTK_MENU_ITEM(item->data);
    const auto* label = gtk_menu_item_get_label(menu_item);
    if (!label) continue;
    const bool code = !std::strcmp(label, "Copy code");
    if (!code && std::strcmp(label, "Copy Markdown")) continue;
    gtk_menu_item_activate(menu_item);
    auto* value = gtk_clipboard_wait_for_text(gtk_clipboard_get(GDK_SELECTION_CLIPBOARD));
    require(value && std::string(value) == (code ? "  echo '<b>**literal**</b>'  \n\techo 海" : raw), "Incorrect copied text");
    g_free(value);
    ++checked;
  }
  g_list_free(items);
  gtk_widget_destroy(popup);
  g_object_unref(popup);
  require(checked == 2, "Missing Markdown copy actions");
  require(control(chat.transcript, "sh"), "Missing code language");
  click(chat, "Copy response");
  auto* whole = gtk_clipboard_wait_for_text(gtk_clipboard_get(GDK_SELECTION_CLIPBOARD));
  require(whole && std::string(whole) == format_reply(raw).text, "Incomplete copied response");
  g_free(whole);
  const auto md = export_transcript(*chat.current(), true);
  const auto plain = export_transcript(*chat.current(), false);
  require(md.contains(raw) && plain.contains(format_reply(raw).text) && !plain.contains("literal tool") &&
      !md.contains("literal tool") && !plain.contains("Copy code"), "Incorrect conversation export");
  chat.show_find();
  gtk_entry_set_text(GTK_ENTRY(chat.find_entry), "ECHO");
  chat.find_text(false, true);
  GtkTextIter a, b;
  require(gtk_text_buffer_get_selection_bounds(buffer, &a, &b) && gtk_text_iter_get_offset(&a) == offset("echo"),
      "Case-insensitive find missed code");
  const auto first_match = gtk_text_iter_get_offset(&a);
  chat.find_text(false);
  require(gtk_text_buffer_get_selection_bounds(buffer, &a, &b) && gtk_text_iter_get_offset(&a) > first_match,
      "Next match not selected");
  chat.find_text(true);
  require(gtk_text_buffer_get_selection_bounds(buffer, &a, &b) && gtk_text_iter_get_offset(&a) == first_match,
      "Previous match not selected");
  gtk_entry_set_text(GTK_ENTRY(chat.find_entry), "missing string");
  chat.find_text(false, true);
  require(!gtk_text_buffer_get_has_selection(buffer), "Kept stale search selection");
  gtk_widget_hide(chat.find_bar);
  click(chat, "Copy code");
  auto* copied = gtk_clipboard_wait_for_text(gtk_clipboard_get(GDK_SELECTION_CLIPBOARD));
  require(copied && std::string(copied) == "  echo '<b>**literal**</b>'  \n\techo 海" &&
      control(chat.transcript, "Copied ✓"), "Copy button failed");
  g_free(copied);
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(chat.markdown), FALSE);
  require(!control(chat.transcript, "Copy code"), "Copy button in plain mode");
  require(contents(chat.transcript).contains(raw) && chat.display.link(offset("Docs")).empty(), "Plain text failed");
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(chat.markdown), TRUE);
  require(messages.back().text == raw && contents(chat.transcript) == text, "Rendering changed source");
  for (const auto& large : {std::string(65537, '*'), std::string(60, '>') + " **deep**", std::string(5000, '\n')})
    require(format_reply(large).text == large, "Markdown fallback lost source");
  messages.clear();
  chat.render();
  chat.display.update_preview("**Hello** ", "**Hello** ");
  chat.display.update_preview("**Hello** world", "world");
  require(contents(chat.transcript).ends_with("Hello world"), "Lost space between streamed fragments");
  chat.display.clear_preview();

  // Split immediately before the close parenthesis. The second fragment
  // contains no punctuation from the original formatting trigger list.
  messages.push_back({"assistant", "[Keep](HTTP://example.org/keep)"});
  chat.render();
  const int history_link = contents(chat.transcript).find("Keep");
  const int preview_link = gtk_text_buffer_get_char_count(buffer) + 10; // Assistant plus newline
  const std::string open = "[Read](HtTpS://example.org/help";
  chat.display.update_preview(open, open);
  chat.display.update_preview(open + ")", ")");
  g_usleep(210000);
  chat.display.update_preview(open + ")", {});
  require(contents(chat.transcript).ends_with("Read (HtTpS://example.org/help)") &&
      chat.display.link(preview_link) == "HtTpS://example.org/help", "Split preview link inactive");
  // A subsequent reference definition can change an earlier range.
  chat.display.clear_preview();
  chat.display.update_preview("[a][ref] [b](https://example.org/b)", "[a][ref] [b](https://example.org/b)");
  const int old_link = preview_link + 9;
  require(chat.display.link(old_link) == "https://example.org/b", "Missing provisional action");
  const std::string definition = "\n\n[ref]: https://example.org/a";
  g_usleep(210000);
  chat.display.update_preview("[a][ref] [b](https://example.org/b)" + definition, definition);
  require(chat.display.link(old_link) == "https://example.org/a", "Stale preview link after reformat");
  chat.display.clear_preview();
  require(chat.display.link(old_link).empty() && chat.display.link(history_link) == "HTTP://example.org/keep",
      "Cancelling preview retained stale actions or lost history actions");

  messages = {{"user", "First"}, {"assistant", "Old"}};
  auto* thread = chat.current();
  thread->prepare_replacement("Revised");
  messages.push_back({"assistant", "New"});
  for (int i = 0; i < 65; ++i) {
    messages.push_back({"user", "More"});
    messages.push_back({"assistant", "More"});
  }
  chat.render();
  require(chat.display.version_at(offset("View versions")) == 1, "Older alternatives inaccessible");
  thread->versions.clear();
  messages.clear();
  std::string dense;
  for (int i = 0; i < 1700; ++i) dense += "**x** ";
  for (int i = 0; i < 5; ++i) messages.push_back({"assistant", dense});
  int applied = 0;
  const auto handler = g_signal_connect(buffer, "apply-tag", G_CALLBACK(+[](
      GtkTextBuffer*, GtkTextTag*, GtkTextIter*, GtkTextIter*, gpointer data) {
    ++*static_cast<int*>(data);
  }), &applied);
  chat.render();
  g_signal_handler_disconnect(buffer, handler);
  require(applied == 8192, "History formatting exceeded or missed the aggregate span limit");
  messages.clear();
  chat.render();
}
void edit(Chat& chat, const std::string& text) {
  gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(chat.input)), text.c_str(), text.size());
}
void answer(int response = GTK_RESPONSE_OK) {
  g_idle_add(+[](gpointer data) -> gboolean {
    auto* windows = gtk_window_list_toplevels();
    bool answered = false;
    for (auto* item = windows; item; item = item->next) {
      auto* widget = GTK_WIDGET(item->data);
      if (GTK_IS_DIALOG(widget) && gtk_widget_get_visible(widget)) {
        gtk_dialog_response(GTK_DIALOG(widget), GPOINTER_TO_INT(data));
        answered = true;
      }
    }
    g_list_free(windows);
    return answered ? G_SOURCE_REMOVE : G_SOURCE_CONTINUE;
  }, GINT_TO_POINTER(response));
}
GtkWidget* control(GtkWidget* widget, const char* name) {
  if ((GTK_IS_COMBO_BOX(widget) || GTK_IS_ENTRY(widget) || GTK_IS_BUTTON(widget) || GTK_IS_TEXT_VIEW(widget) || GTK_IS_LABEL(widget)) &&
      !g_strcmp0(atk_object_get_name(gtk_widget_get_accessible(widget)), name))
    return widget;
  if (!GTK_IS_CONTAINER(widget)) return nullptr;
  auto* children = gtk_container_get_children(GTK_CONTAINER(widget));
  GtkWidget* result = nullptr;
  for (auto* item = children; item && !result; item = item->next) result = control(GTK_WIDGET(item->data), name);
  g_list_free(children);
  return result;
}
void save_brave_key(Chat& chat, const char* key) {
  struct Edit { const char* key; bool submitted{}, failed{}; } edit{key};
  const auto source = g_idle_add(+[](gpointer data) -> gboolean {
    auto& edit = *static_cast<Edit*>(data);
    auto* windows = gtk_window_list_toplevels();
    for (auto* item = windows; item; item = item->next) {
      auto* w = GTK_WIDGET(item->data);
      if (!GTK_IS_DIALOG(w) || !gtk_widget_get_visible(w)) continue;
      if (GTK_IS_MESSAGE_DIALOG(w)) {
        edit.failed = true;
        gtk_dialog_response(GTK_DIALOG(w), GTK_RESPONSE_CLOSE);
      } else if (edit.failed) {
        gtk_dialog_response(GTK_DIALOG(w), GTK_RESPONSE_CANCEL);
      } else if (!edit.submitted) {
        auto* field = control(w, "Brave API key");
        if (!field || *gtk_entry_get_text(GTK_ENTRY(field))) {
          edit.failed = true;
          break;
        }
        if (edit.key) gtk_entry_set_text(GTK_ENTRY(field), edit.key);
        else {
          auto* remove = control(w, "Remove saved key");
          if (!remove || !gtk_widget_get_visible(remove)) { edit.failed = true; break; }
          gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(remove), TRUE);
        }
        edit.submitted = true;
        gtk_dialog_response(GTK_DIALOG(w), GTK_RESPONSE_OK);
      } else continue;
      break;
    }
    g_list_free(windows);
    return G_SOURCE_CONTINUE;
  }, &edit);
  chat.configure();
  g_source_remove(source);
  require(edit.submitted && !edit.failed, "Brave key save failed");
}
void remove(Chat& chat, int response = GTK_RESPONSE_OK) {
  answer(response);
  chat.delete_thread();
}
}
int main(int argc, char** argv) {
  try {
    gtk_init(&argc, &argv);
    require(argc == 3, "Run through tests/chat_lifecycle_test.py with isolated settings and a local server");
    auto* secret = gtk_entry_new();
    g_object_ref_sink(secret);
    setup_secret(secret, true);
    require(!gtk_entry_get_visibility(GTK_ENTRY(secret)) &&
        !*gtk_entry_get_text(GTK_ENTRY(secret)) && edited_secret(secret, "saved", "Bearer token") == "saved",
        "Saved credential appeared in the editable buffer or was lost");
    for (const auto* mask : {"********", "••••••", "●●●●●●", " \t", "key\nnext", "key\u200bpart", "clé"}) {
      gtk_entry_set_text(GTK_ENTRY(secret), mask);
      bool rejected = false;
      try { (void)edited_secret(secret, "saved", "Bearer token"); }
      catch (const std::runtime_error&) { rejected = true; }
      require(rejected, "Accepted an invalid credential");
    }
    gtk_entry_set_text(GTK_ENTRY(secret), "replacement");
    require(edited_secret(secret, "saved", "Bearer token") == "replacement", "Credential replacement failed");
    g_object_unref(secret);
    Chat chat;
    chat.app = gtk_application_new("org.midnightbsd.ChatLifecycleTest", G_APPLICATION_NON_UNIQUE);
    require(g_application_register(G_APPLICATION(chat.app), nullptr, nullptr), "Application registration failed");
    chat.build();
    check_markdown(chat);
    {
      Job job;
      job.settings = chat.settings;
      ToolUse review{"edit", "apply_patch", "{}", "Path: example.txt", "@@ line 1 @@\n- old\n+ new\n"};
      auto* cancel = g_cancellable_new();
      require(g_main_context_acquire(nullptr), "Missing main context");
      answer(GTK_RESPONSE_CANCEL);
      require(!chat.confirm_tool(job, cancel, review, false), "Declined patch approved");
      answer();
      require(chat.confirm_tool(job, cancel, review, false), "Approved patch declined");
      g_main_context_release(nullptr);
      g_object_unref(cancel);
    }
    const auto conversation = chat.selected;
    chat.new_thread(true);
    require(chat.current()->temporary, "Missing temporary mode");
    chat.current()->messages.push_back({"user", "Private test message"});
    chat.current()->title = "Private title";
    chat.current()->summary = "Private summary";
    require(chat.persist(), "Cannot save other threads");
    auto saved = load_threads(chat.history_path);
    require(saved.size() == 1 && saved.front().id == conversation, "Temporary chat persisted");
    answer(GTK_RESPONSE_CANCEL);
    require(!chat.approve_send(*chat.current(), true), "Declined manual compaction allowed");
    answer(GTK_RESPONSE_ACCEPT);
    require(chat.approve_send(*chat.current(), false), "Approval failed");
    require(chat.approve_send(*chat.current(), true), "Approval not remembered");
    chat.settings.ignore_tls_errors = true; chat.sensitivity();
    require(gtk_widget_get_visible(chat.tls_warning), "TLS warning absent");
    answer(GTK_RESPONSE_CANCEL);
    require(!chat.approve_send(*chat.current(), false), "Approval reused after TLS change");
    chat.settings.ignore_tls_errors = false; chat.sensitivity();
    require(!gtk_widget_get_visible(chat.tls_warning), "TLS warning remained");
    ContextInfo usage;
    usage.requests = usage.summaries = 2;
    usage.input_tokens = 110; usage.output_tokens = 10; usage.summary_tokens = 120;
    usage.priced = true; usage.cost_usd = 0.002;
    record_model_stats(chat.model_stats, "test-model", usage, false);
    chat.show_stats();
    const std::string report = gtk_label_get_text(GTK_LABEL(chat.stats_summary));
    require(report.find("2 requests, 120 tokens") != std::string::npos &&
        report.find("$0.002000") != std::string::npos, "Stats missing summary cost");
    gtk_widget_destroy(chat.stats_window);
    remove(chat);
    require(chat.selected == conversation, "Deleting temporary chat lost selection");
    edit(chat, "Unsent server-switch draft");
    auto* model_entry = GTK_ENTRY(gtk_bin_get_child(GTK_BIN(chat.model)));
    gtk_entry_set_text(model_entry, "first-model");
    const auto first_server = chat.profiles.selected;
    auto second = new_server_profile("Second server");
    second.settings.model = "second-model";
    second.settings.provider = "litellm";
    second.settings.url = "https://localhost/v1";
    second.settings.port = 4000;
    second.settings.authenticate = true; second.settings.token = "second-secret";
    const auto second_id = second.id;
    auto updated = chat.edited_profiles(); updated.selected = second_id; updated.servers.push_back(second);
    chat.commit_profiles(std::move(updated));
    save_brave_key(chat, "dummy-first-key");
    save_brave_key(chat, "\u200b \tbrave-key_123==\u00a0\r\n");
    save_brave_key(chat, "");
    const auto persisted = load_server_profiles(chat.settings_path);
    require(persisted.servers.at(1).settings.search_token == "brave-key_123==" &&
        persisted.servers.at(1).settings.token == "second-secret" &&
        persisted.servers.front().settings.search_token.empty(), "Search key corrupted or copied across profiles");
    for (const std::string provider : {"brave", "searxng"}) {
      chat.settings.search_provider = provider;
      chat.settings.search_url = "http://localhost:8080/search";
      chat.settings.search_token = "saved-key";
      chat.settings.web_search = true;
      save_brave_key(chat, nullptr);
      const auto settings = load_server_profiles(chat.settings_path).servers.at(1).settings;
      require(settings.search_token.empty() && settings.web_search == (provider == "searxng") &&
          settings.token == "second-secret", "Removing Brave key changed the wrong settings");
    }
    gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(chat.model), "second-only-model");
    chat.switch_server(first_server);
    require(chat.selected == conversation && contents(chat.input) == "Unsent server-switch draft" &&
        chat.threads.size() == 1 && chat.settings.model == "first-model" && !chat.settings.authenticate &&
        chat.settings.token.empty(), "Switching server lost the current conversation/draft or mixed credentials");
    require(gtk_tree_model_iter_n_children(gtk_combo_box_get_model(GTK_COMBO_BOX(chat.model)), nullptr) == 0,
        "Switching server retained another server's model list");
    require(load_server_profiles(chat.settings_path).selected == first_server,
        "Server selection was not persisted");
    const auto saved_settings_path = chat.settings_path;
    chat.settings_path = saved_settings_path.parent_path() / "blocked";
    std::filesystem::create_directory(chat.settings_path);
    gtk_entry_set_text(model_entry, "unsaved-first-model");
    chat.switch_server(second_id);
    require(chat.profiles.selected == first_server &&
        std::string(gtk_combo_box_get_active_id(GTK_COMBO_BOX(chat.server))) == first_server &&
        std::string(gtk_entry_get_text(model_entry)) == "unsaved-first-model",
        "Failed server switch lost the selected server or typed model");
    chat.settings_path = saved_settings_path;
    chat.cancellable = g_cancellable_new(); chat.sensitivity();
    gtk_combo_box_set_active_id(GTK_COMBO_BOX(chat.server), second_id.c_str());
    require(chat.profiles.selected == first_server && !gtk_widget_get_sensitive(chat.server) &&
        std::string(gtk_combo_box_get_active_id(GTK_COMBO_BOX(chat.server))) == first_server,
        "A busy request allowed server switching");
    g_clear_object(&chat.cancellable); chat.sensitivity();
    chat.switch_server(second_id);
    require(chat.settings.model == "second-model" && chat.settings.token == "second-secret",
        "Switching server failed to restore its model and credentials");
    answer(GTK_RESPONSE_CANCEL); chat.delete_server();
    require(chat.profiles.servers.size() == 2, "Cancelled server removal changed profiles");
    answer(); chat.delete_server();
    require(chat.profiles.servers.size() == 1 && chat.settings.model == "unsaved-first-model" &&
        chat.selected == conversation && contents(chat.input) == "Unsent server-switch draft" &&
        !gtk_widget_get_sensitive(chat.remove_server), "Removing a server lost the conversation, model or draft");
    chat.delete_server();
    require(chat.profiles.servers.size() == 1, "Removed the final server");
    const auto kept = chat.selected;
    const std::string kept_draft = "Keep this draft";
    const std::string large_draft(256 * 1024, 'D');
    edit(chat, kept_draft);
    chat.new_thread();
    const auto deleted = chat.selected;
    edit(chat, large_draft);
    chat.select(kept);
    chat.select(deleted);
    remove(chat, GTK_RESPONSE_CANCEL);
    require(chat.threads.size() == 2 && contents(chat.input) == large_draft,
        "Cancelled deletion lost a conversation or draft");
    remove(chat);
    require(chat.threads.size() == 1 && !chat.drafts.contains(deleted), "Deleted draft remains cached");
    require(chat.selected == kept && contents(chat.input) == kept_draft, "Deletion lost another conversation's draft");

    // A directory at the destination reliably forces an atomic save to fail,
    // including when the test runs as root. Preserve selection and draft.
    const auto original_path = chat.history_path;
    chat.history_path = original_path.parent_path() / "blocked";
    std::filesystem::create_directory(chat.history_path);
    remove(chat);
    require(chat.threads.size() == 1 && chat.selected == kept && contents(chat.input) == kept_draft,
        "Failed deletion lost the selected conversation or input");
    for (int i = 0; i < 5; ++i) chat.new_thread();
    require(chat.threads.size() == 1 && chat.selected == kept && chat.drafts.size() <= 1,
        "Failed creation retained orphan drafts");
    chat.history_path = original_path;

    // Deleted drafts must not accumulate even while another conversation lives.
    for (int i = 0; i < 100; ++i) {
      chat.new_thread();
      const auto id = chat.selected;
      edit(chat, large_draft);
      chat.select(kept);
      chat.select(id);
      remove(chat);
      require(chat.threads.size() == 1 && !chat.drafts.contains(id) && chat.drafts.size() <= 1,
          "Repeated deletion retained drafts for removed conversations");
      require(contents(chat.input) == kept_draft, "Repeated deletion changed a surviving draft");
    }
    remove(chat);
    require(chat.threads.empty() && chat.selected.empty() && chat.drafts.empty() && contents(chat.input).empty(),
        "Deleting the final conversation left draft state behind");
    chat.new_thread();
    const auto pending = chat.selected;
    chat.settings.url = "http://127.0.0.1/v1";
    chat.settings.port = std::stoi(argv[1]);
    gtk_entry_set_text(model_entry, "fixture");
    edit(chat, "Streaming check");
    answer(GTK_RESPONSE_ACCEPT);
    chat.start(false);
    const auto wait_for = [](auto ready) {
      const auto deadline = g_get_monotonic_time() + 5 * G_TIME_SPAN_SECOND;
      while (!ready() && g_get_monotonic_time() < deadline) {
        g_main_context_iteration(nullptr, FALSE);
        g_usleep(1000);
      }
      require(ready(), "Timed out waiting for stream");
    };
    auto preview_visible = [&] { return contents(chat.transcript).ends_with("Partial reply"); };
    wait_for(preview_visible);
    chat.new_thread(true);
    require(!preview_visible(), "Preview leaked across conversations");
    chat.select(pending); chat.render();
    require(preview_visible() && load_threads(chat.history_path).front().messages.size() == 1,
        "Preview lost on switch or written to disk");
    gtk_button_clicked(GTK_BUTTON(chat.stop));
    wait_for([&] { return !chat.cancellable; });
    require(!preview_visible() && chat.current()->messages.size() == 1 &&
        chat.model_stats.at("fixture").estimated && !chat.model_stats.at("fixture").replies,
        "Failed to discard partial reply or account for cancelled generation");
    edit(chat, "Keep this draft");
    click(chat, "Retry");
    wait_for(preview_visible);
    std::ofstream(argv[2]).put('1');
    wait_for([&] { return !chat.cancellable; });
    require(contents(chat.transcript).ends_with("\nPartial reply completed\n\n") &&
        load_threads(chat.history_path).front().messages.back().text == "**Partial reply** completed" &&
        chat.model_stats.at("fixture").first_token_samples == 1, "Stream completion or timing failed");
    auto finish = [&] { wait_for([&] { return !chat.cancellable; }); };
    click(chat, "Regenerate");
    finish();
    require(chat.current()->versions.empty() && chat.current()->messages.back().text == "**Partial reply** completed",
        "Failed regeneration replaced the answer");
    click(chat, "Retry");
    finish();
    require(chat.current()->messages.back().text == "Version two", "Retry failed");
    click(chat, "Previous version");
    require(load_threads(chat.history_path).front().messages.back().text == "**Partial reply** completed",
        "Version selection did not persist");
    click(chat, "Next version");
    chat.start(false, false, "Edited question");
    finish();
    require(chat.current()->messages.front().text == "Streaming check" &&
        chat.current()->messages.back().text == "Version two" &&
        chat.current()->retry_prompt == "Edited question", "Failed edit changed the selected turn");
    g_idle_add(+[](gpointer) -> gboolean {
      auto* windows = gtk_window_list_toplevels();
      for (auto* item = windows; item; item = item->next) {
        if (!GTK_IS_DIALOG(item->data)) continue;
        if (auto* editor = control(GTK_WIDGET(item->data), "Edit question")) {
          gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(editor)), "Edited question", -1);
          gtk_dialog_response(GTK_DIALOG(item->data), GTK_RESPONSE_OK);
        }
      }
      g_list_free(windows);
      return G_SOURCE_REMOVE;
    }, nullptr);
    click(chat, "Retry edit…");
    finish();
    auto reloaded = load_threads(chat.history_path).front();
    require(reloaded.title == "Edited question" && reloaded.messages.front().timestamp > 0 &&
        reloaded.messages.back().timestamp > 0, "Title or timestamps missing");
    require(reloaded.messages.front().text == "Edited question" && reloaded.messages.back().text == "Edited reply" &&
        reloaded.versions.at(1).selected == 2 && contents(chat.input) == "Keep this draft", "Edit or draft lost");
    click(chat, "Previous version");
    require(chat.current()->title == "Streaming check", "Wrong title after switching versions");
    chat.start(false);
    finish();
    require(chat.current()->messages.back().text == "Follow-up" && control(chat.transcript, "View versions"),
        "Wrong follow-up context or lost history");
    const auto original = chat.selected;
    chat.change_metadata(Chat::Metadata::Rename, "Saved plans");
    chat.change_metadata(Chat::Metadata::Pin);
    edit(chat, "Original draft");
    click(chat, "Branch");
    const auto branch = chat.selected;
    require(branch != original && chat.current()->messages.size() == 2 && chat.current()->versions.empty() &&
        chat.current()->approved_destination.empty() && contents(chat.input).empty(), "Branch inherited private state");
    auto* top = gtk_list_box_get_row_at_index(GTK_LIST_BOX(chat.list), 0);
    require(original == static_cast<const char*>(g_object_get_data(G_OBJECT(top), "thread")), "Pinned chat not first");
    chat.change_metadata(Chat::Metadata::Rename, "Second chat");
    gtk_entry_set_text(GTK_ENTRY(chat.search_chats), "FOLLOW-UP");
    chat.rebuild(false);
    require(chat.selected == original && contents(chat.input) == "Original draft", "Search lost a draft");
    gtk_entry_set_text(GTK_ENTRY(chat.search_chats), "");
    chat.change_metadata(Chat::Metadata::Archive);
    require(chat.selected != original, "Archive did not hide the conversation");
    gtk_entry_set_text(GTK_ENTRY(chat.search_chats), "saved PLANS");
    chat.rebuild(false);
    require(chat.selected == original && chat.current()->archived, "Search missed archived conversations");
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(chat.archived), TRUE);
    require(chat.selected == original && chat.current()->pinned, "Archive view did not preserve pin");
    const auto disk = load_threads(chat.history_path);
    require(disk.at(1).id == original && disk.at(1).archived && disk.at(1).renamed && disk.at(1).pinned,
        "Conversation metadata did not persist");
    chat.change_metadata(Chat::Metadata::Archive);
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(chat.archived), FALSE);
    require(chat.selected == original && contents(chat.input) == "Original draft", "Restore lost the draft");
    auto* file = g_file_new_for_path((chat.history_path.parent_path() / "export.md").c_str());
    chat.write_export(file, true);
    g_object_unref(file);
    const auto path = chat.history_path.parent_path() / "export.md";
    struct stat st{};
    std::ifstream in(path);
    const std::string text{std::istreambuf_iterator<char>(in), {}};
    require(stat(path.c_str(), &st) == 0 && (st.st_mode & 0777) == 0600 && text.contains("Follow-up") &&
        !text.contains("Edited reply") && !text.contains("Original draft"), "Export content or permissions wrong");
    auto prior = *chat.current();
    prior.temporary = true;
    prior.compacted = 4;
    prior.summary_start = 2;
    prior.summary = "Secret later turn";
    const auto fork = prior.branch(1);
    require(fork.temporary && fork.compacted == 2 && fork.summary.empty() && fork.messages.size() == 2,
        "Branch leaked later summary or discarded reset boundary");
    edit(chat, "draft text");
    for (int action : {0, 1, 2}) {
      g_idle_add(+[](gpointer data) -> gboolean {
        const int action = GPOINTER_TO_INT(data);
        auto* windows = gtk_window_list_toplevels();
        for (auto* item = windows; item; item = item->next) {
          auto* w = GTK_WIDGET(item->data);
          if (!GTK_IS_DIALOG(w) || !gtk_widget_get_visible(w)) continue;
          auto* picker = control(w, "Prompt templates");
          if (!picker) continue;
          if (!action) {
            gtk_entry_set_text(GTK_ENTRY(gtk_bin_get_child(GTK_BIN(picker))), "A template");
            gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(control(w, "Prompt text"))),
                "Wrap {{input}}!", -1);
          } else gtk_combo_box_set_active(GTK_COMBO_BOX(picker), 0);
          gtk_dialog_response(GTK_DIALOG(w), action == 0 ? 2 : action == 1 ? GTK_RESPONSE_OK : 1);
          break;
        }
        g_list_free(windows);
        if (action == 2) answer();
        return G_SOURCE_REMOVE;
      }, GINT_TO_POINTER(action));
      chat.prompt_dialog();
      require(chat.profiles.prompts.contains("A template") == (action != 2), "Prompt save/delete failed");
      require(contents(chat.input) == (action ? "Wrap draft text!" : "draft text"), "Prompt insertion failed");
    }
    const auto dir = chat.history_path.parent_path();
    const auto source = dir / "example.cc";
    const auto image = dir / "small.png";
    std::ofstream(source) << "// attached source\nint value = 7;\n";
    auto* pix = gdk_pixbuf_new(GDK_COLORSPACE_RGB, FALSE, 8, 8, 5);
    gdk_pixbuf_fill(pix, 0x248a00ff);
    require(gdk_pixbuf_save(pix, image.c_str(), "png", nullptr, nullptr), "Cannot create image fixture");
    require(gdk_pixbuf_save(pix, (dir / "test.jpg").c_str(), "jpeg", nullptr, nullptr), "Cannot create JPEG");
    g_object_unref(pix);
    require(read_attachment(dir / "test.jpg", nullptr).data.starts_with("data:image/png;base64,"), "JPEG conversion failed");
    if (!access("/usr/local/bin/pdftotext", X_OK) || !access("/usr/bin/pdftotext", X_OK)) {
      auto* surface = cairo_pdf_surface_create((dir / "text.pdf").c_str(), 300, 200);
      auto* cr = cairo_create(surface);
      cairo_move_to(cr, 30, 50);
      cairo_show_text(cr, "PDF fixture");
      cairo_destroy(cr);
      cairo_surface_destroy(surface);
      require(read_attachment(dir / "text.pdf", nullptr).data.contains("PDF fixture"), "PDF extraction failed");
    }
    std::filesystem::create_symlink(source, dir / "link");
    std::ofstream(dir / "binary").write("x\0y", 3);
    for (const auto& bad : {dir, dir / "link", dir / "binary"}) {
      chat.queue_files({bad.string()});
      finish();
      require(chat.pending_files.empty(), "Accepted an unsafe attachment");
    }
    chat.queue_files({source.string(), image.string()});
    finish();
    require(chat.pending_files.at(original).size() == 2 && gtk_widget_get_visible(chat.file_bar),
        "Missing attachment preview controls");
    answer(GTK_RESPONSE_CLOSE);
    chat.file_action(false);
    chat.select(branch); chat.render();
    require(!gtk_widget_get_visible(chat.file_bar), "Attachments leaked to another draft");
    chat.select(original); chat.render();
    edit(chat, "Inspect files");
    chat.settings.instructions = "Profile fallback";
    chat.settings.overrides["fixture"] = {8192, 512, 0, 0, 250, 800, "Model override"};
    answer(GTK_RESPONSE_CANCEL);
    chat.start(false);
    require(!chat.cancellable && chat.pending_files.contains(original) && contents(chat.input) == "Inspect files",
        "Remembered permission bypassed attachment consent");
    answer();
    chat.start(false);
    finish();
    require(chat.pending_files.contains(original) && chat.current()->messages.back().role == "user",
        "Failed send discarded attachments");
    answer();
    click(chat, "Retry");
    finish();
    require(chat.current()->messages.back().text == "Received files" && chat.pending_files.empty() &&
        chat.current()->messages.back().reasoning == "Fixture notes" && !gtk_widget_get_visible(chat.file_bar),
        "Attached turn or provider reasoning missing");
    std::ifstream history(chat.history_path);
    const std::string json{std::istreambuf_iterator<char>(history), {}};
    require(!json.contains("attached source") && !json.contains("data:image") && !json.contains("Fixture notes"),
        "Session-only attachment or reasoning saved");
    edit(chat, "Next turn");
    chat.start(false);
    finish();
    require(chat.current()->messages.back().text == "No files", "Attachments replayed on a later turn");
    chat.queue_files({source.string()});
    finish();
    chat.file_action(true);
    require(chat.pending_files.empty(), "Remove attachment failed");

    // Drive the sidebar's actual project dialog and switcher.
    const auto a_dir = dir / "project-one", b_dir = dir / "project-two";
    std::filesystem::create_directory(a_dir);
    std::filesystem::create_directory(b_dir);
    std::ofstream(a_dir / "alpha.txt") << "Project A file";
    std::ofstream(b_dir / "beta.txt") << "Project B file";
    auto switch_to = [&](const std::string& id) {
      require(gtk_combo_box_set_active_id(GTK_COMBO_BOX(chat.project_picker), id.c_str()), "Missing project entry");
    };
    struct Form { std::string path; bool submitted{}; } form{a_dir.string()};
    auto source_id = g_idle_add(+[](gpointer p) -> gboolean {
      auto& form = *static_cast<Form*>(p);
      auto* windows = gtk_window_list_toplevels();
      for (auto* item = windows; item; item = item->next) {
        auto* dialog = GTK_WIDGET(item->data);
        if (!GTK_IS_DIALOG(dialog) || !gtk_widget_get_visible(dialog)) continue;
        auto* name = control(dialog, "Project name");
        auto* folder = control(dialog, "Project directory");
        auto* reads = control(dialog, "Read, list, search and attach project files");
        if (!form.submitted && name && folder && reads) {
          gtk_entry_set_text(GTK_ENTRY(name), "Alpha");
          gtk_entry_set_text(GTK_ENTRY(folder), form.path.c_str());
          gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(reads), TRUE);
          form.submitted = true;
          gtk_dialog_response(GTK_DIALOG(dialog), GTK_RESPONSE_OK);
        } else gtk_dialog_response(GTK_DIALOG(dialog), GTK_RESPONSE_CANCEL);
      }
      g_list_free(windows);
      return G_SOURCE_CONTINUE;
    }, &form);
    switch_to("new");
    g_source_remove(source_id);
    const auto alpha = chat.project_id;
    require(form.submitted && !alpha.empty() && chat.current() && chat.current()->project_id == alpha &&
        chat.profiles.project(alpha)->reads && !chat.profiles.project(alpha)->edits, "New project not bound");
    const auto alpha_thread = chat.selected;
    chat.current()->messages.push_back({"user", "Alpha-only text"});
    require(chat.persist() && chat.current()->branch(0).project_id == alpha, "Project branch lost its scope");
    edit(chat, "Private draft");
    chat.queue_files({(b_dir / "beta.txt").string()});
    finish();
    require(chat.pending_files.empty(), "Cross-project attachment accepted");
    chat.queue_files({(a_dir / "alpha.txt").string()});
    finish();
    require(chat.pending_files.contains(alpha_thread), "Project attachment rejected");
    auto beta = new_project("Beta", b_dir);
    beta.edits = true;
    chat.save_project(beta, true);
    require(chat.current()->project_id == beta.id && contents(chat.input).empty() &&
        !gtk_widget_get_visible(chat.file_bar) && !gtk_widget_get_sensitive(chat.attach), "Draft or read grant crossed projects");
    gtk_entry_set_text(GTK_ENTRY(chat.search_chats), "Alpha-only");
    chat.rebuild();
    require(!chat.current(), "Sidebar search escaped project");
    chat.new_thread(true);
    require(chat.current()->temporary && chat.current()->project_id == beta.id, "Temporary project lost");
    switch_to(alpha);
    require(chat.selected == alpha_thread && contents(chat.input) == "Private draft" &&
        gtk_widget_get_visible(chat.file_bar), "Project switch lost state");
    auto registered = load_server_profiles(chat.settings_path);
    require(registered.selected_project == alpha && registered.projects.size() == 2, "Project switch not saved");
    const auto saved_projects = load_threads(chat.history_path);
    require(std::count_if(saved_projects.begin(), saved_projects.end(),
        [&](const auto& t) { return t.project_id == beta.id; }) == 1, "Temporary project chat persisted");
    auto restricted = *chat.profiles.project(alpha);
    restricted.reads = false;
    chat.save_project(restricted, false);
    require(chat.pending_files.empty() && !gtk_widget_get_sensitive(chat.attach), "Read revocation retained pending files");
    chat.remove_project();
    switch_to(alpha);
    require(chat.current() && chat.current()->project_id == alpha && !gtk_widget_get_sensitive(chat.send) &&
        !gtk_widget_get_sensitive(chat.attach), "Disconnected project inherited server permissions");
    switch_to("none");
    require(chat.current() && chat.current()->project_id.empty(), "Unassigned chat inaccessible");
    gtk_widget_destroy(chat.window);
    while (g_main_context_iteration(nullptr, FALSE)) {}
    g_object_unref(chat.app);
    std::cout << "PASS: draft retention, cancelled/failed deletion, failed creation, and last-conversation cleanup\n";
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
