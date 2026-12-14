#pragma once
#include <cairo.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

namespace ink {

struct Pt {
    double x = 0.0;
    double y = 0.0;
};

struct BBox {
    double x0 = 1e9, y0 = 1e9, x1 = -1e9, y1 = -1e9;
    bool valid() const { return x0 <= x1 && y0 <= y1; }
    void expand(double x, double y) {
        if (x < x0) x0 = x;
        if (y < y0) y0 = y;
        if (x > x1) x1 = x;
        if (y > y1) y1 = y;
    }
};

struct Stroke {
    int64_t id = 0;
    std::string color = "foreground";
    double width = 3.0;
    std::vector<Pt> pts;
    BBox bbox;

    void recompute_bbox() {
        bbox = BBox{};
        for (const auto& q : pts) bbox.expand(q.x, q.y);
    }
};

struct RGBA {
    double r, g, b, a;
};

// Gruvbox Material Dark palette matching Mango
inline RGBA palette_color(const std::string& name) {
    if (name == "accent")     return {0xd8 / 255.0, 0xa6 / 255.0, 0x57 / 255.0, 1.0};
    if (name == "red")        return {0xea / 255.0, 0x69 / 255.0, 0x62 / 255.0, 1.0};
    if (name == "green")      return {0xa9 / 255.0, 0xb6 / 255.0, 0x65 / 255.0, 1.0};
    if (name == "yellow")     return {0xe7 / 255.0, 0x8a / 255.0, 0x4e / 255.0, 1.0};
    if (name == "blue")       return {0x7d / 255.0, 0xae / 255.0, 0xa3 / 255.0, 1.0};
    if (name == "magenta")    return {0xd3 / 255.0, 0x86 / 255.0, 0x9b / 255.0, 1.0};
    if (name == "orange")     return {0xe7 / 255.0, 0x8a / 255.0, 0x4e / 255.0, 1.0};
    // "foreground"
    return {0xeb / 255.0, 0xdb / 255.0, 0xb2 / 255.0, 1.0};
}

// ---------------------------------------------------------------------------
// 1€ (One-Euro) adaptive low-pass filter for jitter-free, low-latency ink
// Casiez, Roussel, Vogel (CHI 2012)
// ---------------------------------------------------------------------------
class OneEuro1D {
public:
    double min_cutoff = 1.8;
    double beta = 0.007;
    double d_cutoff = 1.0;

    void reset() { initialized_ = false; }

    double filter(double x, double dt) {
        if (!initialized_) {
            initialized_ = true;
            x_prev_ = x;
            dx_prev_ = 0.0;
            return x;
        }
        if (dt <= 1e-4) dt = 1.0 / 120.0;
        double dx = (x - x_prev_) / dt;
        double a_d = alpha(d_cutoff, dt);
        double dx_hat = a_d * dx + (1.0 - a_d) * dx_prev_;
        double cutoff = min_cutoff + beta * std::fabs(dx_hat);
        double a = alpha(cutoff, dt);
        double x_hat = a * x + (1.0 - a) * x_prev_;
        x_prev_ = x_hat;
        dx_prev_ = dx_hat;
        return x_hat;
    }

private:
    static double alpha(double cutoff, double dt) {
        double r = 2.0 * M_PI * cutoff * dt;
        return r / (r + 1.0);
    }
    bool initialized_ = false;
    double x_prev_ = 0.0;
    double dx_prev_ = 0.0;
};

class PenSmoother {
public:
    // level: 0 = off, 1 = crisp (default), 2 = silky
    void set_level(int level) {
        level_ = std::clamp(level, 0, 2);
        if (level_ == 1) {
            fx_.min_cutoff = 2.4; fx_.beta = 0.012;
            fy_.min_cutoff = 2.4; fy_.beta = 0.012;
        } else if (level_ == 2) {
            fx_.min_cutoff = 1.3; fx_.beta = 0.005;
            fy_.min_cutoff = 1.3; fy_.beta = 0.005;
        }
    }

    int level() const { return level_; }

    void reset() {
        fx_.reset();
        fy_.reset();
        last_t_ = -1.0;
    }

