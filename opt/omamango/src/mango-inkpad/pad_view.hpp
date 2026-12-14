#pragma once
#include "ink_math.hpp"
#include <cairo.h>
#include <gtk/gtk.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <map>
#include <random>
#include <set>
#include <string>
#include <vector>

namespace ink {

enum class Tool { Pen, Erase, Select };

class PadView {
public:
    std::function<void(const Stroke&)> on_stroke_added;
    std::function<void(const std::vector<int64_t>&)> on_strokes_deleted;
    std::function<void(const std::vector<int64_t>&, double, double)> on_strokes_moved;
    std::function<void()> on_toggle_zen;
    std::function<void(double)> on_zoom_changed;
    std::function<void(size_t)> on_selection_changed;

    PadView() : rng_(std::random_device{}()) {
        area_ = gtk_drawing_area_new();
        gtk_widget_set_hexpand(area_, TRUE);
        gtk_widget_set_vexpand(area_, TRUE);
        gtk_widget_set_can_focus(area_, TRUE);
        gtk_widget_add_events(area_,
            GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK |
            GDK_POINTER_MOTION_MASK | GDK_SCROLL_MASK | GDK_SMOOTH_SCROLL_MASK |
            GDK_TOUCH_MASK);

        g_signal_connect(area_, "realize", G_CALLBACK(cb_realize), this);
        g_signal_connect(area_, "draw", G_CALLBACK(cb_draw), this);
        g_signal_connect(area_, "touch-event", G_CALLBACK(cb_touch), this);
        g_signal_connect(area_, "button-press-event", G_CALLBACK(cb_button_press), this);
        g_signal_connect(area_, "motion-notify-event", G_CALLBACK(cb_motion), this);
        g_signal_connect(area_, "button-release-event", G_CALLBACK(cb_button_release), this);
        g_signal_connect(area_, "scroll-event", G_CALLBACK(cb_scroll), this);
        g_signal_connect(area_, "size-allocate", G_CALLBACK(cb_size_alloc), this);
    }

    ~PadView() {
        stop_anim();
        destroy_cache();
    }

    GtkWidget* widget() const { return area_; }

    void set_strokes(std::vector<Stroke> s) {
        strokes_ = std::move(s);
        cur_.clear();
        mine_.clear();
        sel_.clear();
        pan_x_ = 0.0; pan_y_ = 0.0; zoom_ = 1.0;
        stop_anim();
        invalidate_cache();
        if (on_selection_changed) on_selection_changed(0);
        if (on_zoom_changed) on_zoom_changed(zoom_);
        gtk_widget_queue_draw(area_);
    }

    const std::vector<Stroke>& strokes() const { return strokes_; }
    size_t stroke_count() const { return strokes_.size(); }
    size_t selection_count() const { return sel_.size(); }
    double zoom() const { return zoom_; }
    bool is_animating() const { return anim_ || glide_; }

    void set_tool(Tool t) {
        tool_ = t;
        if (t != Tool::Select && !sel_.empty()) {
            sel_.clear();
            if (on_selection_changed) on_selection_changed(0);
        }
        gtk_widget_queue_draw(area_);
    }
    Tool tool() const { return tool_; }

    void set_pen_color(const std::string& c) { pen_color_ = c; }
    void set_pen_width(double w) { pen_width_ = w; }
    void set_grid(const std::string& g) { grid_ = g; invalidate_cache(); gtk_widget_queue_draw(area_); }
    void set_smooth_level(int lvl) { smoother_.set_level(lvl); }
    int smooth_level() const { return smoother_.level(); }

    void undo() {
        if (mine_.empty()) return;
        int64_t id = mine_.back();
        mine_.pop_back();
        strokes_.erase(std::remove_if(strokes_.begin(), strokes_.end(),
            [id](const Stroke& s) { return s.id == id; }), strokes_.end());
        sel_.erase(id);
        invalidate_cache();
        if (on_strokes_deleted) on_strokes_deleted({id});
        if (on_selection_changed) on_selection_changed(sel_.size());
        gtk_widget_queue_draw(area_);
    }

    void delete_selection() {
        if (sel_.empty()) return;
        std::vector<int64_t> gone(sel_.begin(), sel_.end());
        strokes_.erase(std::remove_if(strokes_.begin(), strokes_.end(),
            [&](const Stroke& s) { return sel_.count(s.id) > 0; }), strokes_.end());
        sel_.clear();
        invalidate_cache();
        if (on_strokes_deleted) on_strokes_deleted(gone);
        if (on_selection_changed) on_selection_changed(0);
        gtk_widget_queue_draw(area_);
    }

