// Copyright (c) 2026 Lucas Holt
// SPDX-License-Identifier: BSD-2-Clause

#include "calc_core.hpp"

#include <gtk/gtk.h>

#include <cmath>
#include <cstring>
#include <string>

#ifndef MIDNIGHT_WM_VERSION
#define MIDNIGHT_WM_VERSION "dev"
#endif

namespace {

constexpr int history_limit = 100;

struct Calculator {
  midnight::CalcState state;
  GtkWidget* window{};
  GtkWidget* entry{};
  GtkWidget* result_label{};
  GtkWidget* status_label{};
  GtkWidget* memory_label{};
  GtkWidget* deg_btn{};
  GtkWidget* rad_btn{};
  GtkWidget* history_list{};
  bool just_evaluated{false};

  void update_memory_indicator() {
    if (!memory_label) return;
    if (state.has_memory) {
      const std::string text = "M: " + midnight::format_calc_number(state.memory);
      gtk_label_set_text(GTK_LABEL(memory_label), text.c_str());
    } else {
      gtk_label_set_text(GTK_LABEL(memory_label), "");
    }
  }

  void set_result_markup(const std::string& text, bool is_error = false) {
    auto* escaped = g_markup_escape_text(text.c_str(), -1);
    std::string markup = is_error
        ? std::string("<span size=\"x-large\" weight=\"bold\" foreground=\"#c0392b\">") + escaped + "</span>"
        : std::string("<span size=\"xx-large\" weight=\"bold\">") + escaped + "</span>";
    gtk_label_set_markup(GTK_LABEL(result_label), markup.c_str());
    g_free(escaped);
  }

  void insert_text(const char* text, bool binary_op = false) {
    if (just_evaluated && !binary_op) {
      gtk_entry_set_text(GTK_ENTRY(entry), "");
    }
    just_evaluated = false;
    gint pos = gtk_editable_get_position(GTK_EDITABLE(entry));
    gtk_editable_insert_text(GTK_EDITABLE(entry), text, -1, &pos);
    gtk_editable_set_position(GTK_EDITABLE(entry), pos);
    gtk_widget_grab_focus(entry);
  }

  void backspace() {
    just_evaluated = false;
    const char* current = gtk_entry_get_text(GTK_ENTRY(entry));
    if (!current || !*current) return;
    const gint pos = gtk_editable_get_position(GTK_EDITABLE(entry));
    if (pos > 0) {
      gtk_editable_delete_text(GTK_EDITABLE(entry), pos - 1, pos);
    }
    gtk_widget_grab_focus(entry);
  }

  void clear_entry() {
    just_evaluated = false;
    gtk_entry_set_text(GTK_ENTRY(entry), "");
    set_result_markup("0");
    gtk_label_set_text(GTK_LABEL(status_label), "");
    gtk_widget_grab_focus(entry);
  }

  void clear_all() {
    state.ans = 0.0;
    clear_entry();
  }

  void add_history_row(const std::string& expr, const std::string& formatted) {
    auto* row = gtk_list_box_row_new();
    const std::string line = expr + " = " + formatted;
    auto* label = gtk_label_new(line.c_str());
    gtk_label_set_xalign(GTK_LABEL(label), 0.0f);
    gtk_label_set_ellipsize(GTK_LABEL(label), PANGO_ELLIPSIZE_START);
    gtk_widget_set_margin_top(label, 3);
    gtk_widget_set_margin_bottom(label, 3);
    gtk_widget_set_margin_start(label, 6);
    gtk_widget_set_margin_end(label, 6);
    gtk_container_add(GTK_CONTAINER(row), label);
    g_object_set_data_full(G_OBJECT(row), "expr", g_strdup(expr.c_str()), g_free);
    auto* history = GTK_LIST_BOX(history_list);
    gtk_list_box_prepend(history, row);
    if (auto* oldest = gtk_list_box_get_row_at_index(history, history_limit))
      gtk_widget_destroy(GTK_WIDGET(oldest));
    gtk_widget_show_all(row);
  }

