#include "backend.hpp"
#include "ink_math.hpp"
#include "pad_view.hpp"
#include "pdf_view.hpp"

#include <gtk/gtk.h>
#include <gio/gio.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

using namespace ink;

static const char* APP_CSS = R"CSS(
window, .ink-root {
    background-color: #1d2021;
    color: #ebdbb2;
    font-family: "GeistMono Nerd Font", "DejaVu Sans", sans-serif;
    font-size: 13px;
}
.topbar, .padbar {
    background-color: #242424;
    border-bottom: 1px solid #3c3836;
    padding: 4px 6px;
}
.ink-card {
    background-color: #282828;
    border: 1px solid #3c3836;
    border-radius: 10px;
    padding: 14px;
}
.ink-btn {
    background-color: transparent;
    background-image: none;
    color: #ebdbb2;
    border: none;
    border-radius: 8px;
    padding: 5px 9px;
    min-height: 28px;
    min-width: 28px;
    box-shadow: none;
}
.ink-btn:hover {
    background-color: rgba(235, 219, 178, 0.10);
}
.ink-btn.active {
    background-color: #d8a657;
    color: #1d2021;
    font-weight: bold;
}
.ink-btn.accent-text {
    color: #d8a657;
}
.ink-btn.danger-text {
    color: #ea6962;
}
.ink-btn.primary {
    background-color: #d8a657;
    color: #1d2021;
    font-weight: bold;
    padding: 8px 14px;
}
.ink-btn.secondary {
    background-color: #3c3836;
    color: #ebdbb2;
    padding: 8px 14px;
}
.ink-btn.chip {
    background-color: rgba(235, 219, 178, 0.08);
    color: #a89984;
    padding: 4px 10px;
    font-size: 12px;
}
.ink-btn.chip.active {
    background-color: rgba(216, 166, 87, 0.30);
    color: #ebdbb2;
}
.tab-pill {
    background-color: #282828;
    border: 1px solid #3c3836;
    border-radius: 8px;
    padding: 2px 4px 2px 8px;
}
.tab-pill.active {
    background-color: rgba(216, 166, 87, 0.22);
    border-color: #d8a657;
}
.tab-close {
    background: transparent;
    border: none;
    color: #a89984;
    padding: 2px 6px;
    min-width: 20px;
    min-height: 20px;
    box-shadow: none;
}
.tab-close:hover {
    color: #ea6962;
}
.color-dot {
    border-radius: 999px;
    min-width: 18px;
    min-height: 18px;
    padding: 0;
    border: 2px solid transparent;
    background-image: none;
    box-shadow: none;
}
.color-dot.selected {
    border: 2px solid #ebdbb2;
}
.zen-rail {
    background-color: rgba(29, 32, 33, 0.88);
    border: 1px solid rgba(235, 219, 178, 0.14);
    border-radius: 18px;
    padding: 6px 4px;
}
.zoom-chip {
    background-color: rgba(29, 32, 33, 0.86);
    border: 1px solid rgba(235, 219, 178, 0.14);
    border-radius: 14px;
    padding: 2px 4px;
}
.peek-bar {
    background-color: #242424;
    border-top: 1px solid #3c3836;
    border-bottom: 1px solid #3c3836;
    min-height: 24px;
    padding: 2px 10px;
}
.peek-bar label {
    color: #a89984;
    font-size: 11px;
}
.toast-pill {
    background-color: rgba(40, 40, 40, 0.94);
    border: 1px solid #d8a657;
    border-radius: 12px;
    padding: 8px 14px;
    color: #ebdbb2;
}
.muted {
    color: #a89984;
    font-size: 12px;
}
.accent {
    color: #d8a657;
}
.green {
    color: #a9b665;
}
.blue {
    color: #7daea3;
}
.danger {
    color: #ea6962;
}
.logo-ascii {
    color: #d8a657;
    font-family: monospace;
    font-size: 13px;
}
paned > separator {
    background-color: #282828;
    background-image: none;
    min-width: 14px;
    min-height: 14px;
}
paned > separator:hover {
    background-color: rgba(216, 166, 87, 0.25);
}
popover, popover.background {
    background-color: #282828;
    border: 1px solid #504945;
    border-radius: 12px;
    color: #ebdbb2;
}
entry {
    background-color: #1d2021;
    color: #ebdbb2;
    border: 1px solid #504945;
    border-radius: 8px;
    padding: 6px 10px;
    caret-color: #d8a657;
}
entry:focus {
    border-color: #d8a657;
}
.fx-overlay {
    background-color: rgba(29, 32, 33, 0.96);
    border: 1px solid #504945;
    border-radius: 12px;
    padding: 14px;
}
.row-item {
    background-color: transparent;
    background-image: none;
    border: none;
    border-radius: 8px;
    padding: 6px 8px;
    box-shadow: none;
}
.row-item:hover {
    background-color: rgba(235, 219, 178, 0.08);
}
)CSS";

static const std::vector<std::string> PEN_COLORS = {
    "foreground", "accent", "red", "green", "yellow", "blue"
};

static const char* color_hex(const std::string& name) {
    if (name == "accent") return "#d8a657";
    if (name == "red")    return "#ea6962";
    if (name == "green")  return "#a9b665";
    if (name == "yellow") return "#e78a4e";
    if (name == "blue")   return "#7daea3";
    return "#ebdbb2";
}

static void add_class(GtkWidget* w, const char* cls) {
    gtk_style_context_add_class(gtk_widget_get_style_context(w), cls);
}

static void set_class(GtkWidget* w, const char* cls, bool on) {
    GtkStyleContext* ctx = gtk_widget_get_style_context(w);
    if (on) gtk_style_context_add_class(ctx, cls);
    else gtk_style_context_remove_class(ctx, cls);
}

static void clear_container(GtkWidget* box) {
    GList* children = gtk_container_get_children(GTK_CONTAINER(box));
    for (GList* l = children; l != nullptr; l = l->next) {
        gtk_widget_destroy(GTK_WIDGET(l->data));
    }
    g_list_free(children);
}

static void connect_clicked(GtkWidget* btn, std::function<void()> fn) {
    auto* f = new std::function<void()>(std::move(fn));
    g_signal_connect_data(
        btn, "clicked",
        G_CALLBACK(+[](GtkButton*, gpointer d) { (*static_cast<std::function<void()>*>(d))(); }),
        f,
        [](gpointer d, GClosure*) { delete static_cast<std::function<void()>*>(d); },
        (GConnectFlags)0);
}

class InkpadApp {
public:
    InkpadApp(GtkApplication* app, const std::string& initial_file) : app_(app) {
        load_app_state(st_);
        if (!initial_file.empty()) {
            pending_open_ = initial_file;
        }
        build_ui();
        setup_monitors();
        load_initial_data();
    }

    ~InkpadApp() {
        save_current_pdf_pos();
        save_app_state(st_);
        for (auto* m : monitors_) {
            if (m) g_object_unref(m);
        }
    }

    GtkWidget* window() const { return win_; }
    void open_external(const std::string& path) {
        if (!path.empty()) open_file(path);
    }

private:
    GtkApplication* app_ = nullptr;
    GtkWidget* win_ = nullptr;
    AppState st_;
    std::string pending_open_;

    std::unique_ptr<PdfView> pdf_view_;
    std::unique_ptr<PadView> pad_view_;

    // Main stack: "home" vs "work"
    GtkWidget* root_overlay_ = nullptr;
    GtkWidget* main_stack_ = nullptr;

    // Home widgets
    GtkWidget* home_hint_lbl_ = nullptr;
    GtkWidget* home_toast_lbl_ = nullptr;
    GtkWidget* home_exports_card_ = nullptr;
    GtkWidget* home_exports_box_ = nullptr;
    GtkWidget* home_recent_card_ = nullptr;
    GtkWidget* home_recent_box_ = nullptr;
    GtkWidget* home_back_btn_ = nullptr;

    // Work widgets
    GtkWidget* work_overlay_ = nullptr;
    GtkWidget* topbar_ = nullptr;
    GtkWidget* tabs_box_ = nullptr;
    GtkWidget* nvim_badge_btn_ = nullptr;
    GtkWidget* mode_pdf_btn_ = nullptr;
    GtkWidget* mode_split_btn_ = nullptr;
    GtkWidget* mode_pad_btn_ = nullptr;
    GtkWidget* voice_btn_ = nullptr;
    GtkWidget* fb_btn_ = nullptr;

    // Split + Peek
    GtkWidget* panes_vbox_ = nullptr;
    GtkWidget* top_peek_btn_ = nullptr;
    GtkWidget* top_peek_lbl_ = nullptr;
    GtkWidget* bottom_peek_btn_ = nullptr;
    GtkWidget* bottom_peek_lbl_ = nullptr;
    GtkWidget* paned_ = nullptr;
    GtkWidget* pdf_wrap_ = nullptr;
    GtkWidget* pad_wrap_ = nullptr;
    GtkWidget* padbar_ = nullptr;

    // Pad tool buttons (synced between bar & zen rail)
    GtkWidget* bar_pen_btn_ = nullptr;
    GtkWidget* bar_erase_btn_ = nullptr;
    GtkWidget* bar_sel_btn_ = nullptr;
    GtkWidget* bar_grid_btn_ = nullptr;
    GtkWidget* bar_smooth_btn_ = nullptr;
    GtkWidget* bar_del_sel_btn_ = nullptr;
    std::map<std::string, GtkWidget*> bar_color_btns_;
    std::map<int, GtkWidget*> bar_width_btns_;

    // Zoom chip
    GtkWidget* zoom_chip_ = nullptr;
    GtkWidget* zoom_pct_btn_ = nullptr;

    // Zen rail
    GtkWidget* zen_rail_ = nullptr;
    GtkWidget* zen_pad_tools_box_ = nullptr;
    GtkWidget* zen_pen_btn_ = nullptr;
    GtkWidget* zen_erase_btn_ = nullptr;
    GtkWidget* zen_sel_btn_ = nullptr;
    GtkWidget* zen_del_sel_btn_ = nullptr;
    GtkWidget* zen_voice_btn_ = nullptr;
    GtkWidget* zen_nvim_btn_ = nullptr;
    GtkWidget* zen_export_btn_ = nullptr;
    std::map<std::string, GtkWidget*> zen_color_btns_;

    // Toast / Feedback banner
    GtkWidget* toast_btn_ = nullptr;
    GtkWidget* toast_lbl_ = nullptr;
    guint toast_timer_ = 0;

    // File Explorer overlay
    GtkWidget* fx_backdrop_ = nullptr;
    GtkWidget* fx_roots_box_ = nullptr;
    GtkWidget* fx_path_lbl_ = nullptr;
    GtkWidget* fx_up_btn_ = nullptr;
    GtkWidget* fx_list_box_ = nullptr;
    GtkWidget* fx_ask_entry_ = nullptr;
    GtkWidget* fx_ask_clear_btn_ = nullptr;
    GtkWidget* fx_phone_btn_ = nullptr;
    bool fx_open_ = false;
    bool ask_on_ = false;
    double ask_t_ = 0.0;
    std::string fx_parent_;

    // State tracking
    bool wide_ = true;
    bool updating_paned_ = false;
    int last_win_w_ = 0, last_win_h_ = 0;
    int64_t last_export_at_ = 0;
    double last_result_t_ = 0.0;
    double last_picked_t_ = 0.0;
    std::string deleting_path_;
    std::vector<ExportItem> exports_;
    std::vector<GFileMonitor*> monitors_;

    std::string eff_mode() const {
        if (st_.pad_path.empty()) return "pdf";
        if (st_.pdf_path.empty()) return "pad";
        return st_.mode;
    }

    GtkWidget* make_btn(const std::string& label, const char* extra_cls = nullptr) {
        GtkWidget* b = gtk_button_new_with_label(label.c_str());
        add_class(b, "ink-btn");
        if (extra_cls) add_class(b, extra_cls);
        return b;
    }

    GtkWidget* make_color_dot(const std::string& cname) {
        GtkWidget* b = gtk_button_new();
        add_class(b, "color-dot");
        GtkCssProvider* p = gtk_css_provider_new();
        std::string css = std::string("button { background-color: ") + color_hex(cname) + "; }";
        gtk_css_provider_load_from_data(p, css.c_str(), -1, nullptr);
        gtk_style_context_add_provider(gtk_widget_get_style_context(b),
            GTK_STYLE_PROVIDER(p), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION + 1);
        g_object_unref(p);
        connect_clicked(b, [this, cname]() { select_color(cname); });
        return b;
    }