    void clear_all() {
        strokes_.clear();
        cur_.clear();
        mine_.clear();
        sel_.clear();
        invalidate_cache();
        if (on_selection_changed) on_selection_changed(0);
        gtk_widget_queue_draw(area_);
    }

    void step_zoom(double factor) {
        double bz = anim_ ? a_z_ : zoom_;
        double nz = std::clamp(bz * factor, MIN_Z, MAX_Z);
        double bx = anim_ ? a_x_ : pan_x_;
        double by = anim_ ? a_y_ : pan_y_;
        a_x_ = view_w_ * 0.5 - (view_w_ * 0.5 - bx) / bz * nz;
        a_y_ = view_h_ * 0.5 - (view_h_ * 0.5 - by) / bz * nz;
        a_z_ = nz;
        anim_ = true;
        glide_ = false;
        ensure_anim();
    }

    void zoom_fit_or_reset() {
        glide_ = false;
        BBox bb = all_bbox();
        if (std::fabs(zoom_ - 1.0) < 0.01 && bb.valid()) {
            double bw = std::max(bb.x1 - bb.x0, 1.0);
            double bh = std::max(bb.y1 - bb.y0, 1.0);
            double fz = std::clamp(std::min((view_w_ - 64.0) / bw, (view_h_ - 64.0) / bh), MIN_Z, 3.0);
            a_z_ = fz;
            a_x_ = view_w_ * 0.5 - (bb.x0 + bb.x1) * 0.5 * fz;
            a_y_ = view_h_ * 0.5 - (bb.y0 + bb.y1) * 0.5 * fz;
        } else {
            a_x_ = view_w_ * 0.5 - (view_w_ * 0.5 - pan_x_) / zoom_;
            a_y_ = view_h_ * 0.5 - (view_h_ * 0.5 - pan_y_) / zoom_;
            a_z_ = 1.0;
        }
        anim_ = true;
        ensure_anim();
    }

    void zoom_to_fit() {
        BBox bb = all_bbox();
        if (!bb.valid()) return;
        double bw = std::max(bb.x1 - bb.x0, 1.0);
        double bh = std::max(bb.y1 - bb.y0, 1.0);
        double fz = std::clamp(std::min((view_w_ - 64.0) / bw, (view_h_ - 64.0) / bh), MIN_Z, 3.0);
        a_z_ = fz;
        a_x_ = view_w_ * 0.5 - (bb.x0 + bb.x1) * 0.5 * fz;
        a_y_ = view_h_ * 0.5 - (bb.y0 + bb.y1) * 0.5 * fz;
        anim_ = true;
        glide_ = false;
        ensure_anim();
    }

    void reset_view() {
        a_z_ = 1.0; a_x_ = 0.0; a_y_ = 0.0;
        anim_ = true;
        glide_ = false;
        ensure_anim();
    }

private:
    static constexpr double MIN_Z = 0.25;
    static constexpr double MAX_Z = 6.0;
    static constexpr double GRID_STEP = 28.0;
    static constexpr double ERASER_R = 14.0;

    GtkWidget* area_ = nullptr;
    std::mt19937_64 rng_;

    std::vector<Stroke> strokes_;
    std::vector<Pt> cur_;
    std::vector<int64_t> mine_;
    std::set<int64_t> sel_;

    Tool tool_ = Tool::Pen;
    std::string pen_color_ = "foreground";
    double pen_width_ = 3.0;
    std::string grid_ = "lines";
    PenSmoother smoother_;

    double view_w_ = 400.0;
    double view_h_ = 600.0;
    double pan_x_ = 0.0, pan_y_ = 0.0;
    double zoom_ = 1.0;

    // Easing & kinetic glide
    bool anim_ = false;
    double a_z_ = 1.0, a_x_ = 0.0, a_y_ = 0.0;
    bool glide_ = false;
    double vx_ = 0.0, vy_ = 0.0;
    guint anim_id_ = 0;
    gint64 last_tick_us_ = 0;

    // Active pointer / multi-touch state
    struct TouchPt { double x, y; };
    std::map<GdkEventSequence*, TouchPt> touches_;
    bool drawing_down_ = false;
    bool panning_ = false;
    bool mouse_pan_ = false;
    double mouse_pan_x_ = 0.0, mouse_pan_y_ = 0.0;
    double last_mid_x_ = 0.0, last_mid_y_ = 0.0;
    double last_dist_ = 0.0;
    double pinch_z0_ = 1.0;
    double two_moved_ = 0.0;
    guint32 prev_pan_t_ = 0;