  void evaluate() {
    const std::string expr = gtk_entry_get_text(GTK_ENTRY(entry));
    if (expr.empty()) return;
    const auto res = midnight::evaluate_expression(expr, state);
    if (!res) {
      set_result_markup("Error", true);
      gtk_label_set_text(GTK_LABEL(status_label), res.error().c_str());
      return;
    }
    state.ans = *res;
    const std::string formatted = midnight::format_calc_number(*res);
    set_result_markup(formatted, false);
    gtk_label_set_text(GTK_LABEL(status_label), "");
    add_history_row(expr, formatted);
    gtk_entry_set_text(GTK_ENTRY(entry), formatted.c_str());
    gtk_editable_set_position(GTK_EDITABLE(entry), -1);
    just_evaluated = true;
  }

  void negate_current() {
    const std::string expr = gtk_entry_get_text(GTK_ENTRY(entry));
    if (expr.empty()) {
      insert_text("-");
      return;
    }
    if (expr.front() == '-') {
      gtk_entry_set_text(GTK_ENTRY(entry), expr.substr(1).c_str());
    } else if (expr.size() + 3 > midnight::calc_expression_bytes) {
      gtk_label_set_text(GTK_LABEL(status_label), "Expression too long");
      return;
    } else {
      gtk_entry_set_text(GTK_ENTRY(entry), ("-(" + expr + ")").c_str());
    }
    just_evaluated = false;
    gtk_editable_set_position(GTK_EDITABLE(entry), -1);
    gtk_widget_grab_focus(entry);
  }

  void memory_add(double sign) {
    const std::string expr = gtk_entry_get_text(GTK_ENTRY(entry));
    double val = state.ans;
    if (!expr.empty()) {
      const auto res = midnight::evaluate_expression(expr, state);
      if (!res) {
        gtk_label_set_text(GTK_LABEL(status_label), res.error().c_str());
        return;
      }
      val = *res;
    }
    const double next = state.memory + sign * val;
    if (!std::isfinite(next)) {
      gtk_label_set_text(GTK_LABEL(status_label), "Memory value out of range");
      return;
    }
    state.memory = next;
    gtk_label_set_text(GTK_LABEL(status_label), "");
    state.has_memory = true;
    update_memory_indicator();
  }

  GtkWidget* make_button(const char* label, const char* tooltip, GCallback cb, gpointer data = nullptr) {
    auto* btn = gtk_button_new_with_label(label);
    if (tooltip) gtk_widget_set_tooltip_text(btn, tooltip);
    gtk_widget_set_hexpand(btn, TRUE);
    gtk_widget_set_vexpand(btn, TRUE);
    g_signal_connect(btn, "clicked", cb, data ? data : this);
    return btn;
  }

  void build_ui(GtkApplication* app) {
    window = gtk_application_window_new(app);
    gtk_window_set_title(GTK_WINDOW(window), "Scientific Calculator");
    gtk_window_set_icon_name(GTK_WINDOW(window), "accessories-calculator");
    gtk_window_set_default_size(GTK_WINDOW(window), 460, 560);
    gtk_window_set_position(GTK_WINDOW(window), GTK_WIN_POS_CENTER);
    gtk_container_set_border_width(GTK_CONTAINER(window), 10);
    g_signal_connect(window, "destroy", G_CALLBACK(+[](GtkWidget* w, gpointer data) {
      auto* self = static_cast<Calculator*>(data);
      if (self->window == w) self->window = nullptr;
    }), this);

    auto* root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_container_add(GTK_CONTAINER(window), root);

    // Top bar: Deg/Rad toggle, Memory indicator, Copy, Clear History
    auto* top = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_box_pack_start(GTK_BOX(root), top, FALSE, FALSE, 0);

    deg_btn = gtk_radio_button_new_with_label(nullptr, "Deg");
    gtk_toggle_button_set_mode(GTK_TOGGLE_BUTTON(deg_btn), FALSE);
    rad_btn = gtk_radio_button_new_with_label_from_widget(GTK_RADIO_BUTTON(deg_btn), "Rad");
    gtk_toggle_button_set_mode(GTK_TOGGLE_BUTTON(rad_btn), FALSE);
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(deg_btn), TRUE);
    gtk_box_pack_start(GTK_BOX(top), deg_btn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(top), rad_btn, FALSE, FALSE, 0);

    g_signal_connect(deg_btn, "toggled", G_CALLBACK(+[](GtkToggleButton* b, gpointer data) {
      auto* self = static_cast<Calculator*>(data);
      self->state.angle_mode = gtk_toggle_button_get_active(b)
          ? midnight::AngleMode::degrees
          : midnight::AngleMode::radians;
    }), this);

