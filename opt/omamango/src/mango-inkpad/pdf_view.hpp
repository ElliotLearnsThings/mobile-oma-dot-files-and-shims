#pragma once
#include <cairo.h>
#include <gtk/gtk.h>
#include <poppler.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <list>
#include <map>
#include <string>
#include <vector>

namespace ink {

class PdfView {
public:
    std::function<void(const std::string&)> on_request_mode;  // "pdf" | "split"
    std::function<void(double)> on_page_changed;              // current scroll pos in pages

    PdfView() {
        area_ = gtk_drawing_area_new();
        gtk_widget_set_hexpand(area_, TRUE);
        gtk_widget_set_vexpand(area_, TRUE);
        gtk_widget_add_events(area_,
            GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK |
            GDK_POINTER_MOTION_MASK | GDK_SCROLL_MASK | GDK_SMOOTH_SCROLL_MASK |
            GDK_TOUCH_MASK);

        g_signal_connect(area_, "draw", G_CALLBACK(cb_draw), this);
        g_signal_connect(area_, "touch-event", G_CALLBACK(cb_touch), this);
        g_signal_connect(area_, "button-press-event", G_CALLBACK(cb_button_press), this);
        g_signal_connect(area_, "motion-notify-event", G_CALLBACK(cb_motion), this);
        g_signal_connect(area_, "button-release-event", G_CALLBACK(cb_button_release), this);
        g_signal_connect(area_, "scroll-event", G_CALLBACK(cb_scroll), this);
        g_signal_connect(area_, "size-allocate", G_CALLBACK(cb_size_alloc), this);
    }

    ~PdfView() {
        stop_anim();
        clear_cache();
        if (doc_) g_object_unref(doc_);
    }

    GtkWidget* widget() const { return area_; }

    void set_margin(double mx) {
        if (std::fabs(margin_x_ - mx) > 0.5) {
            margin_x_ = mx;
            gtk_widget_queue_draw(area_);
        }
    }

    bool open(const std::string& path, double initial_page = 0.0) {
        stop_anim();
        clear_cache();
        if (doc_) { g_object_unref(doc_); doc_ = nullptr; }
        path_ = path;
        error_.clear();
        num_pages_ = 0;
        page_aspects_.clear();
        pdf_zoom_ = 1.0;
        pdf_pan_x_ = 0.0;
        page_pos_ = std::max(0.0, initial_page);

        if (path.empty()) {
            gtk_widget_queue_draw(area_);
            return false;
        }

        GError* err = nullptr;
        gchar* uri = g_filename_to_uri(path.c_str(), nullptr, &err);
        if (!uri) {
            error_ = err ? err->message : "invalid path";
            if (err) g_error_free(err);
            gtk_widget_queue_draw(area_);
            return false;
        }
        doc_ = poppler_document_new_from_file(uri, nullptr, &err);
        g_free(uri);
        if (!doc_) {
            error_ = err ? err->message : "could not open PDF";
            if (err) g_error_free(err);
            gtk_widget_queue_draw(area_);
            return false;
        }

        num_pages_ = poppler_document_get_n_pages(doc_);
        page_aspects_.resize(num_pages_, 1.414);
        // Probe first page aspect (fast); lazily refine any differing pages on render
        if (num_pages_ > 0) {
            PopplerPage* p0 = poppler_document_get_page(doc_, 0);
            if (p0) {
                double w = 595.0, h = 842.0;
                poppler_page_get_size(p0, &w, &h);
                if (w > 1.0 && h > 1.0) default_aspect_ = h / w;
                g_object_unref(p0);
            }
            std::fill(page_aspects_.begin(), page_aspects_.end(), default_aspect_);
        }
        clamp_scroll();
        gtk_widget_queue_draw(area_);
        return true;
    }

    void reload() {
        if (!path_.empty()) {
            double p = page_pos_;
            open(path_, p);
        }
    }