    bool has_eraser_ = false;
    double eraser_x_ = 0.0, eraser_y_ = 0.0;
    std::vector<int64_t> erased_batch_;

    bool has_sel_box_ = false;
    double sb_x0_ = 0, sb_y0_ = 0, sb_x1_ = 0, sb_y1_ = 0;
    bool sel_moving_ = false;
    double sel_start_x_ = 0, sel_start_y_ = 0;
    double sel_dx_ = 0, sel_dy_ = 0;

    // Offscreen surface cache for ultra-fast live drawing (<0.2ms blit per frame!)
    cairo_surface_t* cache_surf_ = nullptr;
    int cache_w_ = 0, cache_h_ = 0, cache_scale_ = 1;
    bool cache_dirty_ = true;

    void destroy_cache() {
        if (cache_surf_) { cairo_surface_destroy(cache_surf_); cache_surf_ = nullptr; }
        cache_w_ = cache_h_ = 0;
        cache_dirty_ = true;
    }

    void invalidate_cache() { cache_dirty_ = true; }

    BBox all_bbox() const {
        BBox b;
        for (const auto& s : strokes_) {
            if (s.bbox.valid()) {
                b.expand(s.bbox.x0, s.bbox.y0);
                b.expand(s.bbox.x1, s.bbox.y1);
            }
        }
        return b;
    }

    BBox sel_bbox() const {
        BBox b;
        for (const auto& s : strokes_) {
            if (sel_.count(s.id) && s.bbox.valid()) {
                b.expand(s.bbox.x0, s.bbox.y0);
                b.expand(s.bbox.x1, s.bbox.y1);
            }
        }
        return b;
    }

    void ensure_anim() {
        last_tick_us_ = g_get_monotonic_time();
        if (!anim_id_) {
            anim_id_ = g_timeout_add(16, cb_anim_tick, this);
        }
    }

    void stop_anim() {
        if (anim_id_) { g_source_remove(anim_id_); anim_id_ = 0; }
        anim_ = false;
        glide_ = false;
        vx_ = vy_ = 0.0;
    }

    static gboolean cb_anim_tick(gpointer data) {
        auto* self = static_cast<PadView*>(data);
        gint64 now = g_get_monotonic_time();
        double dt = std::clamp((now - self->last_tick_us_) / 1e6, 0.001, 0.05);
        self->last_tick_us_ = now;

        if (self->anim_) {
            double k = 1.0 - std::pow(0.5, dt * 16.0);
            self->zoom_ += (self->a_z_ - self->zoom_) * k;
            self->pan_x_ += (self->a_x_ - self->pan_x_) * k;
            self->pan_y_ += (self->a_y_ - self->pan_y_) * k;
            if (std::fabs(self->a_z_ - self->zoom_) < 0.002 &&
                std::fabs(self->a_x_ - self->pan_x_) < 0.4 &&
                std::fabs(self->a_y_ - self->pan_y_) < 0.4) {
                self->zoom_ = self->a_z_;
                self->pan_x_ = self->a_x_;
                self->pan_y_ = self->a_y_;
                self->anim_ = false;
            }
            self->invalidate_cache();
            if (self->on_zoom_changed) self->on_zoom_changed(self->zoom_);
            gtk_widget_queue_draw(self->area_);
        } else if (self->glide_) {
            self->pan_x_ += self->vx_ * dt;
            self->pan_y_ += self->vy_ * dt;
            double f = std::pow(0.5, dt * 7.0);
            self->vx_ *= f;
            self->vy_ *= f;
            if (std::fabs(self->vx_) + std::fabs(self->vy_) < 25.0) {
                self->glide_ = false;
            }
            self->invalidate_cache();
            gtk_widget_queue_draw(self->area_);
        }

        if (!self->anim_ && !self->glide_) {
            self->anim_id_ = 0;
            return G_SOURCE_REMOVE;
        }
        return G_SOURCE_CONTINUE;
    }

    static void cb_realize(GtkWidget* w, gpointer) {
        // CRITICAL for buttery pen smoothing: disable GDK motion compression so we receive
        // every raw 120Hz+ touch/stylus sample with exact timestamps!
        GdkWindow* gwin = gtk_widget_get_window(w);
        if (gwin) gdk_window_set_event_compression(gwin, FALSE);
    }

    static void cb_size_alloc(GtkWidget*, GtkAllocation* alloc, gpointer data) {
        auto* self = static_cast<PadView*>(data);
        if (alloc->width != (int)self->view_w_ || alloc->height != (int)self->view_h_) {
            self->view_w_ = std::max(1, alloc->width);
            self->view_h_ = std::max(1, alloc->height);
            self->invalidate_cache();
        }
    }