    void build_ui() {
        GtkCssProvider* css = gtk_css_provider_new();
        gtk_css_provider_load_from_data(css, APP_CSS, -1, nullptr);
        gtk_style_context_add_provider_for_screen(gdk_screen_get_default(),
            GTK_STYLE_PROVIDER(css), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
        g_object_unref(css);

        win_ = gtk_application_window_new(app_);
        gtk_window_set_title(GTK_WINDOW(win_), "Inkpad");
        gtk_window_set_default_size(GTK_WINDOW(win_), 1200, 820);
        add_class(win_, "ink-root");

        g_signal_connect(win_, "size-allocate", G_CALLBACK(+[](GtkWidget*, GtkAllocation* a, gpointer d) {
            static_cast<InkpadApp*>(d)->on_window_resize(a->width, a->height);
        }), this);
        g_signal_connect(win_, "key-press-event", G_CALLBACK(+[](GtkWidget*, GdkEventKey* ev, gpointer d) -> gboolean {
            return static_cast<InkpadApp*>(d)->on_key_press(ev);
        }), this);

        root_overlay_ = gtk_overlay_new();
        gtk_container_add(GTK_CONTAINER(win_), root_overlay_);

        main_stack_ = gtk_stack_new();
        gtk_stack_set_transition_type(GTK_STACK(main_stack_), GTK_STACK_TRANSITION_TYPE_NONE);
        gtk_container_add(GTK_CONTAINER(root_overlay_), main_stack_);

        build_home_view();
        build_work_view();
        build_file_explorer_overlay();
        build_toast_overlay();

        gtk_widget_show_all(win_);
        gtk_widget_hide(fx_backdrop_);
        gtk_widget_hide(toast_btn_);
        sync_ui_state();
    }

    void build_home_view() {
        GtkWidget* sc = gtk_scrolled_window_new(nullptr, nullptr);
        gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(sc), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);

        GtkWidget* outer = gtk_box_new(GTK_ORIENTATION_VERTICAL, 14);
        gtk_widget_set_halign(outer, GTK_ALIGN_CENTER);
        gtk_widget_set_size_request(outer, 560, -1);
        gtk_widget_set_margin_top(outer, 24);
        gtk_widget_set_margin_bottom(outer, 36);
        gtk_widget_set_margin_start(outer, 16);
        gtk_widget_set_margin_end(outer, 16);
        gtk_container_add(GTK_CONTAINER(sc), outer);

        // Logo
        const char* ascii =
            " _       _                    _\n"
            "(_)_ __ | | ___ __   __ _  __| |\n"
            "| | '_ \\| |/ / '_ \\ / _` |/ _` |\n"
            "| | | | |   <| |_) | (_| | (_| |\n"
            "|_|_| |_|_|\\_\\ .__/ \\__,_|\\__,_|\n"
            "             |_|      ✎";
        GtkWidget* logo = gtk_label_new(ascii);
        add_class(logo, "logo-ascii");
        gtk_box_pack_start(GTK_BOX(outer), logo, FALSE, FALSE, 0);

        GtkWidget* sub = gtk_label_new("─── ✎ a pad · ▤ a page · native mango ───");
        add_class(sub, "muted");
        gtk_box_pack_start(GTK_BOX(outer), sub, FALSE, FALSE, 0);

        // Actions card
        GtkWidget* act_card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
        add_class(act_card, "ink-card");
        GtkWidget* btn_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
        gtk_box_set_homogeneous(GTK_BOX(btn_row), TRUE);

        GtkWidget* new_btn = make_btn("[ + new drawing ]", "primary");
        g_signal_connect(new_btn, "clicked", G_CALLBACK(+[](GtkButton*, gpointer d) {
            static_cast<InkpadApp*>(d)->create_new_drawing();
        }), this);
        GtkWidget* open_btn = make_btn("[ open… ]", "secondary");
        g_signal_connect(open_btn, "clicked", G_CALLBACK(+[](GtkButton*, gpointer d) {
            static_cast<InkpadApp*>(d)->open_file_explorer();
        }), this);
        gtk_box_pack_start(GTK_BOX(btn_row), new_btn, TRUE, TRUE, 0);
        gtk_box_pack_start(GTK_BOX(btn_row), open_btn, TRUE, TRUE, 0);
        gtk_box_pack_start(GTK_BOX(act_card), btn_row, FALSE, FALSE, 0);

        home_hint_lbl_ = gtk_label_new("✦ jev names and files it from what you draw");
        add_class(home_hint_lbl_, "muted");
        gtk_widget_set_halign(home_hint_lbl_, GTK_ALIGN_START);
        gtk_box_pack_start(GTK_BOX(act_card), home_hint_lbl_, FALSE, FALSE, 0);

        home_toast_lbl_ = gtk_label_new("");
        add_class(home_toast_lbl_, "accent");
        gtk_label_set_line_wrap(GTK_LABEL(home_toast_lbl_), TRUE);
        gtk_widget_set_halign(home_toast_lbl_, GTK_ALIGN_START);
        gtk_box_pack_start(GTK_BOX(act_card), home_toast_lbl_, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(outer), act_card, FALSE, FALSE, 0);

        // Exports from nvim card
        home_exports_card_ = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
        add_class(home_exports_card_, "ink-card");
        GtkWidget* ex_hdr = gtk_label_new("⇣ from nvim");
        add_class(ex_hdr, "muted");
        gtk_widget_set_halign(ex_hdr, GTK_ALIGN_START);
        gtk_box_pack_start(GTK_BOX(home_exports_card_), ex_hdr, FALSE, FALSE, 0);
        home_exports_box_ = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
        gtk_box_pack_start(GTK_BOX(home_exports_card_), home_exports_box_, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(outer), home_exports_card_, FALSE, FALSE, 0);

        // Recent card
        home_recent_card_ = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
        add_class(home_recent_card_, "ink-card");
        GtkWidget* rec_hdr = gtk_label_new("recent");
        add_class(rec_hdr, "muted");
        gtk_widget_set_halign(rec_hdr, GTK_ALIGN_START);
        gtk_box_pack_start(GTK_BOX(home_recent_card_), rec_hdr, FALSE, FALSE, 0);
        home_recent_box_ = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
        gtk_box_pack_start(GTK_BOX(home_recent_card_), home_recent_box_, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(outer), home_recent_card_, FALSE, FALSE, 0);

        // Back to tabs button
        home_back_btn_ = make_btn("← back to open tabs", "accent-text");
        g_signal_connect(home_back_btn_, "clicked", G_CALLBACK(+[](GtkButton*, gpointer d) {
            auto* self = static_cast<InkpadApp*>(d);
            self->st_.view = "work";
            self->sync_ui_state();
            save_app_state(self->st_);
        }), this);
        gtk_box_pack_start(GTK_BOX(outer), home_back_btn_, FALSE, FALSE, 0);

        gtk_stack_add_named(GTK_STACK(main_stack_), sc, "home");
    }