    Pt filter(double x, double y, double t_sec) {
        if (level_ == 0) return {x, y};
        double dt = (last_t_ >= 0.0) ? (t_sec - last_t_) : (1.0 / 120.0);
        if (dt < 0.001 || dt > 0.25) dt = 1.0 / 120.0;
        last_t_ = t_sec;
        return {fx_.filter(x, dt), fy_.filter(y, dt)};
    }

private:
    int level_ = 1;
    OneEuro1D fx_, fy_;
    double last_t_ = -1.0;
};

// ---------------------------------------------------------------------------
// Light Ramer-Douglas-Peucker simplification on stroke finish
// Keeps JSON compact while preserving smooth curves
// ---------------------------------------------------------------------------
inline double pt_seg_dist2(const Pt& p, const Pt& a, const Pt& b) {
    double dx = b.x - a.x, dy = b.y - a.y;
    double len2 = dx * dx + dy * dy;
    if (len2 < 1e-9) {
        double ex = p.x - a.x, ey = p.y - a.y;
        return ex * ex + ey * ey;
    }
    double t = std::clamp(((p.x - a.x) * dx + (p.y - a.y) * dy) / len2, 0.0, 1.0);
    double cx = a.x + t * dx, cy = a.y + t * dy;
    double ex = p.x - cx, ey = p.y - cy;
    return ex * ex + ey * ey;
}

inline void rdp_rec(const std::vector<Pt>& pts, size_t a, size_t b, double eps2, std::vector<bool>& keep) {
    if (b <= a + 1) return;
    double max_d2 = -1.0;
    size_t idx = a;
    for (size_t i = a + 1; i < b; ++i) {
        double d2 = pt_seg_dist2(pts[i], pts[a], pts[b]);
        if (d2 > max_d2) {
            max_d2 = d2;
            idx = i;
        }
    }
    if (max_d2 > eps2) {
        keep[idx] = true;
        rdp_rec(pts, a, idx, eps2, keep);
        rdp_rec(pts, idx, b, eps2, keep);
    }
}

inline std::vector<Pt> simplify_points(const std::vector<Pt>& pts, double eps = 0.3) {
    if (pts.size() <= 3 || eps <= 0.0) return pts;
    std::vector<bool> keep(pts.size(), false);
    keep.front() = true;
    keep.back() = true;
    rdp_rec(pts, 0, pts.size() - 1, eps * eps, keep);
    std::vector<Pt> out;
    out.reserve(pts.size());
    for (size_t i = 0; i < pts.size(); ++i) {
        if (keep[i]) out.push_back(pts[i]);
    }
    return out;
}

// ---------------------------------------------------------------------------
// Centripetal Catmull-Rom -> Cubic Bezier stroke rendering in Cairo
// Eliminates polyline jaggies and never overshoots sharp handwriting corners
// ---------------------------------------------------------------------------
inline void draw_smooth_stroke(cairo_t* cr, const std::vector<Pt>& pts, const RGBA& col, double width) {
    size_t n = pts.size();
    if (n == 0) return;
    cairo_set_source_rgba(cr, col.r, col.g, col.b, col.a);
    if (n == 1) {
        cairo_arc(cr, pts[0].x, pts[0].y, width * 0.5 + 0.35, 0.0, 2.0 * M_PI);
        cairo_fill(cr);
        return;
    }
    cairo_set_line_width(cr, width);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);

    if (n == 2) {
        cairo_move_to(cr, pts[0].x, pts[0].y);
        cairo_line_to(cr, pts[1].x, pts[1].y);
        cairo_stroke(cr);
        return;
    }

    // Centripetal Catmull-Rom spline converted segment-by-segment to cubic Bezier
    cairo_move_to(cr, pts[0].x, pts[0].y);
    for (size_t i = 0; i + 1 < n; ++i) {
        const Pt& p0 = (i == 0) ? pts[0] : pts[i - 1];
        const Pt& p1 = pts[i];
        const Pt& p2 = pts[i + 1];
        const Pt& p3 = (i + 2 < n) ? pts[i + 2] : pts[n - 1];

        auto dist_sqrt = [](const Pt& a, const Pt& b) {
            double d = std::hypot(b.x - a.x, b.y - a.y);
            return std::sqrt(std::max(d, 1e-4));
        };

        double d1 = dist_sqrt(p0, p1);
        double d2 = dist_sqrt(p1, p2);
        double d3 = dist_sqrt(p2, p3);

        // Tangents at p1 and p2 (Barry-Goldman centripetal formulation)
        double m1x = 0.0, m1y = 0.0;
        if (i > 0) {
            double denom = d1 * (d1 + d2);
            double a = (d1 * d1) / denom;
            double b = (d2 * d2) / denom;
            // Fallback safe tangent
            double t1x = (p2.x - p1.x) / d2 - (p2.x - p0.x) / (d1 + d2) + (p1.x - p0.x) / d1;
            double t1y = (p2.y - p1.y) / d2 - (p2.y - p0.y) / (d1 + d2) + (p1.y - p0.y) / d1;
            (void)a; (void)b;
            m1x = t1x * d2;
            m1y = t1y * d2;
        } else {
            m1x = p2.x - p1.x;
            m1y = p2.y - p1.y;
        }

        double m2x = 0.0, m2y = 0.0;
        if (i + 2 < n) {
            double t2x = (p3.x - p2.x) / d3 - (p3.x - p1.x) / (d2 + d3) + (p2.x - p1.x) / d2;
            double t2y = (p3.y - p2.y) / d3 - (p3.y - p1.y) / (d2 + d3) + (p2.y - p1.y) / d2;
            m2x = t2x * d2;
            m2y = t2y * d2;
        } else {
            m2x = p2.x - p1.x;
            m2y = p2.y - p1.y;
        }

        // Convert Hermite tangents to cubic Bezier control points
        double c1x = p1.x + m1x / 3.0;
        double c1y = p1.y + m1y / 3.0;
        double c2x = p2.x - m2x / 3.0;
        double c2y = p2.y - m2y / 3.0;

        cairo_curve_to(cr, c1x, c1y, c2x, c2y, p2.x, p2.y);
    }
    cairo_stroke(cr);
}

inline bool stroke_hit_eraser(const Stroke& s, double px, double py, double r) {
    if (!s.bbox.valid()) return false;
    if (px < s.bbox.x0 - r || px > s.bbox.x1 + r || py < s.bbox.y0 - r || py > s.bbox.y1 + r)
        return false;
    double r2 = r * r;
    if (s.pts.size() == 1) {
        double dx = s.pts[0].x - px, dy = s.pts[0].y - py;
        return dx * dx + dy * dy <= r2;
    }
    Pt p{px, py};
    for (size_t i = 0; i + 1 < s.pts.size(); ++i) {
        if (pt_seg_dist2(p, s.pts[i], s.pts[i + 1]) <= r2) return true;
    }
    return false;
}

}  // namespace ink