    void render_grid(cairo_t* cr, int w, int h) {
        cairo_set_source_rgb(cr, 0x1d / 255.0, 0x20 / 255.0, 0x21 / 255.0);
        cairo_paint(cr);
        if (grid_ == "none") return;

        double mult = (zoom_ < 0.5) ? ((zoom_ < 0.3) ? 4.0 : 2.0) : 1.0;
        double gstep = GRID_STEP * zoom_ * mult;
        if (gstep < 8.0) gstep = 8.0;
        double gox = std::fmod(std::fmod(pan_x_, gstep) + gstep, gstep);
        double goy = std::fmod(std::fmod(pan_y_, gstep) + gstep, gstep);

        if (grid_ == "lines") {
            cairo_set_source_rgba(cr, 0xeb / 255.0, 0xdb / 255.0, 0xb2 / 255.0, 0.065);
            cairo_set_line_width(cr, 1.0);
            for (double x = gox; x <= w; x += gstep) {
                cairo_move_to(cr, std::floor(x) + 0.5, 0);
                cairo_line_to(cr, std::floor(x) + 0.5, h);
            }
            for (double y = goy; y <= h; y += gstep) {
                cairo_move_to(cr, 0, std::floor(y) + 0.5);
                cairo_line_to(cr, w, std::floor(y) + 0.5);
            }
            cairo_stroke(cr);
        } else if (grid_ == "dots") {
            cairo_set_source_rgba(cr, 0xeb / 255.0, 0xdb / 255.0, 0xb2 / 255.0, 0.22);
            for (double x = gox; x <= w; x += gstep) {
                for (double y = goy; y <= h; y += gstep) {
                    cairo_arc(cr, x, y, 1.2, 0, 2.0 * M_PI);
                    cairo_fill(cr);
                }
            }
        }
    }

    void rebuild_cache(int w, int h, int scale) {
        if (!cache_surf_ || cache_w_ != w || cache_h_ != h || cache_scale_ != scale) {
            destroy_cache();
            cache_surf_ = cairo_image_surface_create(CAIRO_FORMAT_RGB24, w * scale, h * scale);
            cairo_surface_set_device_scale(cache_surf_, scale, scale);
            cache_w_ = w; cache_h_ = h; cache_scale_ = scale;
        }
        cairo_t* cr = cairo_create(cache_surf_);
        cairo_set_antialias(cr, CAIRO_ANTIALIAS_GOOD);
        render_grid(cr, w, h);

        // Viewport culling in world coordinates
        double vx0 = -pan_x_ / zoom_ - 40.0;
        double vx1 = (w - pan_x_) / zoom_ + 40.0;
        double vy0 = -pan_y_ / zoom_ - 40.0;
        double vy1 = (h - pan_y_) / zoom_ + 40.0;

        cairo_save(cr);
        cairo_translate(cr, pan_x_, pan_y_);
        cairo_scale(cr, zoom_, zoom_);
        for (const auto& s : strokes_) {
            if (sel_moving_ && sel_.count(s.id)) continue;  // moving strokes drawn live on top
            if (s.bbox.x1 < vx0 || s.bbox.x0 > vx1 || s.bbox.y1 < vy0 || s.bbox.y0 > vy1) continue;
            draw_smooth_stroke(cr, s.pts, palette_color(s.color), s.width);
        }
        cairo_restore(cr);
        cairo_destroy(cr);
        cache_dirty_ = false;
    }