    void build_work_view() {
        work_overlay_ = gtk_overlay_new();
        GtkWidget* work_vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
        gtk_container_add(GTK_CONTAINER(work_overlay_), work_vbox);

        // ---- Top tabs bar ----
        topbar_ = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
        add_class(topbar_, "topbar");

        GtkWidget* home_btn = make_btn("⌂", "accent-text");
        g_signal_connect(home_btn, "clicked", G_CALLBACK(+[](GtkButton*, gpointer d) {
            static_cast<InkpadApp*>(d)->go_home();
        }), this);
        gtk_box_pack_start(GTK_BOX(topbar_), home_btn, FALSE, FALSE, 0);

        nvim_badge_btn_ = make_btn("⇣ nvim", "chip");
        g_signal_connect(nvim_badge_btn_, "clicked", G_CALLBACK(+[](GtkButton* b, gpointer d) {
            static_cast<InkpadApp*>(d)->show_exports_popover(GTK_WIDGET(b));
        }), this);
        gtk_box_pack_start(GTK_BOX(topbar_), nvim_badge_btn_, FALSE, FALSE, 0);

        GtkWidget* tab_sc = gtk_scrolled_window_new(nullptr, nullptr);
        gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(tab_sc), GTK_POLICY_AUTOMATIC, GTK_POLICY_NEVER);
        gtk_widget_set_hexpand(tab_sc, TRUE);
        tabs_box_ = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 5);
        gtk_container_add(GTK_CONTAINER(tab_sc), tabs_box_);
        gtk_box_pack_start(GTK_BOX(topbar_), tab_sc, TRUE, TRUE, 0);

        GtkWidget* plus_btn = make_btn("+", "accent-text");
        g_signal_connect(plus_btn, "clicked", G_CALLBACK(+[](GtkButton*, gpointer d) {
            static_cast<InkpadApp*>(d)->open_file_explorer();
        }), this);
        gtk_box_pack_start(GTK_BOX(topbar_), plus_btn, FALSE, FALSE, 0);

        // Mode buttons: [ PDF | Split | Pad ] matching left/top = PDF, right/bottom = Pad
        mode_pdf_btn_ = make_btn("▤");
        mode_split_btn_ = make_btn("◫");
        mode_pad_btn_ = make_btn("✎");
        g_signal_connect(mode_pdf_btn_, "clicked", G_CALLBACK(+[](GtkButton*, gpointer d) {
            static_cast<InkpadApp*>(d)->set_mode("pdf");
        }), this);
        g_signal_connect(mode_split_btn_, "clicked", G_CALLBACK(+[](GtkButton*, gpointer d) {
            static_cast<InkpadApp*>(d)->set_mode("split");
        }), this);
        g_signal_connect(mode_pad_btn_, "clicked", G_CALLBACK(+[](GtkButton*, gpointer d) {
            static_cast<InkpadApp*>(d)->set_mode("pad");
        }), this);
        gtk_box_pack_start(GTK_BOX(topbar_), mode_pdf_btn_, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(topbar_), mode_split_btn_, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(topbar_), mode_pad_btn_, FALSE, FALSE, 0);

        voice_btn_ = make_btn("♩");
        g_signal_connect(voice_btn_, "clicked", G_CALLBACK(+[](GtkButton*, gpointer d) {
            auto* self = static_cast<InkpadApp*>(d);
            self->st_.voice_on = !self->st_.voice_on;
            self->sync_ui_state();
            save_app_state(self->st_);
        }), this);
        gtk_box_pack_start(GTK_BOX(topbar_), voice_btn_, FALSE, FALSE, 0);

        fb_btn_ = make_btn("●");
        g_signal_connect(fb_btn_, "clicked", G_CALLBACK(+[](GtkButton* b, gpointer d) {
            static_cast<InkpadApp*>(d)->show_feedback_popover(GTK_WIDGET(b));
        }), this);
        gtk_box_pack_start(GTK_BOX(topbar_), fb_btn_, FALSE, FALSE, 0);

        GtkWidget* zen_btn = make_btn("⛶");
        g_signal_connect(zen_btn, "clicked", G_CALLBACK(+[](GtkButton*, gpointer d) {
            static_cast<InkpadApp*>(d)->set_zen(true);
        }), this);
        gtk_box_pack_start(GTK_BOX(topbar_), zen_btn, FALSE, FALSE, 0);

        gtk_box_pack_start(GTK_BOX(work_vbox), topbar_, FALSE, FALSE, 0);

        // ---- Panes area (top peek + paned + bottom peek) ----
        panes_vbox_ = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
        gtk_widget_set_hexpand(panes_vbox_, TRUE);
        gtk_widget_set_vexpand(panes_vbox_, TRUE);
        gtk_box_pack_start(GTK_BOX(work_vbox), panes_vbox_, TRUE, TRUE, 0);

        // Top peek bar (shown in Pad-only mode to bring PDF back)
        top_peek_btn_ = gtk_button_new();
        add_class(top_peek_btn_, "peek-bar");
        top_peek_lbl_ = gtk_label_new("─── ▤ PDF · tap to split ───");
        gtk_container_add(GTK_CONTAINER(top_peek_btn_), top_peek_lbl_);
        g_signal_connect(top_peek_btn_, "clicked", G_CALLBACK(+[](GtkButton*, gpointer d) {
            static_cast<InkpadApp*>(d)->restore_split();
        }), this);
        gtk_box_pack_start(GTK_BOX(panes_vbox_), top_peek_btn_, FALSE, FALSE, 0);

        // Paned: child1 = PDF (left in landscape, top in portrait), child2 = Pad (right in landscape, bottom in portrait)
        paned_ = gtk_paned_new(GTK_ORIENTATION_HORIZONTAL);
        gtk_widget_set_hexpand(paned_, TRUE);
        gtk_widget_set_vexpand(paned_, TRUE);
        gtk_box_pack_start(GTK_BOX(panes_vbox_), paned_, TRUE, TRUE, 0);

        g_signal_connect(paned_, "notify::position", G_CALLBACK(+[](GObject*, GParamSpec*, gpointer d) {
            static_cast<InkpadApp*>(d)->on_paned_moved();
        }), this);
        g_signal_connect(paned_, "button-release-event", G_CALLBACK(+[](GtkWidget*, GdkEventButton*, gpointer d) -> gboolean {
            static_cast<InkpadApp*>(d)->on_paned_released();
            return FALSE;
        }), this);

        // PDF container (child 1: LEFT in landscape, TOP in portrait)
        pdf_view_ = std::make_unique<PdfView>();
        pdf_view_->on_request_mode = [this](const std::string& m) {
            if (m == "pdf") set_mode("pdf");
            else if (m == "split" && eff_mode() == "pdf" && !st_.pad_path.empty()) restore_split();
        };
        pdf_view_->on_page_changed = [this](double pg) {
            if (!st_.pdf_path.empty()) st_.pdf_pos[st_.pdf_path] = pg;
        };
        pdf_wrap_ = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
        gtk_box_pack_start(GTK_BOX(pdf_wrap_), pdf_view_->widget(), TRUE, TRUE, 0);
        gtk_paned_pack1(GTK_PANED(paned_), pdf_wrap_, TRUE, TRUE);

        // Pad container (child 2: RIGHT in landscape, BOTTOM in portrait)
        pad_wrap_ = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
        build_pad_pane();
        gtk_paned_pack2(GTK_PANED(paned_), pad_wrap_, TRUE, TRUE);

        // Bottom peek bar (shown in PDF-only mode to bring Pad back)
        bottom_peek_btn_ = gtk_button_new();
        add_class(bottom_peek_btn_, "peek-bar");
        bottom_peek_lbl_ = gtk_label_new("─── ✎ drawing · tap to split ───");
        gtk_container_add(GTK_CONTAINER(bottom_peek_btn_), bottom_peek_lbl_);
        g_signal_connect(bottom_peek_btn_, "clicked", G_CALLBACK(+[](GtkButton*, gpointer d) {
            static_cast<InkpadApp*>(d)->restore_split();
        }), this);
        gtk_box_pack_start(GTK_BOX(panes_vbox_), bottom_peek_btn_, FALSE, FALSE, 0);

        build_zen_rail();

        gtk_stack_add_named(GTK_STACK(main_stack_), work_overlay_, "work");
    }

    void build_pad_pane() {
        padbar_ = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
        add_class(padbar_, "padbar");

        GtkWidget* tools_sc = gtk_scrolled_window_new(nullptr, nullptr);
        gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(tools_sc), GTK_POLICY_AUTOMATIC, GTK_POLICY_NEVER);
        gtk_widget_set_hexpand(tools_sc, TRUE);
        GtkWidget* tools_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
        gtk_container_add(GTK_CONTAINER(tools_sc), tools_row);

        bar_pen_btn_ = make_btn("✎");
        bar_erase_btn_ = make_btn("⌫");
        bar_sel_btn_ = make_btn("⬚");
        GtkWidget* undo_btn = make_btn("↶");

        g_signal_connect(bar_pen_btn_, "clicked", G_CALLBACK(+[](GtkButton*, gpointer d) {
            static_cast<InkpadApp*>(d)->select_tool(Tool::Pen);
        }), this);
        g_signal_connect(bar_erase_btn_, "clicked", G_CALLBACK(+[](GtkButton*, gpointer d) {
            static_cast<InkpadApp*>(d)->select_tool(Tool::Erase);
        }), this);
        g_signal_connect(bar_sel_btn_, "clicked", G_CALLBACK(+[](GtkButton*, gpointer d) {
            static_cast<InkpadApp*>(d)->select_tool(Tool::Select);
        }), this);
        g_signal_connect(undo_btn, "clicked", G_CALLBACK(+[](GtkButton*, gpointer d) {
            static_cast<InkpadApp*>(d)->pad_view_->undo();
        }), this);

        gtk_box_pack_start(GTK_BOX(tools_row), bar_pen_btn_, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(tools_row), bar_erase_btn_, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(tools_row), bar_sel_btn_, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(tools_row), undo_btn, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(tools_row), gtk_separator_new(GTK_ORIENTATION_VERTICAL), FALSE, FALSE, 2);

        for (const auto& c : PEN_COLORS) {
            GtkWidget* dot = make_color_dot(c);
            gtk_widget_set_valign(dot, GTK_ALIGN_CENTER);
            bar_color_btns_[c] = dot;
            gtk_box_pack_start(GTK_BOX(tools_row), dot, FALSE, FALSE, 2);
        }
        gtk_box_pack_start(GTK_BOX(tools_row), gtk_separator_new(GTK_ORIENTATION_VERTICAL), FALSE, FALSE, 2);

        for (int w : {2, 3, 6}) {
            std::string lbl = w == 2 ? "•" : (w == 3 ? "●" : "⬤");
            GtkWidget* wb = make_btn(lbl);
            bar_width_btns_[w] = wb;
            connect_clicked(wb, [this, w]() { select_width(w); });
            gtk_box_pack_start(GTK_BOX(tools_row), wb, FALSE, FALSE, 0);
        }

        bar_grid_btn_ = make_btn("#");
        g_signal_connect(bar_grid_btn_, "clicked", G_CALLBACK(+[](GtkButton*, gpointer d) {
            static_cast<InkpadApp*>(d)->cycle_grid();
        }), this);
        gtk_box_pack_start(GTK_BOX(tools_row), bar_grid_btn_, FALSE, FALSE, 0);

        bar_smooth_btn_ = make_btn("~1");
        gtk_widget_set_tooltip_text(bar_smooth_btn_, "Pen smoothing: off / crisp / silky");
        g_signal_connect(bar_smooth_btn_, "clicked", G_CALLBACK(+[](GtkButton*, gpointer d) {
            static_cast<InkpadApp*>(d)->cycle_smooth();
        }), this);
        gtk_box_pack_start(GTK_BOX(tools_row), bar_smooth_btn_, FALSE, FALSE, 0);

        bar_del_sel_btn_ = make_btn("⌫ 0", "danger-text");
        g_signal_connect(bar_del_sel_btn_, "clicked", G_CALLBACK(+[](GtkButton*, gpointer d) {
            static_cast<InkpadApp*>(d)->pad_view_->delete_selection();
        }), this);
        gtk_box_pack_start(GTK_BOX(tools_row), bar_del_sel_btn_, FALSE, FALSE, 0);

        gtk_box_pack_start(GTK_BOX(padbar_), tools_sc, TRUE, TRUE, 0);

        GtkWidget* jev_btn = make_btn("✦", "accent-text");
        g_signal_connect(jev_btn, "clicked", G_CALLBACK(+[](GtkButton* b, gpointer d) {
            static_cast<InkpadApp*>(d)->show_jev_popover(GTK_WIDGET(b));
        }), this);
        gtk_box_pack_start(GTK_BOX(padbar_), jev_btn, FALSE, FALSE, 0);

        GtkWidget* more_btn = make_btn("≡");
        g_signal_connect(more_btn, "clicked", G_CALLBACK(+[](GtkButton* b, gpointer d) {
            static_cast<InkpadApp*>(d)->show_more_popover(GTK_WIDGET(b));
        }), this);
        gtk_box_pack_start(GTK_BOX(padbar_), more_btn, FALSE, FALSE, 0);

        gtk_box_pack_start(GTK_BOX(pad_wrap_), padbar_, FALSE, FALSE, 0);

        // Pad canvas + floating ZoomChip
        GtkWidget* pad_overlay = gtk_overlay_new();
        gtk_widget_set_hexpand(pad_overlay, TRUE);
        gtk_widget_set_vexpand(pad_overlay, TRUE);

        pad_view_ = std::make_unique<PadView>();
        pad_view_->set_pen_color(st_.pen_color);
        pad_view_->set_pen_width(st_.pen_width);
        pad_view_->set_grid(st_.grid);
        pad_view_->set_smooth_level(st_.smooth_level);

        pad_view_->on_stroke_added = [this](const Stroke& s) {
            if (st_.pad_path.empty()) return;
            run_async_cmd({"python3", ink_script(), "add", st_.pad_path, serialize_stroke_json(s)});
        };
        pad_view_->on_strokes_deleted = [this](const std::vector<int64_t>& ids) {
            if (st_.pad_path.empty() || ids.empty()) return;
            std::ostringstream ss;
            for (size_t i = 0; i < ids.size(); ++i) {
                if (i) ss << ",";
                ss << ids[i];
            }
            run_async_cmd({"python3", ink_script(), "del", st_.pad_path, ss.str()});
        };
        pad_view_->on_strokes_moved = [this](const std::vector<int64_t>& ids, double dx, double dy) {
            if (st_.pad_path.empty() || ids.empty()) return;
            std::ostringstream ss;
            for (size_t i = 0; i < ids.size(); ++i) {
                if (i) ss << ",";
                ss << ids[i];
            }
            char bdx[32], bdy[32];
            std::snprintf(bdx, sizeof(bdx), "%.1f", dx);
            std::snprintf(bdy, sizeof(bdy), "%.1f", dy);
            run_async_cmd({"python3", ink_script(), "move", st_.pad_path, ss.str(), bdx, bdy});
        };
        pad_view_->on_toggle_zen = [this]() { set_zen(!st_.zen); };
        pad_view_->on_zoom_changed = [this](double z) { update_zoom_chip(z); };
        pad_view_->on_selection_changed = [this](size_t n) { update_selection_btns(n); };

        gtk_container_add(GTK_CONTAINER(pad_overlay), pad_view_->widget());

        zoom_chip_ = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
        add_class(zoom_chip_, "zoom-chip");
        gtk_widget_set_halign(zoom_chip_, GTK_ALIGN_START);
        gtk_widget_set_valign(zoom_chip_, GTK_ALIGN_END);
        gtk_widget_set_margin_start(zoom_chip_, 10);
        gtk_widget_set_margin_bottom(zoom_chip_, 10);

        GtkWidget* z_out = make_btn("−");
        zoom_pct_btn_ = make_btn("100%");
        GtkWidget* z_in = make_btn("+");
        g_signal_connect(z_out, "clicked", G_CALLBACK(+[](GtkButton*, gpointer d) {
            static_cast<InkpadApp*>(d)->pad_view_->step_zoom(1.0 / 1.25);
        }), this);
        g_signal_connect(zoom_pct_btn_, "clicked", G_CALLBACK(+[](GtkButton*, gpointer d) {
            static_cast<InkpadApp*>(d)->pad_view_->zoom_fit_or_reset();
        }), this);
        g_signal_connect(z_in, "clicked", G_CALLBACK(+[](GtkButton*, gpointer d) {
            static_cast<InkpadApp*>(d)->pad_view_->step_zoom(1.25);
        }), this);
        gtk_box_pack_start(GTK_BOX(zoom_chip_), z_out, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(zoom_chip_), zoom_pct_btn_, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(zoom_chip_), z_in, FALSE, FALSE, 0);

        gtk_overlay_add_overlay(GTK_OVERLAY(pad_overlay), zoom_chip_);
        gtk_box_pack_start(GTK_BOX(pad_wrap_), pad_overlay, TRUE, TRUE, 0);
    }

    void build_zen_rail() {
        zen_rail_ = gtk_box_new(GTK_ORIENTATION_VERTICAL, 3);
        add_class(zen_rail_, "zen-rail");
        gtk_widget_set_halign(zen_rail_, GTK_ALIGN_END);
        gtk_widget_set_valign(zen_rail_, GTK_ALIGN_START);
        gtk_widget_set_margin_end(zen_rail_, 10);
        gtk_widget_set_margin_top(zen_rail_, 42);

        GtkWidget* z_tabs = make_btn("☰");
        g_signal_connect(z_tabs, "clicked", G_CALLBACK(+[](GtkButton* b, gpointer d) {
            static_cast<InkpadApp*>(d)->show_zen_tabs_popover(GTK_WIDGET(b));
        }), this);
        gtk_box_pack_start(GTK_BOX(zen_rail_), z_tabs, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(zen_rail_), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL), FALSE, FALSE, 2);

        zen_pad_tools_box_ = gtk_box_new(GTK_ORIENTATION_VERTICAL, 3);
        zen_pen_btn_ = make_btn("✎");
        zen_erase_btn_ = make_btn("⌫");
        zen_sel_btn_ = make_btn("⬚");
        GtkWidget* z_undo = make_btn("↶");
        zen_del_sel_btn_ = make_btn("⌫0", "danger-text");

        g_signal_connect(zen_pen_btn_, "clicked", G_CALLBACK(+[](GtkButton*, gpointer d) {
            static_cast<InkpadApp*>(d)->select_tool(Tool::Pen);
        }), this);
        g_signal_connect(zen_erase_btn_, "clicked", G_CALLBACK(+[](GtkButton*, gpointer d) {
            static_cast<InkpadApp*>(d)->select_tool(Tool::Erase);
        }), this);
        g_signal_connect(zen_sel_btn_, "clicked", G_CALLBACK(+[](GtkButton*, gpointer d) {
            static_cast<InkpadApp*>(d)->select_tool(Tool::Select);
        }), this);
        g_signal_connect(z_undo, "clicked", G_CALLBACK(+[](GtkButton*, gpointer d) {
            static_cast<InkpadApp*>(d)->pad_view_->undo();
        }), this);
        g_signal_connect(zen_del_sel_btn_, "clicked", G_CALLBACK(+[](GtkButton*, gpointer d) {
            static_cast<InkpadApp*>(d)->pad_view_->delete_selection();
        }), this);

        gtk_box_pack_start(GTK_BOX(zen_pad_tools_box_), zen_pen_btn_, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(zen_pad_tools_box_), zen_erase_btn_, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(zen_pad_tools_box_), zen_sel_btn_, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(zen_pad_tools_box_), z_undo, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(zen_pad_tools_box_), zen_del_sel_btn_, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(zen_pad_tools_box_), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL), FALSE, FALSE, 2);

        for (const auto& c : PEN_COLORS) {
            GtkWidget* dot = make_color_dot(c);
            gtk_widget_set_halign(dot, GTK_ALIGN_CENTER);
            zen_color_btns_[c] = dot;
            gtk_box_pack_start(GTK_BOX(zen_pad_tools_box_), dot, FALSE, FALSE, 2);
        }
        gtk_box_pack_start(GTK_BOX(zen_pad_tools_box_), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL), FALSE, FALSE, 2);
        gtk_box_pack_start(GTK_BOX(zen_rail_), zen_pad_tools_box_, FALSE, FALSE, 0);

        GtkWidget* z_fb = make_btn("●");
        g_signal_connect(z_fb, "clicked", G_CALLBACK(+[](GtkButton* b, gpointer d) {
            static_cast<InkpadApp*>(d)->show_feedback_popover(GTK_WIDGET(b));
        }), this);
        gtk_box_pack_start(GTK_BOX(zen_rail_), z_fb, FALSE, FALSE, 0);

        zen_voice_btn_ = make_btn("♩");
        g_signal_connect(zen_voice_btn_, "clicked", G_CALLBACK(+[](GtkButton*, gpointer d) {
            auto* self = static_cast<InkpadApp*>(d);
            self->st_.voice_on = !self->st_.voice_on;
            self->sync_ui_state();
            save_app_state(self->st_);
        }), this);
        gtk_box_pack_start(GTK_BOX(zen_rail_), zen_voice_btn_, FALSE, FALSE, 0);

        zen_nvim_btn_ = make_btn("⇣");
        g_signal_connect(zen_nvim_btn_, "clicked", G_CALLBACK(+[](GtkButton* b, gpointer d) {
            static_cast<InkpadApp*>(d)->show_exports_popover(GTK_WIDGET(b));
        }), this);
        gtk_box_pack_start(GTK_BOX(zen_rail_), zen_nvim_btn_, FALSE, FALSE, 0);

        zen_export_btn_ = make_btn("⇪");
        g_signal_connect(zen_export_btn_, "clicked", G_CALLBACK(+[](GtkButton* b, gpointer d) {
            static_cast<InkpadApp*>(d)->show_export_popover(GTK_WIDGET(b));
        }), this);
        gtk_box_pack_start(GTK_BOX(zen_rail_), zen_export_btn_, FALSE, FALSE, 0);

        GtkWidget* z_exit = make_btn("⤡");
        g_signal_connect(z_exit, "clicked", G_CALLBACK(+[](GtkButton*, gpointer d) {
            static_cast<InkpadApp*>(d)->set_zen(false);
        }), this);
        gtk_box_pack_start(GTK_BOX(zen_rail_), z_exit, FALSE, FALSE, 0);

        gtk_overlay_add_overlay(GTK_OVERLAY(work_overlay_), zen_rail_);
    }

    void build_file_explorer_overlay() {
        fx_backdrop_ = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
        gtk_widget_set_hexpand(fx_backdrop_, TRUE);
        gtk_widget_set_vexpand(fx_backdrop_, TRUE);
        gtk_widget_set_margin_start(fx_backdrop_, 16);
        gtk_widget_set_margin_end(fx_backdrop_, 16);
        gtk_widget_set_margin_top(fx_backdrop_, 24);
        gtk_widget_set_margin_bottom(fx_backdrop_, 24);

        GtkWidget* card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
        add_class(card, "fx-overlay");
        gtk_box_pack_start(GTK_BOX(fx_backdrop_), card, TRUE, TRUE, 0);

        // Header
        GtkWidget* hdr = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        GtkWidget* title = gtk_label_new("open");
        gtk_widget_set_halign(title, GTK_ALIGN_START);
        gtk_box_pack_start(GTK_BOX(hdr), title, TRUE, TRUE, 0);

        GtkWidget* phone_pick = make_btn("phone…", "accent-text");
        g_signal_connect(phone_pick, "clicked", G_CALLBACK(+[](GtkButton*, gpointer d) {
            auto* self = static_cast<InkpadApp*>(d);
            spawn_detached({"python3", owlfs_script(), "pick", home_dir() + "/Downloads",
                            "--out", picked_file()});
            self->show_toast("waiting for Android file picker…");
        }), this);
        GtkWidget* close_btn = make_btn("✕");
        g_signal_connect(close_btn, "clicked", G_CALLBACK(+[](GtkButton*, gpointer d) {
            static_cast<InkpadApp*>(d)->close_file_explorer();
        }), this);
        gtk_box_pack_start(GTK_BOX(hdr), phone_pick, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(hdr), close_btn, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(card), hdr, FALSE, FALSE, 0);

        // ✦ ask claude bar
        GtkWidget* ask_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
        GtkWidget* star = gtk_label_new("✦");
        add_class(star, "accent");
        fx_ask_entry_ = gtk_entry_new();
        gtk_entry_set_placeholder_text(GTK_ENTRY(fx_ask_entry_),
            "ask claude: find a note, a pdf page, a drawing… or rename");
        g_signal_connect(fx_ask_entry_, "activate", G_CALLBACK(+[](GtkEntry*, gpointer d) {
            static_cast<InkpadApp*>(d)->submit_ask_claude();
        }), this);
        fx_ask_clear_btn_ = make_btn("✕");
        g_signal_connect(fx_ask_clear_btn_, "clicked", G_CALLBACK(+[](GtkButton*, gpointer d) {
            auto* self = static_cast<InkpadApp*>(d);
            self->ask_on_ = false;
            gtk_entry_set_text(GTK_ENTRY(self->fx_ask_entry_), "");
            gtk_widget_hide(self->fx_ask_clear_btn_);
            self->refresh_fx_dir();
        }), this);
        fx_phone_btn_ = make_btn(st_.ask_phone ? "📱 on" : "📱 off", "chip");
        set_class(fx_phone_btn_, "active", st_.ask_phone);
        g_signal_connect(fx_phone_btn_, "clicked", G_CALLBACK(+[](GtkButton*, gpointer d) {
            auto* self = static_cast<InkpadApp*>(d);
            self->st_.ask_phone = !self->st_.ask_phone;
            gtk_button_set_label(GTK_BUTTON(self->fx_phone_btn_), self->st_.ask_phone ? "📱 on" : "📱 off");
            set_class(self->fx_phone_btn_, "active", self->st_.ask_phone);
            save_app_state(self->st_);
        }), this);
        gtk_box_pack_start(GTK_BOX(ask_row), star, FALSE, FALSE, 2);
        gtk_box_pack_start(GTK_BOX(ask_row), fx_ask_entry_, TRUE, TRUE, 0);
        gtk_box_pack_start(GTK_BOX(ask_row), fx_ask_clear_btn_, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(ask_row), fx_phone_btn_, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(card), ask_row, FALSE, FALSE, 0);

        // Roots strip
        GtkWidget* rsc = gtk_scrolled_window_new(nullptr, nullptr);
        gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(rsc), GTK_POLICY_AUTOMATIC, GTK_POLICY_NEVER);
        fx_roots_box_ = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
        gtk_container_add(GTK_CONTAINER(rsc), fx_roots_box_);
        gtk_box_pack_start(GTK_BOX(card), rsc, FALSE, FALSE, 0);

        // Path bar
        GtkWidget* path_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
        fx_up_btn_ = make_btn("↑", "accent-text");
        g_signal_connect(fx_up_btn_, "clicked", G_CALLBACK(+[](GtkButton*, gpointer d) {
            auto* self = static_cast<InkpadApp*>(d);
            if (!self->fx_parent_.empty()) {
                self->st_.fx_dir = self->fx_parent_;
                self->refresh_fx_dir();
            }
        }), this);
        fx_path_lbl_ = gtk_label_new(st_.fx_dir.c_str());
        add_class(fx_path_lbl_, "muted");
        gtk_label_set_ellipsize(GTK_LABEL(fx_path_lbl_), PANGO_ELLIPSIZE_MIDDLE);
        gtk_widget_set_halign(fx_path_lbl_, GTK_ALIGN_START);
        gtk_box_pack_start(GTK_BOX(path_row), fx_up_btn_, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(path_row), fx_path_lbl_, TRUE, TRUE, 0);
        gtk_box_pack_start(GTK_BOX(card), path_row, FALSE, FALSE, 0);

        // Scrollable file / ask results list
        GtkWidget* lsc = gtk_scrolled_window_new(nullptr, nullptr);
        gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(lsc), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
        gtk_widget_set_vexpand(lsc, TRUE);
        fx_list_box_ = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
        gtk_container_add(GTK_CONTAINER(lsc), fx_list_box_);
        gtk_box_pack_start(GTK_BOX(card), lsc, TRUE, TRUE, 0);

        gtk_overlay_add_overlay(GTK_OVERLAY(root_overlay_), fx_backdrop_);
    }

    void build_toast_overlay() {
        toast_btn_ = gtk_button_new();
        add_class(toast_btn_, "toast-pill");
        gtk_widget_set_halign(toast_btn_, GTK_ALIGN_CENTER);
        gtk_widget_set_valign(toast_btn_, GTK_ALIGN_END);
        gtk_widget_set_margin_bottom(toast_btn_, 24);
        toast_lbl_ = gtk_label_new("");
        gtk_label_set_line_wrap(GTK_LABEL(toast_lbl_), TRUE);
        gtk_label_set_max_width_chars(GTK_LABEL(toast_lbl_), 64);
        gtk_container_add(GTK_CONTAINER(toast_btn_), toast_lbl_);
        g_signal_connect(toast_btn_, "clicked", G_CALLBACK(+[](GtkButton*, gpointer d) {
            auto* self = static_cast<InkpadApp*>(d);
            gtk_widget_hide(self->toast_btn_);
        }), this);
        gtk_overlay_add_overlay(GTK_OVERLAY(root_overlay_), toast_btn_);
    }

    void show_toast(const std::string& msg, int duration_ms = 4500) {
        if (toast_timer_) { g_source_remove(toast_timer_); toast_timer_ = 0; }
        gtk_label_set_text(GTK_LABEL(toast_lbl_), msg.c_str());
        gtk_label_set_text(GTK_LABEL(home_toast_lbl_), msg.c_str());
        gtk_widget_show_all(toast_btn_);
        if (duration_ms > 0) {
            toast_timer_ = g_timeout_add(duration_ms, [](gpointer d) -> gboolean {
                auto* self = static_cast<InkpadApp*>(d);
                self->toast_timer_ = 0;
                gtk_widget_hide(self->toast_btn_);
                return G_SOURCE_REMOVE;
            }, this);
        }
    }

    // ---- File monitors for exports.json, result.json, ask.json, picked.json ----
    void watch_file(const std::string& path, std::function<void()> cb) {
        try { fs::create_directories(fs::path(path).parent_path()); } catch (...) {}
        GFile* gf = g_file_new_for_path(path.c_str());
        GError* err = nullptr;
        GFileMonitor* mon = g_file_monitor_file(gf, G_FILE_MONITOR_NONE, nullptr, &err);
        g_object_unref(gf);
        if (err) { g_error_free(err); return; }
        if (!mon) return;
        auto* fn = new std::function<void()>(std::move(cb));
        g_signal_connect(mon, "changed", G_CALLBACK(+[](GFileMonitor*, GFile*, GFile*, GFileMonitorEvent ev, gpointer d) {
            if (ev == G_FILE_MONITOR_EVENT_CHANGED || ev == G_FILE_MONITOR_EVENT_CREATED ||
                ev == G_FILE_MONITOR_EVENT_CHANGES_DONE_HINT || ev == G_FILE_MONITOR_EVENT_MOVED_IN) {
                (*static_cast<std::function<void()>*>(d))();
            }
        }), fn);
        monitors_.push_back(mon);
    }

    void setup_monitors() {
        // Seed timestamps so existing files don't re-trigger on startup
        ExportItem dummy;
        exports_ = read_exports(&last_export_at_, &dummy);
        {
            std::string raw = read_file_str(result_file());
            if (cJSON* r = cJSON_Parse(raw.c_str())) { last_result_t_ = json_num(r, "t", 0.0); cJSON_Delete(r); }
        }
        {
            std::string raw = read_file_str(picked_file());
            if (cJSON* r = cJSON_Parse(raw.c_str())) { last_picked_t_ = json_num(r, "t", 0.0); cJSON_Delete(r); }
        }

        watch_file(exports_file(), [this]() { on_exports_changed(); });
        watch_file(result_file(), [this]() { on_result_changed(); });
        watch_file(ask_file(), [this]() { on_ask_changed(); });
        watch_file(picked_file(), [this]() { on_picked_changed(); });
    }

    void load_initial_data() {
        refresh_exports_ui();
        refresh_recent();
        if (!st_.pad_path.empty()) load_pad_file(st_.pad_path);
        if (!st_.pdf_path.empty()) load_pdf_file(st_.pdf_path);
        if (!pending_open_.empty()) {
            open_file(pending_open_);
            pending_open_.clear();
        }
        sync_ui_state();
    }

    void on_exports_changed() {
        int64_t new_at = 0;
        ExportItem last;
        exports_ = read_exports(&new_at, &last);
        refresh_exports_ui();
        if (new_at > last_export_at_ && !last.path.empty()) {
            last_export_at_ = new_at;
            if (last.path == st_.pdf_path) {
                pdf_view_->reload();
                if (st_.mode == "pad") st_.mode = "split";
                st_.view = "work";
                sync_ui_state();
            } else {
                open_file(last.path);
            }
            show_toast("⇣ " + last.name + " from nvim");
        }
    }

    void on_result_changed() {
        std::string raw = read_file_str(result_file());
        if (raw.empty()) return;
        cJSON* d = cJSON_Parse(raw.c_str());
        if (!d) return;
        double t = json_num(d, "t", 0.0);
        if (t <= last_result_t_) { cJSON_Delete(d); return; }
        last_result_t_ = t;

        std::string op = json_str(d, "op");
        bool ok = json_bool(d, "ok", false);
        if (op == "new") {
            if (ok) {
                open_file(json_str(d, "path"));
                std::string by = json_str(d, "by");
                if (by == "jev") {
                    show_toast("✦ " + short_dir_label(json_str(d, "folder")) + " · " + json_str(d, "why"));
                } else {
                    show_toast("✦ jev names and files it once you've drawn");
                }
            } else {
                show_toast("couldn't create drawing: " + json_str(d, "error"));
            }
        } else if (op == "feedback") {
            show_toast(ok ? ("✦ " + json_str(d, "text")) : ("feedback error: " + json_str(d, "error")), 9000);
        } else if (op == "image") {
            if (ok) {
                std::string p = json_str(d, "path");
                bool shared = json_bool(d, "shared", false);
                show_toast(shared ? ("⇪ sharing " + fs::path(p).filename().string())
                                  : ("⇪ saved " + short_dir_label(p)));
            } else {
                show_toast("export failed: " + json_str(d, "error"));
            }
        } else if (op == "refile") {
            if (ok && json_bool(d, "moved", false)) {
                std::string old_p = json_str(d, "old");
                std::string new_p = json_str(d, "path");
                std::string nm = base_name_clean(new_p);
                for (auto& tb : st_.tabs) {
                    if (tb.path == old_p) { tb.path = new_p; tb.name = nm; }
                }
                if (st_.pad_path == old_p) st_.pad_path = new_p;
                sync_ui_state();
                save_app_state(st_);
                show_toast("✦ " + nm + " → " + short_dir_label(json_str(d, "folder")));
            } else if (!json_bool(d, "skip", false)) {
                show_toast("jev couldn't file it: " + json_str(d, "error"));
            }
        }
        cJSON_Delete(d);
    }

    void on_ask_changed() {
        if (!ask_on_) return;
        AskResult r = read_ask_result();
        if (r.t <= ask_t_) return;
        if (r.state == "done" && !r.renamed.empty()) {
            for (const auto& rn : r.renamed) {
                std::string nm = base_name_clean(rn.second);
                for (auto& tb : st_.tabs) {
                    if (tb.path == rn.first) { tb.path = rn.second; tb.name = nm; }
                }
                if (st_.pad_path == rn.first) st_.pad_path = rn.second;
                if (st_.pdf_path == rn.first) st_.pdf_path = rn.second;
            }
            sync_ui_state();
            save_app_state(st_);
            show_toast("✦ renamed " + std::to_string(r.renamed.size()));
        }
        render_ask_results(r);
    }

    void on_picked_changed() {
        std::string raw = read_file_str(picked_file());
        if (raw.empty()) return;
        cJSON* root = cJSON_Parse(raw.c_str());
        if (!root) return;
        double t = json_num(root, "t", 0.0);
        if (t > last_picked_t_) {
            last_picked_t_ = t;
            cJSON* paths = cJSON_GetObjectItemCaseSensitive(root, "paths");
            if (cJSON_IsArray(paths) && cJSON_GetArraySize(paths) > 0) {
                cJSON* p0 = cJSON_GetArrayItem(paths, 0);
                if (cJSON_IsString(p0) && p0->valuestring) {
                    close_file_explorer();
                    open_file(p0->valuestring);
                }
            }
        }
        cJSON_Delete(root);
    }

    // ---- Core actions ----
    void maybe_auto_refile(const std::string& old_pad) {
        if (old_pad.empty() || old_pad == deleting_path_) return;
        std::string fn = fs::path(old_pad).filename().string();
        if (fn.rfind("untitled-", 0) == 0) {
            run_async_cmd({"python3", ink_script(), "refile", old_pad,
                           "--context", st_.pdf_path, "--auto"});
        }
    }

    void save_current_pdf_pos() {
        if (!st_.pdf_path.empty() && pdf_view_) {
            st_.pdf_pos[st_.pdf_path] = pdf_view_->current_page();
        }
    }

    void load_pad_file(const std::string& path) {
        if (path.empty()) {
            pad_view_->set_strokes({});
            return;
        }
        pad_view_->set_strokes(load_strokes_native(path));
    }

    void load_pdf_file(const std::string& path) {
        if (path.empty()) {
            pdf_view_->open("", 0.0);
            return;
        }
        double pos = 0.0;
        auto it = st_.pdf_pos.find(path);
        if (it != st_.pdf_pos.end()) pos = it->second;
        pdf_view_->open(path, pos);
        run_async_cmd({"python3", ink_script(), "touch", path});
    }

    void open_file(const std::string& path) {
        if (path.empty()) return;
        bool is_pdf = ends_with_ci(path, ".pdf");
        std::string nm = base_name_clean(path);
        bool exists = false;
        for (const auto& t : st_.tabs) {
            if (t.path == path) { exists = true; break; }
        }
        if (!exists) {
            st_.tabs.push_back({is_pdf ? "pdf" : "pad", path, nm});
        }
        if (is_pdf) {
            save_current_pdf_pos();
            st_.pdf_path = path;
            if (st_.mode == "pad") st_.mode = "split";
            load_pdf_file(path);
        } else {
            if (st_.pad_path != path) maybe_auto_refile(st_.pad_path);
            st_.pad_path = path;
            if (st_.mode == "pdf") st_.mode = "split";
            load_pad_file(path);
        }
        st_.view = "work";
        close_file_explorer();
        sync_ui_state();
        save_app_state(st_);
    }

    void close_tab(const std::string& path) {
        if (path == st_.pad_path) maybe_auto_refile(path);
        if (path == st_.pdf_path) save_current_pdf_pos();

        st_.tabs.erase(std::remove_if(st_.tabs.begin(), st_.tabs.end(),
            [&](const Tab& t) { return t.path == path; }), st_.tabs.end());

        if (st_.pad_path == path) {
            st_.pad_path.clear();
            for (const auto& t : st_.tabs) if (t.kind == "pad") { st_.pad_path = t.path; break; }
            load_pad_file(st_.pad_path);
        }
        if (st_.pdf_path == path) {
            st_.pdf_path.clear();
            for (const auto& t : st_.tabs) if (t.kind == "pdf") { st_.pdf_path = t.path; break; }
            load_pdf_file(st_.pdf_path);
        }
        if (st_.pad_path.empty() && st_.pdf_path.empty()) st_.view = "home";
        sync_ui_state();
        save_app_state(st_);
    }

    void create_new_drawing() {
        show_toast("✦ creating new drawing…");
        run_async_cmd({"python3", ink_script(), "new", "--context", st_.pdf_path});
    }

    void go_home() {
        maybe_auto_refile(st_.pad_path);
        save_current_pdf_pos();
        st_.view = "home";
        sync_ui_state();
        refresh_recent();
        save_app_state(st_);
    }

    void set_mode(const std::string& m) {
        st_.mode = m;
        sync_ui_state();
        save_app_state(st_);
    }

    void restore_split() {
        st_.mode = "split";
        if (st_.ratio < 0.16 || st_.ratio > 0.86) st_.ratio = 0.55;
        sync_ui_state();
        save_app_state(st_);
    }

    void set_zen(bool z) {
        st_.zen = z;
        sync_ui_state();
        save_app_state(st_);
    }

    void select_tool(Tool t) {
        pad_view_->set_tool(t);
        sync_tool_buttons();
    }

    void select_color(const std::string& c) {
        st_.pen_color = c;
        pad_view_->set_pen_color(c);
        if (pad_view_->tool() != Tool::Pen) pad_view_->set_tool(Tool::Pen);
        sync_tool_buttons();
        save_app_state(st_);
    }

    void select_width(int w) {
        st_.pen_width = (double)w;
        pad_view_->set_pen_width((double)w);
        sync_tool_buttons();
        save_app_state(st_);
    }

    void cycle_grid() {
        st_.grid = (st_.grid == "lines") ? "dots" : (st_.grid == "dots" ? "none" : "lines");
        pad_view_->set_grid(st_.grid);
        sync_tool_buttons();
        save_app_state(st_);
    }

    void cycle_smooth() {
        st_.smooth_level = (st_.smooth_level + 1) % 3;
        pad_view_->set_smooth_level(st_.smooth_level);
        sync_tool_buttons();
        const char* names[] = {"smoothing: off", "smoothing: crisp (1€ + Bézier)", "smoothing: silky (1€ + Bézier)"};
        show_toast(names[st_.smooth_level], 2000);
        save_app_state(st_);
    }

    void update_zoom_chip(double z) {
        char buf[32];
        std::snprintf(buf, sizeof(buf), "%d%%", (int)std::round(z * 100.0));
        gtk_button_set_label(GTK_BUTTON(zoom_pct_btn_), buf);
        bool show = !st_.zen || std::fabs(z - 1.0) > 0.01 || pad_view_->is_animating();
        gtk_widget_set_visible(zoom_chip_, show);
    }

    void update_selection_btns(size_t n) {
        if (n > 0) {
            std::string lbl = "⌫ " + std::to_string(n);
            gtk_button_set_label(GTK_BUTTON(bar_del_sel_btn_), lbl.c_str());
            gtk_button_set_label(GTK_BUTTON(zen_del_sel_btn_), lbl.c_str());
            gtk_widget_show(bar_del_sel_btn_);
            gtk_widget_show(zen_del_sel_btn_);
        } else {
            gtk_widget_hide(bar_del_sel_btn_);
            gtk_widget_hide(zen_del_sel_btn_);
        }
    }

    // ---- Layout & UI sync ----
    void on_window_resize(int w, int h) {
        if (w == last_win_w_ && h == last_win_h_) return;
        last_win_w_ = w; last_win_h_ = h;
        bool now_wide = w > h;
        if (now_wide != wide_) {
            wide_ = now_wide;
            gtk_orientable_set_orientation(GTK_ORIENTABLE(paned_),
                wide_ ? GTK_ORIENTATION_HORIZONTAL : GTK_ORIENTATION_VERTICAL);
            gtk_button_set_label(GTK_BUTTON(mode_split_btn_), wide_ ? "◫" : "⬒");
        }
        apply_paned_ratio();
    }

    void apply_paned_ratio() {
        if (eff_mode() != "split") return;
        int total = wide_ ? gtk_widget_get_allocated_width(paned_) : gtk_widget_get_allocated_height(paned_);
        if (total < 100) total = wide_ ? last_win_w_ : last_win_h_;
        if (total < 100) return;
        // child1 is PDF (1 - ratio), child2 is Pad (ratio)
        int pos = (int)std::round(total * (1.0 - st_.ratio));
        updating_paned_ = true;
        gtk_paned_set_position(GTK_PANED(paned_), std::clamp(pos, 40, total - 40));
        updating_paned_ = false;
    }

    void on_paned_moved() {
        if (updating_paned_ || eff_mode() != "split") return;
        int total = wide_ ? gtk_widget_get_allocated_width(paned_) : gtk_widget_get_allocated_height(paned_);
        if (total < 100) return;
        int pos = gtk_paned_get_position(GTK_PANED(paned_));
        st_.ratio = std::clamp(1.0 - (double)pos / (double)total, 0.04, 0.96);
    }

    void on_paned_released() {
        if (eff_mode() != "split") return;
        if (st_.ratio < 0.14) set_mode("pdf");
        else if (st_.ratio > 0.86) set_mode("pad");
        else save_app_state(st_);
    }

    void sync_tool_buttons() {
        Tool t = pad_view_->tool();
        set_class(bar_pen_btn_, "active", t == Tool::Pen);
        set_class(bar_erase_btn_, "active", t == Tool::Erase);
        set_class(bar_sel_btn_, "active", t == Tool::Select);
        set_class(zen_pen_btn_, "active", t == Tool::Pen);
        set_class(zen_erase_btn_, "active", t == Tool::Erase);
        set_class(zen_sel_btn_, "active", t == Tool::Select);

        for (auto& kv : bar_color_btns_) set_class(kv.second, "selected", kv.first == st_.pen_color);
        for (auto& kv : zen_color_btns_) set_class(kv.second, "selected", kv.first == st_.pen_color);
        for (auto& kv : bar_width_btns_) set_class(kv.second, "active", (int)std::round(st_.pen_width) == kv.first);

        gtk_button_set_label(GTK_BUTTON(bar_grid_btn_),
            st_.grid == "lines" ? "#" : (st_.grid == "dots" ? "∷" : "□"));
        const char* sm[] = {"~0", "~1", "~2"};
        gtk_button_set_label(GTK_BUTTON(bar_smooth_btn_), sm[std::clamp(st_.smooth_level, 0, 2)]);
        update_selection_btns(pad_view_->selection_count());
    }

    void sync_tabs_bar() {
        clear_container(tabs_box_);
        std::string eff = eff_mode();
        for (const auto& t : st_.tabs) {
            GtkWidget* pill = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 2);
            add_class(pill, "tab-pill");
            bool active = (t.path == st_.pad_path && eff != "pdf") || (t.path == st_.pdf_path && eff != "pad");
            set_class(pill, "active", active);

            std::string short_n = t.name.size() > 16 ? t.name.substr(0, 15) + "…" : t.name;
            std::string lbl = (t.kind == "pdf" ? "▤ " : "✎ ") + short_n;
            GtkWidget* b = make_btn(lbl);
            std::string tp = t.path;
            connect_clicked(b, [this, tp]() { open_file(tp); });

            GtkWidget* x = gtk_button_new_with_label("×");
            add_class(x, "tab-close");
            connect_clicked(x, [this, tp]() { close_tab(tp); });

            gtk_box_pack_start(GTK_BOX(pill), b, FALSE, FALSE, 0);
            gtk_box_pack_start(GTK_BOX(pill), x, FALSE, FALSE, 0);
            gtk_box_pack_start(GTK_BOX(tabs_box_), pill, FALSE, FALSE, 0);
        }
        gtk_widget_show_all(tabs_box_);
    }

    void sync_ui_state() {
        bool show_home = (st_.view == "home") || (st_.pad_path.empty() && st_.pdf_path.empty());
        gtk_stack_set_visible_child_name(GTK_STACK(main_stack_), show_home ? "home" : "work");

        // Home hints & back button
        if (!st_.pdf_path.empty()) {
            std::string h = "✦ jev names and files it from what you draw, and ▤ " + base_name_clean(st_.pdf_path);
            gtk_label_set_text(GTK_LABEL(home_hint_lbl_), h.c_str());
        } else {
            gtk_label_set_text(GTK_LABEL(home_hint_lbl_), "✦ jev names and files it from what you draw");
        }
        if (!st_.tabs.empty()) {
            std::string b = "← back to " + std::to_string(st_.tabs.size()) + " open tab" + (st_.tabs.size() == 1 ? "" : "s");
            gtk_button_set_label(GTK_BUTTON(home_back_btn_), b.c_str());
            gtk_widget_show(home_back_btn_);
        } else {
            gtk_widget_hide(home_back_btn_);
        }

        // Work view layout
        std::string eff = eff_mode();
        gtk_widget_set_visible(topbar_, !st_.zen);
        gtk_widget_set_visible(padbar_, !st_.zen);
        gtk_widget_set_visible(zen_rail_, st_.zen);
        gtk_widget_set_visible(zen_pad_tools_box_, eff != "pdf");
        gtk_widget_set_visible(zen_export_btn_, eff != "pdf");

        bool both = !st_.pad_path.empty() && !st_.pdf_path.empty();
        gtk_widget_set_visible(mode_pdf_btn_, both);
        gtk_widget_set_visible(mode_split_btn_, both);
        gtk_widget_set_visible(mode_pad_btn_, both);
        set_class(mode_pdf_btn_, "active", eff == "pdf");
        set_class(mode_split_btn_, "active", eff == "split");
        set_class(mode_pad_btn_, "active", eff == "pad");

        gtk_button_set_label(GTK_BUTTON(voice_btn_), st_.voice_on ? "♪" : "♩");
        gtk_button_set_label(GTK_BUTTON(zen_voice_btn_), st_.voice_on ? "♪" : "♩");
        set_class(voice_btn_, "active", st_.voice_on);
        set_class(zen_voice_btn_, "active", st_.voice_on);

        // Show/hide panes & peek bars
        gtk_widget_set_visible(pdf_wrap_, eff == "split" || eff == "pdf");
        gtk_widget_set_visible(pad_wrap_, eff == "split" || eff == "pad");

        // Top peek bar: in Pad-only mode when PDF exists (PDF lives on top/left)
        if (eff == "pad" && !st_.pdf_path.empty()) {
            std::string lbl = "─── ▤ " + base_name_clean(st_.pdf_path) + " · tap to split ───";
            gtk_label_set_text(GTK_LABEL(top_peek_lbl_), lbl.c_str());
            gtk_widget_show(top_peek_btn_);
        } else {
            gtk_widget_hide(top_peek_btn_);
        }
        // Bottom peek bar: in PDF-only mode when Pad exists (Pad lives on bottom/right)
        if (eff == "pdf" && !st_.pad_path.empty()) {
            std::string lbl = "─── ✎ " + base_name_clean(st_.pad_path) + " · tap to split ───";
            gtk_label_set_text(GTK_LABEL(bottom_peek_lbl_), lbl.c_str());
            gtk_widget_show(bottom_peek_btn_);
        } else {
            gtk_widget_hide(bottom_peek_btn_);
        }

        pdf_view_->set_margin(st_.zen ? 0.0 : 4.0);
        if (eff == "split") {
            g_idle_add([](gpointer d) -> gboolean {
                static_cast<InkpadApp*>(d)->apply_paned_ratio();
                return G_SOURCE_REMOVE;
            }, this);
        }

        sync_tabs_bar();
        sync_tool_buttons();
        update_zoom_chip(pad_view_->zoom());
    }

    // ---- Exports & Recent UI ----
    void refresh_exports_ui() {
        bool has = !exports_.empty();
        gtk_widget_set_visible(nvim_badge_btn_, has);
        gtk_widget_set_visible(zen_nvim_btn_, has);
        gtk_widget_set_visible(home_exports_card_, has);
        if (has) {
            std::string b = exports_.size() > 1 ? ("⇣ " + std::to_string(exports_.size())) : "⇣ nvim";
            gtk_button_set_label(GTK_BUTTON(nvim_badge_btn_), b.c_str());
        }
        clear_container(home_exports_box_);
        size_t lim = std::min<size_t>(exports_.size(), 3);
        for (size_t i = 0; i < lim; ++i) {
            gtk_box_pack_start(GTK_BOX(home_exports_box_), make_export_row(exports_[i]), FALSE, FALSE, 0);
        }
        gtk_widget_show_all(home_exports_box_);
    }

    GtkWidget* make_export_row(const ExportItem& x) {
        GtkWidget* row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
        GtkWidget* open_b = make_btn("⇣ " + x.name + (x.src.empty() ? "" : ("  (" + x.src + ")")), "row-item");
        gtk_widget_set_halign(gtk_bin_get_child(GTK_BIN(open_b)), GTK_ALIGN_START);
        std::string xp = x.path;
        connect_clicked(open_b, [this, xp]() { open_file(xp); });

        GtkWidget* rm_b = make_btn("×");
        connect_clicked(rm_b, [xp]() { run_async_cmd({"python3", ink_script(), "unexport", xp}); });

        gtk_box_pack_start(GTK_BOX(row), open_b, TRUE, TRUE, 0);
        gtk_box_pack_start(GTK_BOX(row), rm_b, FALSE, FALSE, 0);
        return row;
    }

    void refresh_recent() {
        run_async_cmd({"python3", ink_script(), "recent"}, [this](const std::string& out) {
            auto items = parse_recent_json(out);
            clear_container(home_recent_box_);
            gtk_widget_set_visible(home_recent_card_, !items.empty());
            for (const auto& r : items) {
                GtkWidget* row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
                std::string icon = r.is_pdf ? "▤ " : "✎ ";
                GtkWidget* b = make_btn(icon + r.name + "   [" + r.dir + "]", "row-item");
                gtk_widget_set_halign(gtk_bin_get_child(GTK_BIN(b)), GTK_ALIGN_START);
                std::string rp = r.path;
                connect_clicked(b, [this, rp]() { open_file(rp); });
                gtk_box_pack_start(GTK_BOX(row), b, TRUE, TRUE, 0);

                if (!r.is_pdf) {
                    GtkWidget* del = make_btn("✕", "danger-text");
                    connect_clicked(del, [this, rp]() { confirm_delete_drawing(rp); });
                    gtk_box_pack_start(GTK_BOX(row), del, FALSE, FALSE, 0);
                }
                gtk_box_pack_start(GTK_BOX(home_recent_box_), row, FALSE, FALSE, 0);
            }
            gtk_widget_show_all(home_recent_box_);
        });
    }

    // ---- File Explorer + ✦ ask claude ----
    void open_file_explorer() {
        fx_open_ = true;
        ask_on_ = false;
        gtk_entry_set_text(GTK_ENTRY(fx_ask_entry_), "");
        gtk_widget_hide(fx_ask_clear_btn_);
        gtk_widget_show_all(fx_backdrop_);
        gtk_widget_hide(fx_ask_clear_btn_);

        run_async_cmd({"python3", owlfs_script(), "roots"}, [this](const std::string& out) {
            auto roots = parse_roots_json(out);
            clear_container(fx_roots_box_);
            for (const auto& r : roots) {
                GtkWidget* b = make_btn(r.name, "chip");
                set_class(b, "active", st_.fx_dir == r.path);
                std::string rp = r.path;
                connect_clicked(b, [this, rp]() {
                    ask_on_ = false;
                    st_.fx_dir = rp;
                    refresh_fx_dir();
                });
                gtk_box_pack_start(GTK_BOX(fx_roots_box_), b, FALSE, FALSE, 0);
            }
            gtk_widget_show_all(fx_roots_box_);
        });
        refresh_fx_dir();
    }

    void close_file_explorer() {
        fx_open_ = false;
        ask_on_ = false;
        gtk_widget_hide(fx_backdrop_);
    }

    void refresh_fx_dir() {
        if (!fx_open_ || ask_on_) return;
        gtk_label_set_text(GTK_LABEL(fx_path_lbl_), st_.fx_dir.c_str());
        save_app_state(st_);
        run_async_cmd({"python3", owlfs_script(), "ls", st_.fx_dir, "pdf,ink.json"}, [this](const std::string& out) {
            if (!fx_open_ || ask_on_) return;
            FsListing ls = parse_ls_json(out);
            fx_parent_ = ls.parent;
            gtk_widget_set_sensitive(fx_up_btn_, !fx_parent_.empty());
            gtk_label_set_text(GTK_LABEL(fx_path_lbl_), ls.label.c_str());

            clear_container(fx_list_box_);
            if (ls.entries.empty()) {
                GtkWidget* l = gtk_label_new("no pdf or ink.json files here — try 'phone…' or a shared 📱 folder");
                add_class(l, "muted");
                gtk_box_pack_start(GTK_BOX(fx_list_box_), l, FALSE, FALSE, 12);
            } else {
                for (const auto& e : ls.entries) {
                    std::string icon = e.is_dir ? "▸ " : (ends_with_ci(e.name, ".pdf") ? "▤ " : "✎ ");
                    std::string text = icon + e.name + (e.is_dir ? "" : ("   (" + fmt_bytes(e.size) + ")"));
                    GtkWidget* b = make_btn(text, "row-item");
                    gtk_widget_set_halign(gtk_bin_get_child(GTK_BIN(b)), GTK_ALIGN_START);
                    connect_clicked(b, [this, entry = e]() {
                        if (entry.is_dir) {
                            st_.fx_dir = entry.path;
                            refresh_fx_dir();
                        } else if (entry.path.rfind("phone:", 0) == 0) {
                            show_toast("copying " + entry.name + " from phone…");
                            spawn_detached({"python3", owlfs_script(), "get", entry.path, "--out", picked_file()});
                        } else {
                            open_file(entry.path);
                        }
                    });
                    gtk_box_pack_start(GTK_BOX(fx_list_box_), b, FALSE, FALSE, 0);
                }
            }
            gtk_widget_show_all(fx_list_box_);
        });
    }

    void submit_ask_claude() {
        std::string q = gtk_entry_get_text(GTK_ENTRY(fx_ask_entry_));
        if (q.empty()) return;
        ask_on_ = true;
        gtk_widget_show(fx_ask_clear_btn_);
        ask_t_ = read_ask_result().t;

        clear_container(fx_list_box_);
        GtkWidget* l = gtk_label_new("✦ haiku is looking…");
        add_class(l, "accent");
        gtk_widget_set_halign(l, GTK_ALIGN_START);
        gtk_box_pack_start(GTK_BOX(fx_list_box_), l, FALSE, FALSE, 8);
        gtk_widget_show_all(fx_list_box_);

        std::vector<std::string> cmd = {"python3", ask_script(), q};
        if (st_.ask_phone) cmd.push_back("--phone");
        cmd.push_back("--context");
        cmd.push_back(!st_.pdf_path.empty() ? st_.pdf_path : st_.pad_path);
        spawn_detached(cmd);
    }

    void render_ask_results(const AskResult& r) {
        clear_container(fx_list_box_);
        if (r.state == "busy") {
            std::string msg = r.answer.empty() ? "✦ haiku is looking…" : ("✦ " + r.answer + "…");
            GtkWidget* l = gtk_label_new(msg.c_str());
            add_class(l, "accent");
            gtk_label_set_line_wrap(GTK_LABEL(l), TRUE);
            gtk_widget_set_halign(l, GTK_ALIGN_START);
            gtk_box_pack_start(GTK_BOX(fx_list_box_), l, FALSE, FALSE, 6);
        } else {
            GtkWidget* ans = gtk_label_new(r.answer.c_str());
            if (r.state == "error") add_class(ans, "danger");
            gtk_label_set_line_wrap(GTK_LABEL(ans), TRUE);
            gtk_widget_set_halign(ans, GTK_ALIGN_START);
            gtk_box_pack_start(GTK_BOX(fx_list_box_), ans, FALSE, FALSE, 6);

            for (const auto& f : r.files) {
                std::string icon = ends_with_ci(f.name, ".pdf") ? "▤ " :
                                   (ends_with_ci(f.name, ".ink.json") ? "✎ " : (!f.url.empty() ? "◆ " : "· "));
                std::string lbl = icon + base_name_clean(f.name) + "\n   " + f.why + "  [" + f.dir + "]";
                GtkWidget* b = make_btn(lbl, "row-item");
                gtk_widget_set_halign(gtk_bin_get_child(GTK_BIN(b)), GTK_ALIGN_START);
                connect_clicked(b, [this, af = f]() {
                    if (!af.url.empty()) {
                        spawn_detached({"xdg-open", af.url});
                        close_file_explorer();
                    } else if (af.phone) {
                        show_toast("copying " + af.name + " from phone…");
                        spawn_detached({"python3", owlfs_script(), "get", af.path, "--out", picked_file()});
                    } else {
                        open_file(af.path);
                    }
                });
                gtk_box_pack_start(GTK_BOX(fx_list_box_), b, FALSE, FALSE, 2);
            }
            if (r.state == "done") {
                char meta[64];
                std::snprintf(meta, sizeof(meta), "%.1fs · $%.4f", r.secs, r.cost);
                GtkWidget* m = gtk_label_new(meta);
                add_class(m, "muted");
                gtk_widget_set_halign(m, GTK_ALIGN_START);
                gtk_box_pack_start(GTK_BOX(fx_list_box_), m, FALSE, FALSE, 4);
            }
        }
        gtk_widget_show_all(fx_list_box_);
    }

    // ---- Popovers & Dialogs ----
    GtkWidget* make_popover(GtkWidget* rel, GtkPositionType pos = GTK_POS_BOTTOM) {
        GtkWidget* pop = gtk_popover_new(rel);
        gtk_popover_set_position(GTK_POPOVER(pop), pos);
        g_signal_connect(pop, "closed", G_CALLBACK(gtk_widget_destroy), nullptr);
        return pop;
    }

    void show_exports_popover(GtkWidget* rel) {
        GtkWidget* pop = make_popover(rel, st_.zen ? GTK_POS_LEFT : GTK_POS_BOTTOM);
        GtkWidget* box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
        gtk_container_set_border_width(GTK_CONTAINER(box), 10);
        GtkWidget* h = gtk_label_new("⇣ from nvim");
        add_class(h, "muted");
        gtk_widget_set_halign(h, GTK_ALIGN_START);
        gtk_box_pack_start(GTK_BOX(box), h, FALSE, FALSE, 2);

        if (exports_.empty()) {
            GtkWidget* e = gtk_label_new("nothing exported yet");
            add_class(e, "muted");
            gtk_box_pack_start(GTK_BOX(box), e, FALSE, FALSE, 4);
        } else {
            for (const auto& x : exports_) {
                gtk_box_pack_start(GTK_BOX(box), make_export_row(x), FALSE, FALSE, 0);
            }
        }
        gtk_container_add(GTK_CONTAINER(pop), box);
        gtk_widget_show_all(pop);
        gtk_popover_popup(GTK_POPOVER(pop));
    }

    void show_zen_tabs_popover(GtkWidget* rel) {
        GtkWidget* pop = make_popover(rel, GTK_POS_LEFT);
        GtkWidget* box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
        gtk_container_set_border_width(GTK_CONTAINER(box), 10);

        // Quick mode switcher in zen tabs popover too
        if (!st_.pad_path.empty() && !st_.pdf_path.empty()) {
            GtkWidget* mrow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
            GtkWidget* bp = make_btn("▤ PDF", "chip");
            GtkWidget* bs = make_btn(wide_ ? "◫ Split" : "⬒ Split", "chip");
            GtkWidget* bd = make_btn("✎ Pad", "chip");
            set_class(bp, "active", eff_mode() == "pdf");
            set_class(bs, "active", eff_mode() == "split");
            set_class(bd, "active", eff_mode() == "pad");
            connect_clicked(bp, [this, pop]() { set_mode("pdf"); gtk_popover_popdown(GTK_POPOVER(pop)); });
            connect_clicked(bs, [this, pop]() { restore_split(); gtk_popover_popdown(GTK_POPOVER(pop)); });
            connect_clicked(bd, [this, pop]() { set_mode("pad"); gtk_popover_popdown(GTK_POPOVER(pop)); });
            gtk_box_pack_start(GTK_BOX(mrow), bp, TRUE, TRUE, 0);
            gtk_box_pack_start(GTK_BOX(mrow), bs, TRUE, TRUE, 0);
            gtk_box_pack_start(GTK_BOX(mrow), bd, TRUE, TRUE, 0);
            gtk_box_pack_start(GTK_BOX(box), mrow, FALSE, FALSE, 4);
        }

        for (const auto& t : st_.tabs) {
            GtkWidget* row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
            GtkWidget* b = make_btn((t.kind == "pdf" ? "▤ " : "✎ ") + t.name, "row-item");
            gtk_widget_set_halign(gtk_bin_get_child(GTK_BIN(b)), GTK_ALIGN_START);
            std::string tp = t.path;
            connect_clicked(b, [this, tp, pop]() { open_file(tp); gtk_popover_popdown(GTK_POPOVER(pop)); });
            GtkWidget* x = make_btn("×");
            connect_clicked(x, [this, tp, pop]() { close_tab(tp); gtk_popover_popdown(GTK_POPOVER(pop)); });
            gtk_box_pack_start(GTK_BOX(row), b, TRUE, TRUE, 0);
            gtk_box_pack_start(GTK_BOX(row), x, FALSE, FALSE, 0);
            gtk_box_pack_start(GTK_BOX(box), row, FALSE, FALSE, 0);
        }

        GtkWidget* add = make_btn("+ new / open…", "accent-text");
        connect_clicked(add, [this, pop]() { gtk_popover_popdown(GTK_POPOVER(pop)); open_file_explorer(); });
        gtk_box_pack_start(GTK_BOX(box), add, FALSE, FALSE, 4);

        GtkWidget* home = make_btn("⌂ home", "muted");
        connect_clicked(home, [this, pop]() { gtk_popover_popdown(GTK_POPOVER(pop)); go_home(); });
        gtk_box_pack_start(GTK_BOX(box), home, FALSE, FALSE, 0);

        gtk_container_add(GTK_CONTAINER(pop), box);
        gtk_widget_show_all(pop);
        gtk_popover_popup(GTK_POPOVER(pop));
    }

    void show_jev_popover(GtkWidget* rel) {
        GtkWidget* pop = make_popover(rel);
        GtkWidget* box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
        gtk_container_set_border_width(GTK_CONTAINER(box), 12);
        GtkWidget* t = gtk_label_new("jev names and files it");
        GtkWidget* p = gtk_label_new(short_dir_label(st_.pad_path).c_str());
        add_class(p, "muted");
        gtk_widget_set_halign(t, GTK_ALIGN_START);
        gtk_widget_set_halign(p, GTK_ALIGN_START);
        GtkWidget* go = make_btn("✦ name & file it", "primary");
        connect_clicked(go, [this, pop]() {
            gtk_popover_popdown(GTK_POPOVER(pop));
            show_toast("✦ jev is looking…");
            run_async_cmd({"python3", ink_script(), "refile", st_.pad_path, "--context", st_.pdf_path});
        });
        gtk_box_pack_start(GTK_BOX(box), t, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(box), p, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(box), go, FALSE, FALSE, 0);
        gtk_container_add(GTK_CONTAINER(pop), box);
        gtk_widget_show_all(pop);
        gtk_popover_popup(GTK_POPOVER(pop));
    }

    void show_export_popover(GtkWidget* rel) {
        GtkWidget* pop = make_popover(rel, st_.zen ? GTK_POS_LEFT : GTK_POS_BOTTOM);
        GtkWidget* box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
        gtk_container_set_border_width(GTK_CONTAINER(box), 12);

        GtkWidget* hdr = gtk_label_new("⇪ export drawing");
        gtk_widget_set_halign(hdr, GTK_ALIGN_START);
        gtk_box_pack_start(GTK_BOX(box), hdr, FALSE, FALSE, 0);

        GtkWidget* frow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
        for (const char* fc : {"png", "pdf", "svg"}) {
            std::string f(fc);
            GtkWidget* b = make_btn(f, "chip");
            set_class(b, "active", st_.x_fmt == f);
            connect_clicked(b, [this, f, pop, rel]() {
                st_.x_fmt = f;
                save_app_state(st_);
                gtk_popover_popdown(GTK_POPOVER(pop));
                show_export_popover(rel);
            });
            gtk_box_pack_start(GTK_BOX(frow), b, TRUE, TRUE, 0);
        }
        gtk_box_pack_start(GTK_BOX(box), frow, FALSE, FALSE, 0);

        GtkWidget* brow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
        for (const char* bgc : {"paper", "white", "dark", "none"}) {
            std::string bg(bgc);
            GtkWidget* b = make_btn(bg, "chip");
            set_class(b, "active", st_.x_bg == bg);
            connect_clicked(b, [this, bg, pop, rel]() {
                st_.x_bg = bg;
                save_app_state(st_);
                gtk_popover_popdown(GTK_POPOVER(pop));
                show_export_popover(rel);
            });
            gtk_box_pack_start(GTK_BOX(brow), b, TRUE, TRUE, 0);
        }
        gtk_box_pack_start(GTK_BOX(box), brow, FALSE, FALSE, 0);

        if (st_.x_fmt == "png") {
            GtkWidget* srow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
            for (int sc : {1, 2, 3}) {
                GtkWidget* b = make_btn(std::to_string(sc) + "×", "chip");
                set_class(b, "active", st_.x_scale == sc);
                connect_clicked(b, [this, sc, pop, rel]() {
                    st_.x_scale = sc;
                    save_app_state(st_);
                    gtk_popover_popdown(GTK_POPOVER(pop));
                    show_export_popover(rel);
                });
                gtk_box_pack_start(GTK_BOX(srow), b, TRUE, TRUE, 0);
            }
            gtk_box_pack_start(GTK_BOX(box), srow, FALSE, FALSE, 0);
        }

        GtkWidget* arow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        GtkWidget* save_b = make_btn("save", "primary");
        GtkWidget* share_b = make_btn("share", "secondary");
        connect_clicked(save_b, [this, pop]() { gtk_popover_popdown(GTK_POPOVER(pop)); run_export(false); });
        connect_clicked(share_b, [this, pop]() { gtk_popover_popdown(GTK_POPOVER(pop)); run_export(true); });
        gtk_box_pack_start(GTK_BOX(arow), save_b, TRUE, TRUE, 0);
        gtk_box_pack_start(GTK_BOX(arow), share_b, TRUE, TRUE, 0);
        gtk_box_pack_start(GTK_BOX(box), arow, FALSE, FALSE, 0);

        gtk_container_add(GTK_CONTAINER(pop), box);
        gtk_widget_show_all(pop);
        gtk_popover_popup(GTK_POPOVER(pop));
    }

    void run_export(bool share) {
        if (pad_view_->stroke_count() == 0) { show_toast("nothing drawn yet"); return; }
        show_toast("⇪ exporting…");
        std::vector<std::string> cmd = {
            "python3", ink_script(), "image", st_.pad_path, st_.x_fmt,
            "--bg", st_.x_bg, "--scale", std::to_string(st_.x_scale)
        };
        if (share) cmd.push_back("--share");
        run_async_cmd(cmd);
    }

    void show_more_popover(GtkWidget* rel) {
        GtkWidget* pop = make_popover(rel);
        GtkWidget* box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
        gtk_container_set_border_width(GTK_CONTAINER(box), 8);

        auto add_item = [&](const char* lbl, const char* cls, std::function<void()> fn) {
            GtkWidget* b = make_btn(lbl, cls);
            gtk_widget_set_halign(gtk_bin_get_child(GTK_BIN(b)), GTK_ALIGN_START);
            connect_clicked(b, [pop, fn = std::move(fn)]() {
                gtk_popover_popdown(GTK_POPOVER(pop));
                fn();
            });
            gtk_box_pack_start(GTK_BOX(box), b, FALSE, FALSE, 0);
        };

        add_item("⇪ export image…", "row-item", [this, rel]() { show_export_popover(rel); });
        add_item("show folder", "row-item", [this]() {
            if (!st_.pad_path.empty()) spawn_detached({"omarchy-files", fs::path(st_.pad_path).parent_path().string()});
        });
        add_item("zoom to fit", "row-item", [this]() { pad_view_->zoom_to_fit(); });
        add_item("back to the middle", "row-item", [this]() { pad_view_->reset_view(); });
        add_item("clear page", "danger-text", [this]() { confirm_clear_page(); });
        add_item("delete drawing…", "danger-text", [this]() { confirm_delete_drawing(st_.pad_path); });

        gtk_container_add(GTK_CONTAINER(pop), box);
        gtk_widget_show_all(pop);
        gtk_popover_popup(GTK_POPOVER(pop));
    }

    void show_feedback_popover(GtkWidget* rel) {
        GtkWidget* pop = make_popover(rel, st_.zen ? GTK_POS_LEFT : GTK_POS_BOTTOM);
        GtkWidget* box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
        gtk_container_set_border_width(GTK_CONTAINER(box), 12);

        GtkWidget* hdr = gtk_label_new("✦ ask about your note & PDF page");
        gtk_widget_set_halign(hdr, GTK_ALIGN_START);
        GtkWidget* entry = gtk_entry_new();
        gtk_entry_set_placeholder_text(GTK_ENTRY(entry), "question (or empty for quick check)…");
        gtk_widget_set_size_request(entry, 280, -1);

        auto send_fn = [this, entry, pop]() {
            std::string q = gtk_entry_get_text(GTK_ENTRY(entry));
            if (q.empty()) q = "check my work";
            gtk_popover_popdown(GTK_POPOVER(pop));
            show_toast("✦ jev is looking…", 10000);
            std::vector<std::string> cmd = {
                "python3", ink_script(), "feedback", st_.pad_path, st_.pdf_path,
                std::to_string(pdf_view_->current_page_1based()), q
            };
            if (st_.voice_on) cmd.push_back("--speak");
            run_async_cmd(cmd);
        };
        auto* fn_ptr = new std::function<void()>(send_fn);
        g_signal_connect_data(
            entry, "activate",
            G_CALLBACK(+[](GtkEntry*, gpointer d) { (*static_cast<std::function<void()>*>(d))(); }),
            fn_ptr,
            [](gpointer d, GClosure*) { delete static_cast<std::function<void()>*>(d); },
            (GConnectFlags)0);

        GtkWidget* go = make_btn("✦ ask", "primary");
        connect_clicked(go, send_fn);

        gtk_box_pack_start(GTK_BOX(box), hdr, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(box), entry, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(box), go, FALSE, FALSE, 0);
        gtk_container_add(GTK_CONTAINER(pop), box);
        gtk_widget_show_all(pop);
        gtk_popover_popup(GTK_POPOVER(pop));
    }

    void confirm_clear_page() {
        GtkWidget* dlg = gtk_message_dialog_new(GTK_WINDOW(win_), GTK_DIALOG_MODAL,
            GTK_MESSAGE_WARNING, GTK_BUTTONS_CANCEL, "Clear every stroke on this page?");
        gtk_dialog_add_button(GTK_DIALOG(dlg), "Clear", GTK_RESPONSE_ACCEPT);
        if (gtk_dialog_run(GTK_DIALOG(dlg)) == GTK_RESPONSE_ACCEPT) {
            pad_view_->clear_all();
            if (!st_.pad_path.empty()) run_async_cmd({"python3", ink_script(), "clear", st_.pad_path});
        }
        gtk_widget_destroy(dlg);
    }

    void confirm_delete_drawing(const std::string& path) {
        if (path.empty()) return;
        GtkWidget* dlg = gtk_message_dialog_new(GTK_WINDOW(win_), GTK_DIALOG_MODAL,
            GTK_MESSAGE_WARNING, GTK_BUTTONS_CANCEL,
            "Delete '%s' and its .svg? This cannot be undone.", base_name_clean(path).c_str());
        gtk_dialog_add_button(GTK_DIALOG(dlg), "Delete", GTK_RESPONSE_ACCEPT);
        if (gtk_dialog_run(GTK_DIALOG(dlg)) == GTK_RESPONSE_ACCEPT) {
            deleting_path_ = path;
            run_async_cmd({"python3", ink_script(), "rm", path}, [this](const std::string&) { refresh_recent(); });
            close_tab(path);
            show_toast("deleted " + base_name_clean(path));
            deleting_path_.clear();
        }
        gtk_widget_destroy(dlg);
    }

    gboolean on_key_press(GdkEventKey* ev) {
        if (ev->keyval == GDK_KEY_Escape) {
            if (fx_open_) { close_file_explorer(); return TRUE; }
            if (st_.zen) { set_zen(false); return TRUE; }
        }
        if (ev->keyval == GDK_KEY_F11) {
            set_zen(!st_.zen);
            return TRUE;
        }
        if (ev->state & GDK_CONTROL_MASK) {
            if (ev->keyval == GDK_KEY_z || ev->keyval == GDK_KEY_Z) { pad_view_->undo(); return TRUE; }
            if (ev->keyval == GDK_KEY_o || ev->keyval == GDK_KEY_O) { open_file_explorer(); return TRUE; }
            if (ev->keyval == GDK_KEY_n || ev->keyval == GDK_KEY_N) { create_new_drawing(); return TRUE; }
            if (ev->keyval == GDK_KEY_plus || ev->keyval == GDK_KEY_equal) { pad_view_->step_zoom(1.25); return TRUE; }
            if (ev->keyval == GDK_KEY_minus) { pad_view_->step_zoom(1.0 / 1.25); return TRUE; }
            if (ev->keyval == GDK_KEY_0) { pad_view_->reset_view(); return TRUE; }
        }
        return FALSE;
    }
};