    double current_page() const { return page_pos_; }
    int current_page_1based() const { return std::clamp((int)std::floor(page_pos_) + 1, 1, std::max(1, num_pages_)); }
    int page_count() const { return num_pages_; }
    const std::string& path() const { return path_; }

private:
    struct CachedPage {
        int page_idx = -1;
        int px_w = 0;
        int px_h = 0;
        cairo_surface_t* surf = nullptr;
    };

    GtkWidget* area_ = nullptr;
    PopplerDocument* doc_ = nullptr;
    std::string path_;
    std::string error_;
    int num_pages_ = 0;
    double default_aspect_ = 1.414;
    std::vector<double> page_aspects_;

    double margin_x_ = 0.0;
    double page_gap_ = 8.0;
    double page_pos_ = 0.0;       // continuous page index (0 = top of page 1)
    double pdf_zoom_ = 1.0;       // 1.0 = fit width, up to 3.5x
    double pdf_pan_x_ = 0.0;      // horizontal pan offset when zoomed in
    double view_w_ = 400.0;
    double view_h_ = 600.0;

    // Kinetic glide
    double vel_pg_ = 0.0;
    guint anim_id_ = 0;
    gint64 last_tick_us_ = 0;

    // Touch / pointer gesture state
    struct TouchPt { double x, y; };
    std::map<GdkEventSequence*, TouchPt> touches_;
    bool dragging_ = false;
    bool pinching_ = false;
    double last_x_ = 0.0, last_y_ = 0.0;
    double sw_x_ = 0.0, sw_y_ = 0.0;
    double vel_y_px_ = 0.0;
    guint32 last_ev_time_ = 0;
    double last_pinch_dist_ = 0.0;
    double last_mid_x_ = 0.0, last_mid_y_ = 0.0;
    guint32 last_tap_time_ = 0;
    double last_tap_x_ = 0.0, last_tap_y_ = 0.0;
    double show_hud_until_ = 0.0;

    // Bounded LRU cache (keeps RSS tiny!)
    static constexpr size_t MAX_CACHE = 6;
    std::list<CachedPage> cache_;

    void clear_cache() {
        for (auto& c : cache_) {
            if (c.surf) cairo_surface_destroy(c.surf);
        }
        cache_.clear();
    }

    double page_width_dp() const {
        return std::max(view_w_ - 2.0 * margin_x_, 40.0) * pdf_zoom_;
    }

    double page_step_dp() const {
        return page_width_dp() * default_aspect_ + page_gap_;
    }

    double max_page_pos() const {
        if (num_pages_ <= 0) return 0.0;
        double step = page_step_dp();
        double avail_h = std::max(view_h_ - 2.0 * margin_x_ + page_gap_, 10.0);
        return std::max(0.0, (double)num_pages_ - avail_h / step);
    }

    void clamp_scroll() {
        page_pos_ = std::clamp(page_pos_, 0.0, max_page_pos());
        double pw = page_width_dp();
        double max_pan = std::max(0.0, (pw - (view_w_ - 2.0 * margin_x_)) * 0.5);
        if (pdf_zoom_ <= 1.001) {
            pdf_pan_x_ = 0.0;
        } else {
            pdf_pan_x_ = std::clamp(pdf_pan_x_, -max_pan, max_pan);
        }
    }

    cairo_surface_t* get_page_surface(int idx, double draw_w_dp, int scale) {
        if (!doc_ || idx < 0 || idx >= num_pages_) return nullptr;
        // Quantize width slightly (to nearest 16px) so pinch-zoom doesn't thrash cache every pixel
        int raw_px_w = std::clamp((int)std::round(draw_w_dp * scale), 64, 3600);
        int target_w = ((raw_px_w + 15) / 16) * 16;

        for (auto it = cache_.begin(); it != cache_.end(); ++it) {
            if (it->page_idx == idx && it->px_w == target_w) {
                cache_.splice(cache_.begin(), cache_, it);
                return it->surf;
            }
        }

        PopplerPage* page = poppler_document_get_page(doc_, idx);
        if (!page) return nullptr;
        double pw = 595.0, ph = 842.0;
        poppler_page_get_size(page, &pw, &ph);
        if (pw < 1.0) pw = 595.0;
        if (ph < 1.0) ph = 842.0;
        double aspect = ph / pw;
        page_aspects_[idx] = aspect;

        int target_h = std::max(1, (int)std::round(target_w * aspect));
        cairo_surface_t* surf = cairo_image_surface_create(CAIRO_FORMAT_RGB24, target_w, target_h);
        cairo_t* cr = cairo_create(surf);
        cairo_set_source_rgb(cr, 1.0, 1.0, 1.0);
        cairo_paint(cr);
        double s = (double)target_w / pw;
        cairo_scale(cr, s, s);
        poppler_page_render(page, cr);
        cairo_destroy(cr);
        g_object_unref(page);

        cache_.push_front({idx, target_w, target_h, surf});
        while (cache_.size() > MAX_CACHE) {
            if (cache_.back().surf) cairo_surface_destroy(cache_.back().surf);
            cache_.pop_back();
        }
        return surf;
    }