    static gboolean cb_draw(GtkWidget* w, cairo_t* cr, gpointer data) {
        auto* self = static_cast<PadView*>(data);
        int width = gtk_widget_get_allocated_width(w);
        int height = gtk_widget_get_allocated_height(w);
        int scale = gtk_widget_get_scale_factor(w);
        self->view_w_ = std::max(1, width);
        self->view_h_ = std::max(1, height);

        if (self->cache_dirty_ || !self->cache_surf_ ||
            self->cache_w_ != width || self->cache_h_ != height || self->cache_scale_ != scale) {
            self->rebuild_cache(width, height, scale);
        }

        // Fast blit of grid + committed strokes (<0.2 ms)
        cairo_set_source_surface(cr, self->cache_surf_, 0, 0);
        cairo_paint(cr);

        cairo_set_antialias(cr, CAIRO_ANTIALIAS_GOOD);

        // Live overlays (active stroke, moving selection, selection box)
        cairo_save(cr);
        cairo_translate(cr, self->pan_x_, self->pan_y_);
        cairo_scale(cr, self->zoom_, self->zoom_);

        if (self->sel_moving_) {
            cairo_save(cr);
            cairo_translate(cr, self->sel_dx_, self->sel_dy_);
            for (const auto& s : self->strokes_) {
                if (self->sel_.count(s.id)) {
                    draw_smooth_stroke(cr, s.pts, palette_color(s.color), s.width);
                }
            }
            cairo_restore(cr);
        }

        if (!self->cur_.empty()) {
            draw_smooth_stroke(cr, self->cur_, palette_color(self->pen_color_), self->pen_width_);
        }

        BBox sbb = self->sel_bbox();
        if (sbb.valid()) {
            double pad = 8.0 / self->zoom_;
            cairo_set_source_rgba(cr, 0xd8 / 255.0, 0xa6 / 255.0, 0x57 / 255.0, 0.9);
            cairo_set_line_width(cr, 1.5 / self->zoom_);
            double dashes[] = {5.0 / self->zoom_, 4.0 / self->zoom_};
            cairo_set_dash(cr, dashes, 2, 0);
            cairo_rectangle(cr, sbb.x0 - pad + self->sel_dx_, sbb.y0 - pad + self->sel_dy_,
                            (sbb.x1 - sbb.x0) + 2 * pad, (sbb.y1 - sbb.y0) + 2 * pad);
            cairo_stroke(cr);
            cairo_set_dash(cr, nullptr, 0, 0);
        }

        if (self->has_sel_box_) {
            double x0 = std::min(self->sb_x0_, self->sb_x1_);
            double y0 = std::min(self->sb_y0_, self->sb_y1_);
            double rw = std::fabs(self->sb_x1_ - self->sb_x0_);
            double rh = std::fabs(self->sb_y1_ - self->sb_y0_);
            cairo_set_source_rgba(cr, 0xd8 / 255.0, 0xa6 / 255.0, 0x57 / 255.0, 0.12);
            cairo_rectangle(cr, x0, y0, rw, rh);
            cairo_fill(cr);
            cairo_set_source_rgba(cr, 0xd8 / 255.0, 0xa6 / 255.0, 0x57 / 255.0, 0.9);
            cairo_set_line_width(cr, 1.2 / self->zoom_);
            cairo_rectangle(cr, x0, y0, rw, rh);
            cairo_stroke(cr);
        }
        cairo_restore(cr);

        if (self->has_eraser_) {
            cairo_set_source_rgba(cr, 0xeb / 255.0, 0xdb / 255.0, 0xb2 / 255.0, 0.65);
            cairo_set_line_width(cr, 1.5);
            cairo_arc(cr, self->eraser_x_, self->eraser_y_, ERASER_R, 0, 2.0 * M_PI);
            cairo_stroke(cr);
        }

        if (self->strokes_.empty() && self->cur_.empty()) {
            const char* hint = "draw here · two fingers pan & pinch · two-finger tap for zen";
            cairo_select_font_face(cr, "sans-serif", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_NORMAL);
            cairo_set_font_size(cr, 13);
            cairo_text_extents_t ext;
            cairo_text_extents(cr, hint, &ext);
            cairo_set_source_rgba(cr, 0xeb / 255.0, 0xdb / 255.0, 0xb2 / 255.0, 0.28);
            cairo_move_to(cr, (width - ext.width) * 0.5, height * 0.5);
            cairo_show_text(cr, hint);
        }
        return FALSE;
    }

    // ---- Single-finger / stylus / mouse drawing & editing ----
    void begin_single(double sx, double sy, guint32 t) {
        stop_anim();
        drawing_down_ = true;
        double wx = (sx - pan_x_) / zoom_;
        double wy = (sy - pan_y_) / zoom_;

        if (tool_ == Tool::Pen) {
            smoother_.reset();
            Pt f = smoother_.filter(wx, wy, t / 1000.0);
            cur_.clear();
            cur_.push_back(f);
        } else if (tool_ == Tool::Erase) {
            has_eraser_ = true;
            eraser_x_ = sx; eraser_y_ = sy;
            erased_batch_.clear();
            erase_at(wx, wy);
        } else {
            BBox sbb = sel_bbox();
            double pad = 10.0 / zoom_;
            if (sbb.valid() && wx > sbb.x0 - pad && wx < sbb.x1 + pad &&
                wy > sbb.y0 - pad && wy < sbb.y1 + pad) {
                sel_moving_ = true;
                sel_start_x_ = wx; sel_start_y_ = wy;
                sel_dx_ = 0; sel_dy_ = 0;
                invalidate_cache();
            } else {
                sel_.clear();
                if (on_selection_changed) on_selection_changed(0);
                has_sel_box_ = true;
                sb_x0_ = sb_x1_ = wx;
                sb_y0_ = sb_y1_ = wy;
            }
        }
        gtk_widget_queue_draw(area_);
    }