struct LaunchCtx {
    std::string initial_file;
    std::unique_ptr<InkpadApp> instance;
};

int main(int argc, char** argv) {
    LaunchCtx ctx;
    if (argc > 1 && argv[1][0] != '-') {
        ctx.initial_file = argv[1];
    }

    GtkApplication* app = gtk_application_new("dev.omamango.inkpad", G_APPLICATION_HANDLES_OPEN);
    g_signal_connect(app, "activate", G_CALLBACK(+[](GtkApplication* a, gpointer d) {
        auto* c = static_cast<LaunchCtx*>(d);
        if (!c->instance) c->instance = std::make_unique<InkpadApp>(a, c->initial_file);
        gtk_window_present(GTK_WINDOW(c->instance->window()));
    }), &ctx);
    g_signal_connect(app, "open", G_CALLBACK(+[](GtkApplication* a, GFile** files, gint n, const gchar*, gpointer d) {
        auto* c = static_cast<LaunchCtx*>(d);
        std::string fpath;
        if (n > 0) {
            gchar* p = g_file_get_path(files[0]);
            if (p) { fpath = p; g_free(p); }
        }
        if (!c->instance) c->instance = std::make_unique<InkpadApp>(a, fpath);
        else c->instance->open_external(fpath);
        gtk_window_present(GTK_WINDOW(c->instance->window()));
    }), &ctx);

    int status = g_application_run(G_APPLICATION(app), argc, argv);
    ctx.instance.reset();
    g_object_unref(app);
    return status;
}