    void start_glide(double vy_px) {
        double step = page_step_dp();
        vel_pg_ = -vy_px / std::max(step, 50.0);
        if (std::fabs(vel_pg_) < 0.08) return;
        last_tick_us_ = g_get_monotonic_time();
        if (!anim_id_) {
            anim_id_ = g_timeout_add(16, cb_anim_tick, this);
        }
    }

    void stop_anim() {
        if (anim_id_) {
            g_source_remove(anim_id_);
            anim_id_ = 0;
        }
        vel_pg_ = 0.0;
    }

    void notify_page() {
        show_hud_until_ = g_get_monotonic_time() / 1e6 + 1.4;
        if (on_page_changed) on_page_changed(page_pos_);
    }

    static gboolean cb_anim_tick(gpointer data) {
        auto* self = static_cast<PdfView*>(data);
        gint64 now = g_get_monotonic_time();
        double dt = std::clamp((now - self->last_tick_us_) / 1e6, 0.001, 0.05);
        self->last_tick_us_ = now;

        self->page_pos_ += self->vel_pg_ * dt;
        self->clamp_scroll();
        self->vel_pg_ *= std::pow(0.5, dt * 3.5);
        self->notify_page();
        gtk_widget_queue_draw(self->area_);

        double maxp = self->max_page_pos();
        if (std::fabs(self->vel_pg_) < 0.04 || self->page_pos_ <= 0.0 || self->page_pos_ >= maxp) {
            self->anim_id_ = 0;
            self->vel_pg_ = 0.0;
            return G_SOURCE_REMOVE;
        }
        return G_SOURCE_CONTINUE;
    }

    static void cb_size_alloc(GtkWidget*, GtkAllocation* alloc, gpointer data) {
        auto* self = static_cast<PdfView*>(data);
        self->view_w_ = std::max(1, alloc->width);
        self->view_h_ = std::max(1, alloc->height);
        self->clamp_scroll();
    }