    void move_single(double sx, double sy, guint32 t) {
        if (!drawing_down_) return;
        double wx = (sx - pan_x_) / zoom_;
        double wy = (sy - pan_y_) / zoom_;

        if (tool_ == Tool::Pen) {
            Pt f = smoother_.filter(wx, wy, t / 1000.0);
            double min_d = 1.4 / zoom_;
            if (cur_.empty() || std::hypot(f.x - cur_.back().x, f.y - cur_.back().y) >= min_d) {
                if (cur_.size() < 2000) cur_.push_back(f);
            }
        } else if (tool_ == Tool::Erase) {
            has_eraser_ = true;
            eraser_x_ = sx; eraser_y_ = sy;
            erase_at(wx, wy);
        } else {
            if (sel_moving_) {
                sel_dx_ = wx - sel_start_x_;
                sel_dy_ = wy - sel_start_y_;
            } else if (has_sel_box_) {
                sb_x1_ = wx; sb_y1_ = wy;
            }
        }
        gtk_widget_queue_draw(area_);
    }

    void end_single() {
        if (!drawing_down_) return;
        drawing_down_ = false;

        if (tool_ == Tool::Pen && !cur_.empty()) {
            Stroke s;
            s.id = (int64_t)(rng_() % 999999999ULL) + 1;
            s.color = pen_color_;
            s.width = pen_width_;
            double eps = smoother_.level() == 0 ? 0.15 : (smoother_.level() == 1 ? 0.30 : 0.45);
            s.pts = simplify_points(cur_, eps);
            // Round coordinates cleanly to 0.1 for compact JSON
            for (auto& q : s.pts) {
                q.x = std::round(q.x * 10.0) / 10.0;
                q.y = std::round(q.y * 10.0) / 10.0;
            }
            s.recompute_bbox();
            strokes_.push_back(s);
            mine_.push_back(s.id);
            cur_.clear();
            invalidate_cache();
            if (on_stroke_added) on_stroke_added(s);
        } else if (tool_ == Tool::Erase) {
            has_eraser_ = false;
            if (!erased_batch_.empty()) {
                if (on_strokes_deleted) on_strokes_deleted(erased_batch_);
                erased_batch_.clear();
            }
        } else if (tool_ == Tool::Select) {
            if (sel_moving_) {
                double dx = std::round(sel_dx_ * 10.0) / 10.0;
                double dy = std::round(sel_dy_ * 10.0) / 10.0;
                if (std::fabs(dx) + std::fabs(dy) > 0.01) {
                    std::vector<int64_t> moved(sel_.begin(), sel_.end());
                    for (auto& s : strokes_) {
                        if (sel_.count(s.id)) {
                            for (auto& q : s.pts) { q.x += dx; q.y += dy; }
                            s.recompute_bbox();
                        }
                    }
                    if (on_strokes_moved) on_strokes_moved(moved, dx, dy);
                }
                sel_moving_ = false;
                sel_dx_ = sel_dy_ = 0.0;
                invalidate_cache();
            } else if (has_sel_box_) {
                double x0 = std::min(sb_x0_, sb_x1_), x1 = std::max(sb_x0_, sb_x1_);
                double y0 = std::min(sb_y0_, sb_y1_), y1 = std::max(sb_y0_, sb_y1_);
                sel_.clear();
                for (const auto& s : strokes_) {
                    double cx = (s.bbox.x0 + s.bbox.x1) * 0.5;
                    double cy = (s.bbox.y0 + s.bbox.y1) * 0.5;
                    if (cx > x0 && cx < x1 && cy > y0 && cy < y1) sel_.insert(s.id);
                }
                has_sel_box_ = false;
                if (on_selection_changed) on_selection_changed(sel_.size());
            }
        }
        gtk_widget_queue_draw(area_);
    }

    void erase_at(double wx, double wy) {
        double ez = ERASER_R / zoom_;
        std::vector<int64_t> hit;
        for (const auto& s : strokes_) {
            if (stroke_hit_eraser(s, wx, wy, ez)) hit.push_back(s.id);
        }
        if (!hit.empty()) {
            std::set<int64_t> hset(hit.begin(), hit.end());
            strokes_.erase(std::remove_if(strokes_.begin(), strokes_.end(),
                [&](const Stroke& s) { return hset.count(s.id) > 0; }), strokes_.end());
            erased_batch_.insert(erased_batch_.end(), hit.begin(), hit.end());
            invalidate_cache();
        }
    }