    memory_label = gtk_label_new("");
    gtk_box_pack_start(GTK_BOX(top), memory_label, TRUE, TRUE, 4);

    auto* copy_btn = gtk_button_new_with_label("Copy");
    gtk_widget_set_tooltip_text(copy_btn, "Copy result to clipboard");
    g_signal_connect(copy_btn, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
      auto* self = static_cast<Calculator*>(data);
      const std::string text = midnight::format_calc_number(self->state.ans);
      auto* cb = gtk_clipboard_get(GDK_SELECTION_CLIPBOARD);
      gtk_clipboard_set_text(cb, text.c_str(), -1);
      gtk_label_set_text(GTK_LABEL(self->status_label), "Result copied to clipboard.");
    }), this);
    gtk_box_pack_end(GTK_BOX(top), copy_btn, FALSE, FALSE, 0);

    auto* clr_hist_btn = gtk_button_new_with_label("Clear History");
    g_signal_connect(clr_hist_btn, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
      auto* self = static_cast<Calculator*>(data);
      auto* children = gtk_container_get_children(GTK_CONTAINER(self->history_list));
      for (auto* p = children; p; p = p->next) gtk_widget_destroy(GTK_WIDGET(p->data));
      g_list_free(children);
    }), this);
    gtk_box_pack_end(GTK_BOX(top), clr_hist_btn, FALSE, FALSE, 0);

    // History list
    auto* hist_scroll = gtk_scrolled_window_new(nullptr, nullptr);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(hist_scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_widget_set_size_request(hist_scroll, -1, 100);
    history_list = gtk_list_box_new();
    gtk_list_box_set_selection_mode(GTK_LIST_BOX(history_list), GTK_SELECTION_SINGLE);
    gtk_container_add(GTK_CONTAINER(hist_scroll), history_list);
    gtk_box_pack_start(GTK_BOX(root), hist_scroll, TRUE, TRUE, 0);
    g_signal_connect(history_list, "row-activated", G_CALLBACK(+[](GtkListBox*, GtkListBoxRow* row, gpointer data) {
      auto* self = static_cast<Calculator*>(data);
      const char* expr = static_cast<const char*>(g_object_get_data(G_OBJECT(row), "expr"));
      if (expr) {
        gtk_entry_set_text(GTK_ENTRY(self->entry), expr);
        gtk_editable_set_position(GTK_EDITABLE(self->entry), -1);
        self->just_evaluated = false;
        gtk_widget_grab_focus(self->entry);
      }
    }), this);

    // Display frame: expression entry + large result label
    auto* display_frame = gtk_frame_new(nullptr);
    auto* display_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
    gtk_container_set_border_width(GTK_CONTAINER(display_box), 8);
    gtk_container_add(GTK_CONTAINER(display_frame), display_box);
    gtk_box_pack_start(GTK_BOX(root), display_frame, FALSE, FALSE, 0);

    entry = gtk_entry_new();
    // GtkEntry's max-length would silently accept a prefix of a pasted calculation.
    g_signal_connect(entry, "insert-text", G_CALLBACK(+[](GtkEditable* editable, const gchar* text,
                                                          gint length, gint*, gpointer data) {
      const auto bytes = length < 0 ? std::strlen(text) : static_cast<std::size_t>(length);
      const auto used = std::strlen(gtk_entry_get_text(GTK_ENTRY(editable)));
      if (used + bytes > midnight::calc_expression_bytes) {
        g_signal_stop_emission_by_name(editable, "insert-text");
        auto* self = static_cast<Calculator*>(data);
        gtk_label_set_text(GTK_LABEL(self->status_label), "Expression too long");
      }
    }), this);
    gtk_entry_set_alignment(GTK_ENTRY(entry), 1.0f);
    gtk_entry_set_placeholder_text(GTK_ENTRY(entry), "Enter expression, e.g. sin(45) + sqrt(2)");
    g_signal_connect(entry, "activate", G_CALLBACK(+[](GtkEntry*, gpointer data) {
      static_cast<Calculator*>(data)->evaluate();
    }), this);
    gtk_box_pack_start(GTK_BOX(display_box), entry, FALSE, FALSE, 0);

    result_label = gtk_label_new(nullptr);
    gtk_label_set_xalign(GTK_LABEL(result_label), 1.0f);
    gtk_label_set_selectable(GTK_LABEL(result_label), TRUE);
    set_result_markup("0");
    gtk_box_pack_start(GTK_BOX(display_box), result_label, FALSE, FALSE, 0);

    status_label = gtk_label_new("");
    gtk_label_set_xalign(GTK_LABEL(status_label), 0.0f);
    gtk_label_set_ellipsize(GTK_LABEL(status_label), PANGO_ELLIPSIZE_END);
    gtk_box_pack_start(GTK_BOX(root), status_label, FALSE, FALSE, 0);

    // Keypad grid (7 columns x 7 rows)
    auto* grid = gtk_grid_new();
    gtk_grid_set_row_spacing(GTK_GRID(grid), 4);
    gtk_grid_set_column_spacing(GTK_GRID(grid), 4);
    gtk_grid_set_row_homogeneous(GTK_GRID(grid), TRUE);
    gtk_grid_set_column_homogeneous(GTK_GRID(grid), TRUE);
    gtk_box_pack_start(GTK_BOX(root), grid, TRUE, TRUE, 0);

    auto add_insert = [&](int col, int row, const char* label, const char* token, bool bin_op = false, const char* tip = nullptr) {
      auto* btn = gtk_button_new_with_label(label);
      if (tip) gtk_widget_set_tooltip_text(btn, tip);
      gtk_widget_set_hexpand(btn, TRUE);
      gtk_widget_set_vexpand(btn, TRUE);
      struct Payload { Calculator* calc; std::string tok; bool op; };
      auto* p = new Payload{this, token, bin_op};
      g_object_set_data_full(G_OBJECT(btn), "payload", p, +[](gpointer d) { delete static_cast<Payload*>(d); });
      g_signal_connect(btn, "clicked", G_CALLBACK(+[](GtkButton* b, gpointer) {
        auto* d = static_cast<Payload*>(g_object_get_data(G_OBJECT(b), "payload"));
        d->calc->insert_text(d->tok.c_str(), d->op);
      }), nullptr);
      gtk_grid_attach(GTK_GRID(grid), btn, col, row, 1, 1);
    };

    // Row 0: Trig & logs & parens
    add_insert(0, 0, "sin", "sin(");
    add_insert(1, 0, "cos", "cos(");
    add_insert(2, 0, "tan", "tan(");
    add_insert(3, 0, "ln", "ln(", false, "Natural logarithm");
    add_insert(4, 0, "log", "log(", false, "Base-10 logarithm");
    add_insert(5, 0, "(", "(");
    add_insert(6, 0, ")", ")", true);

    // Row 1: Inverse trig, roots, powers, factorial
    add_insert(0, 1, "asin", "asin(");
    add_insert(1, 1, "acos", "acos(");
    add_insert(2, 1, "atan", "atan(");
    add_insert(3, 1, "√", "sqrt(", false, "Square root");
    add_insert(4, 1, "x²", "^2", true, "Square");
    add_insert(5, 1, "xʸ", "^", true, "Power");
    add_insert(6, 1, "n!", "!", true, "Factorial");

    // Row 2: Constants, Memory, Backspace
    add_insert(0, 2, "π", "pi", false, "Pi (3.14159...)");
    add_insert(1, 2, "e", "e", false, "Euler's number (2.71828...)");
    gtk_grid_attach(GTK_GRID(grid), make_button("MC", "Memory Clear", G_CALLBACK(+[](GtkButton*, gpointer data) {
      auto* self = static_cast<Calculator*>(data);
      self->state.memory = 0.0;
      self->state.has_memory = false;
      self->update_memory_indicator();
    })), 2, 2, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), make_button("MR", "Memory Recall", G_CALLBACK(+[](GtkButton*, gpointer data) {
      auto* self = static_cast<Calculator*>(data);
      if (self->state.has_memory) {
        self->insert_text(midnight::format_calc_number(self->state.memory).c_str());
      }
    })), 3, 2, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), make_button("M+", "Memory Add", G_CALLBACK(+[](GtkButton*, gpointer data) {
      static_cast<Calculator*>(data)->memory_add(1.0);
    })), 4, 2, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), make_button("M-", "Memory Subtract", G_CALLBACK(+[](GtkButton*, gpointer data) {
      static_cast<Calculator*>(data)->memory_add(-1.0);
    })), 5, 2, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), make_button("⌫", "Backspace", G_CALLBACK(+[](GtkButton*, gpointer data) {
      static_cast<Calculator*>(data)->backspace();
    })), 6, 2, 1, 1);

    // Row 3: 7 8 9 / C AC %
    add_insert(0, 3, "7", "7");
    add_insert(1, 3, "8", "8");
    add_insert(2, 3, "9", "9");
    add_insert(3, 3, "÷", "/", true);
    gtk_grid_attach(GTK_GRID(grid), make_button("C", "Clear entry", G_CALLBACK(+[](GtkButton*, gpointer data) {
      static_cast<Calculator*>(data)->clear_entry();
    })), 4, 3, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), make_button("AC", "All clear (including Ans)", G_CALLBACK(+[](GtkButton*, gpointer data) {
      static_cast<Calculator*>(data)->clear_all();
    })), 5, 3, 1, 1);
    add_insert(6, 3, "%", "%", true, "Modulo");

    // Row 4: 4 5 6 * 1/x |x| ±
    add_insert(0, 4, "4", "4");
    add_insert(1, 4, "5", "5");
    add_insert(2, 4, "6", "6");
    add_insert(3, 4, "×", "*", true);
    add_insert(4, 4, "1/x", "^(-1)", true, "Reciprocal");
    add_insert(5, 4, "|x|", "abs(", false, "Absolute value");
    gtk_grid_attach(GTK_GRID(grid), make_button("±", "Negate expression", G_CALLBACK(+[](GtkButton*, gpointer data) {
      static_cast<Calculator*>(data)->negate_current();
    })), 6, 4, 1, 1);

    // Row 5: 1 2 3 - Ans EE =
    add_insert(0, 5, "1", "1");
    add_insert(1, 5, "2", "2");
    add_insert(2, 5, "3", "3");
    add_insert(3, 5, "−", "-", true);
    add_insert(4, 5, "Ans", "ans", false, "Last calculated result");
    add_insert(5, 5, "EE", "e", true, "Scientific notation exponent");
    auto* eq_btn = make_button("=", "Evaluate expression (Enter)", G_CALLBACK(+[](GtkButton*, gpointer data) {
      static_cast<Calculator*>(data)->evaluate();
    }));
    gtk_grid_attach(GTK_GRID(grid), eq_btn, 6, 5, 1, 2);

    // Row 6: 0 (2 cols) . +
    add_insert(0, 6, "0", "0");
    add_insert(1, 6, "00", "00");
    add_insert(2, 6, ".", ".");
    add_insert(3, 6, "+", "+", true);
    add_insert(4, 6, "exp", "exp(", false, "e^x");
    add_insert(5, 6, "∛", "cbrt(", false, "Cube root");

    // Escape clears entry
    g_signal_connect(window, "key-press-event", G_CALLBACK(+[](GtkWidget*, GdkEventKey* event, gpointer data) -> gboolean {
      if (event->keyval == GDK_KEY_Escape) {
        static_cast<Calculator*>(data)->clear_entry();
        return TRUE;
      }
      return FALSE;
    }), this);

    gtk_widget_show_all(window);
    gtk_widget_grab_focus(entry);
  }
};

}  // namespace

int main(int argc, char** argv) {
  if (argc == 2 && std::string(argv[1]) == "--version") {
    g_print("midnightbsd-calculator %s\n", MIDNIGHT_WM_VERSION);
    return 0;
  }
  auto* app = gtk_application_new("org.midnightbsd.Workspace.Calculator", G_APPLICATION_DEFAULT_FLAGS);
  Calculator calc;
  g_signal_connect(app, "activate", G_CALLBACK(+[](GtkApplication* application, gpointer data) {
    auto* self = static_cast<Calculator*>(data);
    if (self->window) {
      gtk_window_present(GTK_WINDOW(self->window));
      return;
    }
    self->build_ui(application);
  }), &calc);
  const int status = g_application_run(G_APPLICATION(app), argc, argv);
  g_object_unref(app);
  return status;
}