    static gboolean cb_draw(GtkWidget* w, cairo_t* cr, gpointer data) {
        auto* self = static_cast<PdfView*>(data);
        int width = gtk_widget_get_allocated_width(w);
        int height = gtk_widget_get_allocated_height(w);
        self->view_w_ = std::max(1, width);
        self->view_h_ = std::max(1, height);

        // Background
        cairo_set_source_rgb(cr, 0x1d / 255.0, 0x20 / 255.0, 0x21 / 255.0);
        cairo_paint(cr);

        if (!self->error_.empty()) {
            cairo_set_source_rgb(cr, 0xea / 255.0, 0x69 / 255.0, 0x62 / 255.0);
            cairo_select_font_face(cr, "sans-serif", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_NORMAL);
            cairo_set_font_size(cr, 14);
            cairo_move_to(cr, 18, 36);
            cairo_show_text(cr, ("Could not open PDF: " + self->error_).c_str());
            return FALSE;
        }
        if (!self->doc_ || self->num_pages_ == 0) {
            cairo_set_source_rgba(cr, 0xeb / 255.0, 0xdb / 255.0, 0xb2 / 255.0, 0.45);
            cairo_select_font_face(cr, "sans-serif", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_NORMAL);
            cairo_set_font_size(cr, 14);
            cairo_move_to(cr, 18, 36);
            cairo_show_text(cr, "No PDF open");
            return FALSE;
        }

        int scale = gtk_widget_get_scale_factor(w);
        double pw = self->page_width_dp();
        double ph = pw * self->default_aspect_;
        double step = ph + self->page_gap_;
        double cur_pg = std::clamp(self->page_pos_, 0.0, self->max_page_pos());
        double x0 = (width - pw) * 0.5 + self->pdf_pan_x_;

        int first_i = std::max(0, (int)std::floor(cur_pg) - 1);
        int span = std::clamp((int)std::ceil(height / std::max(step, 40.0)) + 3, 3, 8);
        int last_i = std::min(self->num_pages_, first_i + span);

        for (int i = first_i; i < last_i; ++i) {
            double y = self->margin_x_ + (i - cur_pg) * step;
            if (y + ph < -20 || y > height + 20) continue;

            cairo_surface_t* surf = self->get_page_surface(i, pw, scale);
            if (!surf) continue;
            int sw = cairo_image_surface_get_width(surf);
            int sh = cairo_image_surface_get_height(surf);
            if (sw <= 0 || sh <= 0) continue;

            double draw_h = pw * ((double)sh / (double)sw);
            cairo_save(cr);
            cairo_translate(cr, x0, y);
            cairo_scale(cr, pw / sw, draw_h / sh);
            cairo_set_source_surface(cr, surf, 0, 0);
            cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_GOOD);
            cairo_paint(cr);
            cairo_restore(cr);
        }

        // Subtle page indicator pill at bottom-right while scrolling or zoomed
        double now_s = g_get_monotonic_time() / 1e6;
        if (self->num_pages_ > 1 && (now_s < self->show_hud_until_ || self->pdf_zoom_ > 1.02)) {
            char buf[64];
            if (self->pdf_zoom_ > 1.02) {
                std::snprintf(buf, sizeof(buf), "%d / %d  ·  %d%%",
                    self->current_page_1based(), self->num_pages_, (int)std::round(self->pdf_zoom_ * 100));
            } else {
                std::snprintf(buf, sizeof(buf), "%d / %d", self->current_page_1based(), self->num_pages_);
            }
            cairo_select_font_face(cr, "monospace", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_NORMAL);
            cairo_set_font_size(cr, 12);
            cairo_text_extents_t ext;
            cairo_text_extents(cr, buf, &ext);
            double bw = ext.width + 20, bh = 26;
            double bx = width - bw - 12, by = height - bh - 12;
            cairo_set_source_rgba(cr, 0x1d / 255.0, 0x20 / 255.0, 0x21 / 255.0, 0.85);
            double r = 13;
            cairo_new_sub_path(cr);
            cairo_arc(cr, bx + bw - r, by + r, r, -M_PI / 2, 0);
            cairo_arc(cr, bx + bw - r, by + bh - r, r, 0, M_PI / 2);
            cairo_arc(cr, bx + r, by + bh - r, r, M_PI / 2, M_PI);
            cairo_arc(cr, bx + r, by + r, r, M_PI, 3 * M_PI / 2);
            cairo_close_path(cr);
            cairo_fill(cr);
            cairo_set_source_rgba(cr, 0xeb / 255.0, 0xdb / 255.0, 0xb2 / 255.0, 0.9);
            cairo_move_to(cr, bx + 10, by + bh * 0.5 + ext.height * 0.35);
            cairo_show_text(cr, buf);
        }
        return FALSE;
    }

    void handle_drag_start(double x, double y, guint32 t) {
        stop_anim();
        dragging_ = true;
        last_x_ = x;
        last_y_ = y;
        sw_x_ = 0.0;
        sw_y_ = 0.0;
        vel_y_px_ = 0.0;
        last_ev_time_ = t;
    }