    // ---- Multi-touch handler (1 finger = draw, 2 fingers = pan/pinch/zen-tap) ----
    static gboolean cb_touch(GtkWidget*, GdkEventTouch* ev, gpointer data) {
        auto* self = static_cast<PadView*>(data);
        if (ev->type == GDK_TOUCH_BEGIN) {
            self->touches_[ev->sequence] = {ev->x, ev->y};
            if (self->touches_.size() == 1) {
                self->panning_ = false;
                self->begin_single(ev->x, ev->y, ev->time);
            } else if (self->touches_.size() >= 2) {
                // Cancel any partial 1-finger stroke when 2nd finger lands
                self->drawing_down_ = false;
                self->cur_.clear();
                self->has_sel_box_ = false;
                self->sel_moving_ = false;
                self->has_eraser_ = false;
                self->stop_anim();

                auto it = self->touches_.begin();
                TouchPt a = it->second; ++it; TouchPt b = it->second;
                self->last_mid_x_ = (a.x + b.x) * 0.5;
                self->last_mid_y_ = (a.y + b.y) * 0.5;
                self->last_dist_ = std::max(1.0, std::hypot(a.x - b.x, a.y - b.y));
                if (!self->panning_) {
                    self->pinch_z0_ = self->zoom_;
                    self->two_moved_ = 0.0;
                    self->vx_ = self->vy_ = 0.0;
                }
                self->prev_pan_t_ = ev->time;
                self->panning_ = true;
                gtk_widget_queue_draw(self->area_);
            }
            return TRUE;
        }
        if (ev->type == GDK_TOUCH_UPDATE) {
            auto it = self->touches_.find(ev->sequence);
            if (it == self->touches_.end()) return TRUE;
            it->second = {ev->x, ev->y};
            if (self->touches_.size() == 1 && !self->panning_) {
                self->move_single(ev->x, ev->y, ev->time);
            } else if (self->touches_.size() >= 2) {
                auto i = self->touches_.begin();
                TouchPt a = i->second; ++i; TouchPt b = i->second;
                double mx = (a.x + b.x) * 0.5;
                double my = (a.y + b.y) * 0.5;
                double d = std::max(1.0, std::hypot(a.x - b.x, a.y - b.y));
                double nz = std::clamp(self->zoom_ * (d / self->last_dist_), MIN_Z * 0.6, MAX_Z * 1.4);
                self->pan_x_ = mx - (self->last_mid_x_ - self->pan_x_) / self->zoom_ * nz;
                self->pan_y_ = my - (self->last_mid_y_ - self->pan_y_) / self->zoom_ * nz;
                self->zoom_ = nz;

                double dt = (ev->time > self->prev_pan_t_) ? (ev->time - self->prev_pan_t_) / 1000.0 : (1.0 / 60.0);
                if (dt > 0.001 && dt < 0.2) {
                    self->vx_ = self->vx_ * 0.65 + ((mx - self->last_mid_x_) / dt) * 0.35;
                    self->vy_ = self->vy_ * 0.65 + ((my - self->last_mid_y_) / dt) * 0.35;
                }
                self->two_moved_ += std::fabs(mx - self->last_mid_x_) +
                                    std::fabs(my - self->last_mid_y_) +
                                    std::fabs(d - self->last_dist_);
                self->last_mid_x_ = mx;
                self->last_mid_y_ = my;
                self->last_dist_ = d;
                self->prev_pan_t_ = ev->time;
                self->invalidate_cache();
                if (self->on_zoom_changed) self->on_zoom_changed(self->zoom_);
                gtk_widget_queue_draw(self->area_);
            }
            return TRUE;
        }
        if (ev->type == GDK_TOUCH_END || ev->type == GDK_TOUCH_CANCEL) {
            self->touches_.erase(ev->sequence);
            if (self->touches_.empty()) {
                if (self->panning_) {
                    if (self->two_moved_ < 16.0) {
                        if (self->on_toggle_zen) self->on_toggle_zen();
                    } else if (self->zoom_ < MIN_Z || self->zoom_ > MAX_Z) {
                        double nz = std::clamp(self->zoom_, MIN_Z, MAX_Z);
                        self->a_x_ = self->last_mid_x_ - (self->last_mid_x_ - self->pan_x_) / self->zoom_ * nz;
                        self->a_y_ = self->last_mid_y_ - (self->last_mid_y_ - self->pan_y_) / self->zoom_ * nz;
                        self->a_z_ = nz;
                        self->anim_ = true;
                        self->ensure_anim();
                    } else {
                        double zr = self->zoom_ / std::max(self->pinch_z0_, 0.01);
                        double zk = std::clamp(1.0 - 2.0 * (std::max(zr, 1.0 / zr) - 1.0), 0.15, 1.0);
                        self->vx_ = std::clamp(self->vx_ * zk, -4000.0, 4000.0);
                        self->vy_ = std::clamp(self->vy_ * zk, -4000.0, 4000.0);
                        if (std::fabs(self->vx_) + std::fabs(self->vy_) > 200.0) {
                            self->glide_ = true;
                            self->ensure_anim();
                        }
                    }
                    self->panning_ = false;
                } else {
                    self->end_single();
                }
            }
            return TRUE;
        }
        return FALSE;
    }