    void handle_drag_move(double x, double y, guint32 t) {
        if (!dragging_) return;
        double dx = x - last_x_;
        double dy = y - last_y_;
        double dt = (t > last_ev_time_) ? (t - last_ev_time_) / 1000.0 : (1.0 / 60.0);
        if (dt > 0.001 && dt < 0.2) {
            vel_y_px_ = vel_y_px_ * 0.65 + (dy / dt) * 0.35;
        }
        last_x_ = x;
        last_y_ = y;
        last_ev_time_ = t;
        sw_x_ += dx;
        sw_y_ += dy;

        double step = page_step_dp();
        page_pos_ = std::clamp(page_pos_ - dy / std::max(step, 40.0), 0.0, max_page_pos());
        if (pdf_zoom_ > 1.01) {
            pdf_pan_x_ += dx;
            clamp_scroll();
        }
        notify_page();
        gtk_widget_queue_draw(area_);
    }

    void handle_drag_end(double x, double y, guint32 t) {
        if (!dragging_) return;
        dragging_ = false;
        // Double-tap resets zoom to fit width
        if (std::fabs(sw_x_) < 14 && std::fabs(sw_y_) < 14) {
            if (t - last_tap_time_ < 320 && std::hypot(x - last_tap_x_, y - last_tap_y_) < 40) {
                pdf_zoom_ = (pdf_zoom_ > 1.1) ? 1.0 : 1.65;
                pdf_pan_x_ = 0.0;
                clamp_scroll();
                notify_page();
                gtk_widget_queue_draw(area_);
                last_tap_time_ = 0;
                return;
            }
            last_tap_time_ = t;
            last_tap_x_ = x;
            last_tap_y_ = y;
            return;
        }
        // Horizontal swipe (only when not zoomed in): swipe right expands PDF, swipe left restores split
        if (pdf_zoom_ <= 1.02) {
            if (sw_x_ > 90 && std::fabs(sw_x_) > 2.0 * std::fabs(sw_y_)) {
                if (on_request_mode) on_request_mode("pdf");
                return;
            }
            if (sw_x_ < -90 && std::fabs(sw_x_) > 2.0 * std::fabs(sw_y_)) {
                if (on_request_mode) on_request_mode("split");
                return;
            }
        }
        if (std::fabs(vel_y_px_) > 240.0) {
            start_glide(vel_y_px_);
        }
    }

    static gboolean cb_touch(GtkWidget*, GdkEventTouch* ev, gpointer data) {
        auto* self = static_cast<PdfView*>(data);
        if (ev->type == GDK_TOUCH_BEGIN) {
            self->touches_[ev->sequence] = {ev->x, ev->y};
            if (self->touches_.size() == 1) {
                self->pinching_ = false;
                self->handle_drag_start(ev->x, ev->y, ev->time);
            } else if (self->touches_.size() == 2) {
                self->dragging_ = false;
                self->pinching_ = true;
                self->stop_anim();
                auto it = self->touches_.begin();
                TouchPt a = it->second; ++it; TouchPt b = it->second;
                self->last_pinch_dist_ = std::max(1.0, std::hypot(a.x - b.x, a.y - b.y));
                self->last_mid_x_ = (a.x + b.x) * 0.5;
                self->last_mid_y_ = (a.y + b.y) * 0.5;
            }
            return TRUE;
        }
        if (ev->type == GDK_TOUCH_UPDATE) {
            auto it = self->touches_.find(ev->sequence);
            if (it == self->touches_.end()) return TRUE;
            it->second = {ev->x, ev->y};
            if (self->touches_.size() == 1 && !self->pinching_) {
                self->handle_drag_move(ev->x, ev->y, ev->time);
            } else if (self->touches_.size() >= 2) {
                auto i = self->touches_.begin();
                TouchPt a = i->second; ++i; TouchPt b = i->second;
                double d = std::max(1.0, std::hypot(a.x - b.x, a.y - b.y));
                double mx = (a.x + b.x) * 0.5;
                double my = (a.y + b.y) * 0.5;
                double old_step = self->page_step_dp();
                double old_z = self->pdf_zoom_;
                double nz = std::clamp(old_z * (d / self->last_pinch_dist_), 1.0, 3.5);
                self->pdf_zoom_ = nz;
                double new_step = self->page_step_dp();
                // Keep vertical point under fingers anchored
                double anchor_pg = self->page_pos_ + (self->last_mid_y_ - self->margin_x_) / std::max(old_step, 40.0);
                self->page_pos_ = anchor_pg - (my - self->margin_x_) / std::max(new_step, 40.0);
                self->pdf_pan_x_ = self->pdf_pan_x_ * (nz / old_z) + (mx - self->last_mid_x_);
                self->clamp_scroll();
                self->last_pinch_dist_ = d;
                self->last_mid_x_ = mx;
                self->last_mid_y_ = my;
                self->notify_page();
                gtk_widget_queue_draw(self->area_);
            }
            return TRUE;
        }
        if (ev->type == GDK_TOUCH_END || ev->type == GDK_TOUCH_CANCEL) {
            self->touches_.erase(ev->sequence);
            if (self->touches_.empty()) {
                if (!self->pinching_) self->handle_drag_end(ev->x, ev->y, ev->time);
                self->pinching_ = false;
            }
            return TRUE;
        }
        return FALSE;
    }