    // ---- Mouse / stylus fallback (ignores touch-emulated events) ----
    static gboolean cb_button_press(GtkWidget* w, GdkEventButton* ev, gpointer data) {
        if (gdk_event_get_pointer_emulated((GdkEvent*)ev)) return FALSE;
        auto* self = static_cast<PadView*>(data);
        gtk_widget_grab_focus(w);
        if (ev->button == 1) {
            self->begin_single(ev->x, ev->y, ev->time);
            return TRUE;
        }
        if (ev->button == 2 || ev->button == 3) {
            self->stop_anim();
            self->mouse_pan_ = true;
            self->mouse_pan_x_ = ev->x;
            self->mouse_pan_y_ = ev->y;
            return TRUE;
        }
        return FALSE;
    }

    static gboolean cb_motion(GtkWidget*, GdkEventMotion* ev, gpointer data) {
        if (gdk_event_get_pointer_emulated((GdkEvent*)ev)) return FALSE;
        auto* self = static_cast<PadView*>(data);
        if (self->mouse_pan_) {
            self->pan_x_ += ev->x - self->mouse_pan_x_;
            self->pan_y_ += ev->y - self->mouse_pan_y_;
            self->mouse_pan_x_ = ev->x;
            self->mouse_pan_y_ = ev->y;
            self->invalidate_cache();
            gtk_widget_queue_draw(self->area_);
            return TRUE;
        }
        if (self->drawing_down_) {
            self->move_single(ev->x, ev->y, ev->time);
            return TRUE;
        }
        return FALSE;
    }

    static gboolean cb_button_release(GtkWidget*, GdkEventButton* ev, gpointer data) {
        if (gdk_event_get_pointer_emulated((GdkEvent*)ev)) return FALSE;
        auto* self = static_cast<PadView*>(data);
        if (ev->button == 1 && self->drawing_down_) {
            self->end_single();
            return TRUE;
        }
        if ((ev->button == 2 || ev->button == 3) && self->mouse_pan_) {
            self->mouse_pan_ = false;
            return TRUE;
        }
        return FALSE;
    }

    static gboolean cb_scroll(GtkWidget*, GdkEventScroll* ev, gpointer data) {
        auto* self = static_cast<PadView*>(data);
        self->stop_anim();
        double dx = 0.0, dy = 0.0;
        if (ev->direction == GDK_SCROLL_SMOOTH) {
            gdk_event_get_scroll_deltas((GdkEvent*)ev, &dx, &dy);
        } else if (ev->direction == GDK_SCROLL_UP) dy = -1.0;
        else if (ev->direction == GDK_SCROLL_DOWN) dy = 1.0;
        else if (ev->direction == GDK_SCROLL_LEFT) dx = -1.0;
        else if (ev->direction == GDK_SCROLL_RIGHT) dx = 1.0;

        if (ev->state & GDK_CONTROL_MASK) {
            double nz = std::clamp(self->zoom_ * std::pow(1.15, -dy), MIN_Z, MAX_Z);
            self->pan_x_ = ev->x - (ev->x - self->pan_x_) / self->zoom_ * nz;
            self->pan_y_ = ev->y - (ev->y - self->pan_y_) / self->zoom_ * nz;
            self->zoom_ = nz;
            if (self->on_zoom_changed) self->on_zoom_changed(self->zoom_);
        } else {
            self->pan_x_ -= dx * 36.0;
            self->pan_y_ -= dy * 36.0;
        }
        self->invalidate_cache();
        gtk_widget_queue_draw(self->area_);
        return TRUE;
    }
};

}  // namespace ink