    static gboolean cb_button_press(GtkWidget*, GdkEventButton* ev, gpointer data) {
        if (gdk_event_get_pointer_emulated((GdkEvent*)ev)) return FALSE;
        auto* self = static_cast<PdfView*>(data);
        if (ev->button == 1) {
            self->handle_drag_start(ev->x, ev->y, ev->time);
            return TRUE;
        }
        return FALSE;
    }

    static gboolean cb_motion(GtkWidget*, GdkEventMotion* ev, gpointer data) {
        if (gdk_event_get_pointer_emulated((GdkEvent*)ev)) return FALSE;
        auto* self = static_cast<PdfView*>(data);
        if (self->dragging_) {
            self->handle_drag_move(ev->x, ev->y, ev->time);
            return TRUE;
        }
        return FALSE;
    }

    static gboolean cb_button_release(GtkWidget*, GdkEventButton* ev, gpointer data) {
        if (gdk_event_get_pointer_emulated((GdkEvent*)ev)) return FALSE;
        auto* self = static_cast<PdfView*>(data);
        if (ev->button == 1 && self->dragging_) {
            self->handle_drag_end(ev->x, ev->y, ev->time);
            return TRUE;
        }
        return FALSE;
    }

    static gboolean cb_scroll(GtkWidget*, GdkEventScroll* ev, gpointer data) {
        auto* self = static_cast<PdfView*>(data);
        self->stop_anim();
        double dy = 0.0, dx = 0.0;
        if (ev->direction == GDK_SCROLL_SMOOTH) {
            gdk_event_get_scroll_deltas((GdkEvent*)ev, &dx, &dy);
        } else if (ev->direction == GDK_SCROLL_UP) {
            dy = -1.0;
        } else if (ev->direction == GDK_SCROLL_DOWN) {
            dy = 1.0;
        }

        if (ev->state & GDK_CONTROL_MASK) {
            double old_z = self->pdf_zoom_;
            double old_step = self->page_step_dp();
            self->pdf_zoom_ = std::clamp(old_z * std::pow(1.15, -dy), 1.0, 3.5);
            double new_step = self->page_step_dp();
            double anchor_pg = self->page_pos_ + (ev->y - self->margin_x_) / std::max(old_step, 40.0);
            self->page_pos_ = anchor_pg - (ev->y - self->margin_x_) / std::max(new_step, 40.0);
            self->clamp_scroll();
        } else {
            double step = self->page_step_dp();
            self->page_pos_ = std::clamp(self->page_pos_ + (dy * 64.0) / std::max(step, 40.0), 0.0, self->max_page_pos());
            if (self->pdf_zoom_ > 1.01) {
                self->pdf_pan_x_ -= dx * 48.0;
                self->clamp_scroll();
            }
        }
        self->notify_page();
        gtk_widget_queue_draw(self->area_);
        return TRUE;
    }
};

}  // namespace ink
