"""
Touch-friendly Daily Wallpaper & Global Dark Theme panel embedded in notif-drawer.
All actions run asynchronously off the GTK main thread so touch scrolling & UI stay 120Hz smooth.
"""
import fcntl
import json
import os
import subprocess
import threading
import tomllib

import gi
gi.require_version("Gtk", "3.0")
gi.require_version("GdkPixbuf", "2.0")
from gi.repository import Gtk, Gdk, GdkPixbuf, GLib, Pango

HOME = os.path.expanduser("~")
DATA_DIR = os.path.join(HOME, ".local", "share", "daily-bg")
BUFFER_DIR = os.path.join(DATA_DIR, "buffer")
HISTORY_DIR = os.path.join(DATA_DIR, "history")
STATE_FILE = os.path.join(DATA_DIR, "state.json")
BUFFER_FILE = os.path.join(BUFFER_DIR, "buffer.json")
HISTORY_FILE = os.path.join(HISTORY_DIR, "history.json")
FAVS_FILE = os.path.join(HOME, ".config", "daily-bg", "favorites.json")
CFG_FILE = os.path.join(HOME, ".config", "daily-bg", "config.json")
STYLE_TOML = os.path.join(HOME, ".config", "omalauncher", "style", "style.toml")
USER_THEMES_DIR = os.path.join(HOME, ".config", "omarchy", "themes")
SYS_THEMES_DIR = os.path.join(HOME, ".local", "share", "omarchy", "themes")
OMA_BG_DIR = os.path.join(HOME, ".config", "omarchy", "backgrounds")
MANGO_WP = os.path.join(HOME, ".cache", "omamango", "wallpaper-opt.jpg")
REFILL_LOCK = os.path.join(os.environ.get("XDG_RUNTIME_DIR", "/run/user/0"), "daily-bg-refill.lock")
DAILY_BG_BIN = "/opt/omamango/daily-bg"

PANEL_CSS = """
.dbg-hero {
  background-color: @bg;
  border: 1.5px solid alpha(@accent, 0.40);
  border-radius: 18px;
  padding: 12px;
}
.dbg-card {
  background-color: @bg;
  border: 1px solid alpha(@fg, 0.12);
  border-radius: 16px;
  padding: 10px 12px;
}
.dbg-card-active {
  border-color: @accent;
}
.dbg-section {
  color: @accent;
  font-weight: bold;
  font-size: 12.5pt;
  margin-top: 4px;
}
.dbg-title {
  color: @fg_bright;
  font-weight: bold;
  font-size: 13pt;
}
.dbg-sub {
  color: @fg_dim;
  font-size: 10.8pt;
}
.dbg-muted {
  color: @muted;
  font-size: 10pt;
}
.dbg-pill {
  background-color: alpha(@accent, 0.16);
  color: @accent;
  border-radius: 10px;
  padding: 2px 9px;
  font-size: 9.8pt;
  font-weight: bold;
}
.dbg-pill-paused {
  background-color: alpha(@yellow, 0.22);
  color: @yellow;
}
.dbg-pill-custom {
  background-color: alpha(@magenta, 0.20);
  color: @magenta;
}
button.dbg-primary {
  background-color: @accent;
  color: @bg_darker;
  border-color: @accent;
  font-weight: bold;
  min-height: 48px;
  border-radius: 14px;
  padding: 0 14px;
}
button.dbg-primary:hover {
  background-color: alpha(@accent, 0.88);
}
button.dbg-btn {
  min-height: 48px;
  min-width: 48px;
  border-radius: 14px;
  background-color: @surface;
  color: @fg_bright;
  border: 1px solid alpha(@fg, 0.16);
  padding: 0 12px;
  font-size: 11.5pt;
  font-weight: bold;
}
button.dbg-btn:hover {
  background-color: @surface_hi;
  border-color: @accent;
}
button.dbg-btn-fav {
  color: @yellow;
  border-color: alpha(@yellow, 0.35);
}
button.dbg-btn-danger {
  color: @red;
  border-color: alpha(@red, 0.35);
}
button.dbg-scheme {
  min-height: 44px;
  border-radius: 13px;
  background-color: @surface;
  color: @fg;
  border: 1px solid alpha(@fg, 0.14);
  padding: 0 11px;
  font-size: 10.5pt;
}
button.dbg-scheme-active {
  background-color: alpha(@accent, 0.22);
  color: @fg_bright;
  border: 1.5px solid @accent;
  font-weight: bold;
}
.dbg-toast {
  background-color: alpha(@accent, 0.18);
  color: @fg_bright;
  border: 1px solid alpha(@accent, 0.45);
  border-radius: 12px;
  padding: 8px 12px;
  font-size: 11pt;
}
"""


def _load_json(path, default):
    try:
        with open(path, "r", encoding="utf-8") as f:
            return json.load(f)
    except Exception:
        return default


def _read_style_toml():
    try:
        with open(STYLE_TOML, "rb") as f:
            d = tomllib.load(f)
        return str(d.get("theme") or ""), str(d.get("background") or "")
    except Exception:
        return "", ""


def _find_theme_dir(name):
    if not name:
        return None
    for base in (USER_THEMES_DIR, SYS_THEMES_DIR):
        p = os.path.join(base, name)
        if os.path.isdir(p) and os.path.isfile(os.path.join(p, "colors.toml")):
            return p
    return None


def _load_theme_colors(name):
    tdir = _find_theme_dir(name)
    if not tdir:
        return None
    try:
        with open(os.path.join(tdir, "colors.toml"), "rb") as f:
            c = tomllib.load(f)
        if str(c.get("mode", "")).lower() == "light":
            return None
        return c
    except Exception:
        return None


def _is_fav_theme(name):
    if not name:
        return False
    if name == "favorites" or name.startswith("fav-"):
        return True
    tdir = _find_theme_dir(name)
    if tdir and os.path.exists(os.path.join(tdir, ".daily-bg-favorite")):
        return True
    favs = (_load_json(FAVS_FILE, {}) or {}).get("themes") or []
    return name in favs


def _is_refill_running():
    try:
        with open(REFILL_LOCK, "r+") as lf:
            try:
                fcntl.flock(lf, fcntl.LOCK_EX | fcntl.LOCK_NB)
                fcntl.flock(lf, fcntl.LOCK_UN)
                return False
            except BlockingIOError:
                return True
    except OSError:
        return False


def _thumb_image(path, w, h):
    """Aspect-fill crop into a clean w x h Gtk.Image thumbnail."""
    if not path or not os.path.isfile(path):
        return None
    try:
        pb = GdkPixbuf.Pixbuf.new_from_file(path)
        iw, ih = pb.get_width(), pb.get_height()
        if iw <= 0 or ih <= 0:
            return None
        scale = max(w / iw, h / ih)
        sw = max(w, int(round(iw * scale)))
        sh = max(h, int(round(ih * scale)))
        scaled = pb.scale_simple(sw, sh, GdkPixbuf.InterpType.BILINEAR)
        ox = max(0, (sw - w) // 2)
        oy = max(0, (sh - h) // 2)
        cropped = scaled.new_subpixbuf(ox, oy, min(w, sw - ox), min(h, sh - oy))
        img = Gtk.Image.new_from_pixbuf(cropped)
        return img
    except Exception:
        return None


def _swatch_dot(hex_color, size=12):
    da = Gtk.DrawingArea()
    da.set_size_request(size, size)
    hx = (hex_color or "#888888").lstrip("#")
    try:
        r = int(hx[0:2], 16) / 255.0
        g = int(hx[2:4], 16) / 255.0
        b = int(hx[4:6], 16) / 255.0
    except Exception:
        r, g, b = 0.5, 0.5, 0.5

    def _draw(_w, cr):
        rad = size / 2.0
        cr.arc(rad, rad, rad - 0.5, 0, 6.2831853)
        cr.set_source_rgb(r, g, b)
        cr.fill()
        return False

    da.connect("draw", _draw)
    return da


class DailyBgPanel(Gtk.Box):
    """Full touch-compatible Daily Wallpaper & Theme UI widget for notif-drawer."""

    def __init__(self, on_theme_applied=None):
        super().__init__(orientation=Gtk.Orientation.VERTICAL, spacing=12)
        self.on_theme_applied = on_theme_applied
        self._busy = False
        self._toast_msg = ""
        self._confirm_del = None
        self._poll_id = 0
        self.set_margin_bottom(14)

    def start_polling(self):
        if not self._poll_id:
            self._poll_id = GLib.timeout_add(3000, self._on_poll)

    def stop_polling(self):
        if self._poll_id:
            GLib.source_remove(self._poll_id)
            self._poll_id = 0

    def _on_poll(self):
        if self.get_mapped() and not self._busy:
            if _is_refill_running():
                self.refresh()
        return True

    def _set_toast(self, msg, clear_ms=3500):
        self._toast_msg = msg
        self.refresh()
        if clear_ms and msg:
            def _clear(expected=msg):
                if self._toast_msg == expected:
                    self._toast_msg = ""
                    self.refresh()
                return False
            GLib.timeout_add(clear_ms, _clear)

    def _run_cmd(self, args, busy_msg, done_msg=None):
        if self._busy:
            return
        self._busy = True
        self._toast_msg = busy_msg
        self.refresh()

        def _worker():
            try:
                r = subprocess.run(
                    [DAILY_BG_BIN] + list(args),
                    capture_output=True, text=True, timeout=45,
                )
                out = (r.stdout or r.stderr or "").strip().splitlines()
                msg = done_msg or (out[0][:76] if out else ("Done" if r.returncode == 0 else f"Failed (rc={r.returncode})"))
            except Exception as e:
                msg = f"Error: {e}"

            def _finish():
                self._busy = False
                if self.on_theme_applied:
                    try:
                        self.on_theme_applied()
                    except Exception:
                        pass
                self._set_toast(msg)
                return False

            GLib.idle_add(_finish)

        threading.Thread(target=_worker, daemon=True).start()

    def refresh(self):
        for ch in list(self.get_children()):
            self.remove(ch)

        cur_theme, cur_bg = _read_style_toml()
        paused = _is_fav_theme(cur_theme)
        state = _load_json(STATE_FILE, {}) or {}
        active = state.get("active") or {}
        buf = _load_json(BUFFER_FILE, []) or []
        hist = _load_json(HISTORY_FILE, []) or []
        cfg = _load_json(CFG_FILE, {}) or {}
        target = int(cfg.get("buffer_size", 7))
        refilling = _is_refill_running()

        # Optional status toast
        if self._toast_msg:
            toast = Gtk.Label(label=self._toast_msg)
            toast.set_xalign(0)
            toast.set_line_wrap(True)
            toast.get_style_context().add_class("dbg-toast")
            self.pack_start(toast, False, False, 0)

        # ---- 1. Active Generation Hero Card ----
        hero = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=10)
        hero.get_style_context().add_class("dbg-hero")

        # Preview image
        hero_img_path = None
        if paused and cur_theme:
            tdir = _find_theme_dir(cur_theme)
            if tdir:
                for cand in (
                    os.path.join(tdir, "backgrounds", cur_bg) if cur_bg else "",
                    os.path.join(OMA_BG_DIR, cur_theme, cur_bg) if cur_bg else "",
                    os.path.join(tdir, "preview.png"),
                ):
                    if cand and os.path.isfile(cand):
                        hero_img_path = cand
                        break
        if not hero_img_path and active.get("image"):
            cand = os.path.join(HISTORY_DIR, active["image"])
            if os.path.isfile(cand):
                hero_img_path = cand
        if not hero_img_path and os.path.isfile(MANGO_WP):
            hero_img_path = MANGO_WP

        thumb = _thumb_image(hero_img_path, 460, 148)
        if thumb:
            thumb.set_halign(Gtk.Align.CENTER)
            hero.pack_start(thumb, False, False, 0)

        # Top metadata row
        top_row = Gtk.Box(orientation=Gtk.Orientation.HORIZONTAL, spacing=8)
        title_box = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=2)
        title_txt = cur_theme if paused else (active.get("title") or cur_theme or "Daily Background")
        t_lbl = Gtk.Label(label=title_txt)
        t_lbl.set_xalign(0)
        t_lbl.set_ellipsize(Pango.EllipsizeMode.END)
        t_lbl.get_style_context().add_class("dbg-title")
        title_box.pack_start(t_lbl, False, False, 0)

        sub_txt = (
            f"Favorite theme active • {cur_theme}"
            if paused
            else f"{active.get('style_name', 'Dark Artistic')} • {cur_theme}"
        )
        s_lbl = Gtk.Label(label=sub_txt)
        s_lbl.set_xalign(0)
        s_lbl.set_ellipsize(Pango.EllipsizeMode.END)
        s_lbl.get_style_context().add_class("dbg-sub")
        title_box.pack_start(s_lbl, False, False, 0)
        top_row.pack_start(title_box, True, True, 0)

        mode_pill = Gtk.Label(label="★ PAUSED" if paused else "● AUTO")
        mode_pill.get_style_context().add_class("dbg-pill")
        if paused:
            mode_pill.get_style_context().add_class("dbg-pill-paused")
        mode_pill.set_valign(Gtk.Align.START)
        top_row.pack_end(mode_pill, False, False, 0)
        hero.pack_start(top_row, False, False, 0)

        # Active palette swatches + custom tag
        cur_colors = _load_theme_colors(cur_theme) or {}
        if cur_colors:
            sw_row = Gtk.Box(orientation=Gtk.Orientation.HORIZONTAL, spacing=6)
            for k in ("background", "accent", "blue", "green", "yellow", "magenta", "cyan", "red"):
                if cur_colors.get(k):
                    sw_row.pack_start(_swatch_dot(cur_colors[k], 14), False, False, 0)
            if cur_theme.startswith("gen-"):
                cp = Gtk.Label(label="CLAUDE CUSTOM")
                cp.get_style_context().add_class("dbg-pill")
                cp.get_style_context().add_class("dbg-pill-custom")
                sw_row.pack_end(cp, False, False, 0)
            hero.pack_start(sw_row, False, False, 0)

        # Primary touch action buttons
        act_row = Gtk.Box(orientation=Gtk.Orientation.HORIZONTAL, spacing=8)
        if paused:
            res_btn = Gtk.Button(label="▶ Resume Daily")
            res_btn.get_style_context().add_class("dbg-primary")
            res_btn.set_hexpand(True)
            res_btn.connect("clicked", lambda *_: self._run_cmd(["resume"], "Resuming daily rotation…"))
            act_row.pack_start(res_btn, True, True, 0)
        else:
            nxt_btn = Gtk.Button(label="⏭ Next")
            nxt_btn.get_style_context().add_class("dbg-primary")
            nxt_btn.set_hexpand(True)
            nxt_btn.connect("clicked", lambda *_: self._run_cmd(["next"], "Applying next dark generation…"))
            act_row.pack_start(nxt_btn, True, True, 0)

            fav_btn = Gtk.Button(label="★ Favorite")
            fav_btn.get_style_context().add_class("dbg-btn")
            fav_btn.get_style_context().add_class("dbg-btn-fav")
            fav_btn.set_hexpand(True)
            fav_btn.connect("clicked", lambda *_: self._run_cmd(["fav"], "Saving to favorite themes…"))
            act_row.pack_start(fav_btn, True, True, 0)

        ref_lbl = f"↻ Fetching…" if refilling else f"↻ {len(buf)}/{target}"
        ref_btn = Gtk.Button(label=ref_lbl)
        ref_btn.get_style_context().add_class("dbg-btn")
        ref_btn.set_tooltip_text("Refill missing buffer slots with Claude Haiku in background")
        ref_btn.connect("clicked", lambda *_: self._run_cmd(["refill"], "Starting Claude Haiku background refill…"))
        act_row.pack_start(ref_btn, False, False, 0)

        if self._busy:
            act_row.set_sensitive(False)
        hero.pack_start(act_row, False, False, 0)
        self.pack_start(hero, False, False, 0)

        # ---- 2. Quick Global Dark Schemes ----
        self._add_section("Dark Color Schemes (Global UI + Keyboard)")
        flow = Gtk.FlowBox()
        flow.set_selection_mode(Gtk.SelectionMode.NONE)
        flow.set_row_spacing(6)
        flow.set_column_spacing(6)
        flow.set_homogeneous(False)
        flow.set_max_children_per_line(4)

        base_schemes = list(cfg.get("schemes") or [])
        extra_custom = []
        if os.path.isdir(USER_THEMES_DIR):
            for nm in sorted(os.listdir(USER_THEMES_DIR)):
                if nm.startswith("gen-") and nm not in base_schemes:
                    extra_custom.append(nm)
        for sname in base_schemes + extra_custom:
            cols = _load_theme_colors(sname)
            if not cols:
                continue
            b = Gtk.Button()
            b.get_style_context().add_class("dbg-scheme")
            if sname == cur_theme:
                b.get_style_context().add_class("dbg-scheme-active")
            inner = Gtk.Box(orientation=Gtk.Orientation.HORIZONTAL, spacing=6)
            inner.pack_start(_swatch_dot(cols.get("accent", "#88aacc"), 12), False, False, 0)
            short_n = sname[4:] + " ✦" if sname.startswith("gen-") else sname
            lb = Gtk.Label(label=short_n)
            inner.pack_start(lb, False, False, 0)
            b.add(inner)
            b.connect("clicked", lambda _b, sn=sname: self._run_cmd(["theme", "apply", sn], f"Applying {sn} globally…"))
            flow.add(b)
        self.pack_start(flow, False, False, 0)

        # ---- 3. Saved Favorites (in Themes) ----
        fav_names = []
        if os.path.isdir(USER_THEMES_DIR):
            for nm in sorted(os.listdir(USER_THEMES_DIR)):
                if _is_fav_theme(nm) and _load_theme_colors(nm):
                    fav_names.append(nm)
        for nm in ((_load_json(FAVS_FILE, {}) or {}).get("themes") or []):
            if nm not in fav_names and _load_theme_colors(nm):
                fav_names.append(nm)

        if fav_names:
            self._add_section(f"Favorites ({len(fav_names)}) — Applying Pauses Auto")
            for fn in fav_names:
                tdir = _find_theme_dir(fn)
                prev_p = os.path.join(tdir, "preview.png") if tdir else None
                card = Gtk.Box(orientation=Gtk.Orientation.HORIZONTAL, spacing=10)
                card.get_style_context().add_class("dbg-card")
                if fn == cur_theme:
                    card.get_style_context().add_class("dbg-card-active")
                th = _thumb_image(prev_p, 84, 54)
                if th:
                    card.pack_start(th, False, False, 0)
                info = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=2)
                info.set_valign(Gtk.Align.CENTER)
                lb = Gtk.Label(label=fn[4:] if fn.startswith("fav-") else fn)
                lb.set_xalign(0)
                lb.set_ellipsize(Pango.EllipsizeMode.END)
                lb.get_style_context().add_class("dbg-title")
                info.pack_start(lb, False, False, 0)
                sub = Gtk.Label(label="Active • daily auto paused" if fn == cur_theme else fn)
                sub.set_xalign(0)
                sub.set_ellipsize(Pango.EllipsizeMode.END)
                sub.get_style_context().add_class("dbg-muted")
                info.pack_start(sub, False, False, 0)
                card.pack_start(info, True, True, 0)

                ap_btn = Gtk.Button(label="Active" if fn == cur_theme else "Apply")
                ap_btn.get_style_context().add_class("dbg-btn")
                ap_btn.set_sensitive(fn != cur_theme and not self._busy)
                ap_btn.connect("clicked", lambda _b, n=fn: self._run_cmd(["apply-fav", n], f"Applying favorite {n}…"))
                card.pack_end(ap_btn, False, False, 0)

                if fn.startswith("fav-"):
                    armed = (self._confirm_del == fn)
                    del_btn = Gtk.Button(label="Sure?" if armed else "✕")
                    del_btn.get_style_context().add_class("dbg-btn")
                    del_btn.get_style_context().add_class("dbg-btn-danger")
                    del_btn.connect("clicked", lambda _b, n=fn: self._on_delete_fav(n))
                    card.pack_end(del_btn, False, False, 0)

                self.pack_start(card, False, False, 0)

        # ---- 4. 7-Day Buffer Queue ----
        self._add_section(f"7-Day Buffer ({len(buf)}/{target})")
        if not buf:
            em = Gtk.Label(label="Buffer empty — tap Refill to fetch dark landscapes with Claude Haiku.")
            em.set_xalign(0)
            em.set_line_wrap(True)
            em.get_style_context().add_class("dbg-muted")
            self.pack_start(em, False, False, 0)
        else:
            for item in buf:
                card = Gtk.Box(orientation=Gtk.Orientation.HORIZONTAL, spacing=10)
                card.get_style_context().add_class("dbg-card")
                ip = os.path.join(BUFFER_DIR, item.get("opt_image") or item.get("image") or "")
                th = _thumb_image(ip, 84, 54)
                if th:
                    card.pack_start(th, False, False, 0)
                info = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=2)
                info.set_valign(Gtk.Align.CENTER)
                lb = Gtk.Label(label=item.get("title") or "Untitled")
                lb.set_xalign(0)
                lb.set_ellipsize(Pango.EllipsizeMode.END)
                lb.get_style_context().add_class("dbg-title")
                info.pack_start(lb, False, False, 0)
                sch = item.get("scheme") or ""
                tag = " ✦" if item.get("custom_theme") or sch.startswith("gen-") else ""
                sb = Gtk.Label(label=f"{item.get('style_name', '')} • {sch}{tag}")
                sb.set_xalign(0)
                sb.set_ellipsize(Pango.EllipsizeMode.END)
                sb.get_style_context().add_class("dbg-sub")
                info.pack_start(sb, False, False, 0)
                card.pack_start(info, True, True, 0)

                ap_btn = Gtk.Button(label="Apply")
                ap_btn.get_style_context().add_class("dbg-btn")
                ap_btn.set_sensitive(not self._busy)
                uid = item.get("id", "")
                ap_btn.connect("clicked", lambda _b, i=uid, t=item.get("title", ""): self._run_cmd(["apply-buffer", i], f"Applying {t}…"))
                card.pack_end(ap_btn, False, False, 0)
                self.pack_start(card, False, False, 0)

        # ---- 5. 7-Day History ----
        if hist:
            self._add_section(f"7-Day History ({len(hist)}/7)")
            for idx, item in enumerate(hist, 1):
                card = Gtk.Box(orientation=Gtk.Orientation.HORIZONTAL, spacing=10)
                card.get_style_context().add_class("dbg-card")
                ip = os.path.join(HISTORY_DIR, item.get("opt_image") or item.get("image") or "")
                th = _thumb_image(ip, 84, 54)
                if th:
                    card.pack_start(th, False, False, 0)
                info = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=2)
                info.set_valign(Gtk.Align.CENTER)
                lb = Gtk.Label(label=item.get("title") or "Untitled")
                lb.set_xalign(0)
                lb.set_ellipsize(Pango.EllipsizeMode.END)
                lb.get_style_context().add_class("dbg-title")
                info.pack_start(lb, False, False, 0)
                sb = Gtk.Label(label=f"{item.get('applied_date', '')} • {item.get('scheme', '')}")
                sb.set_xalign(0)
                sb.set_ellipsize(Pango.EllipsizeMode.END)
                sb.get_style_context().add_class("dbg-muted")
                info.pack_start(sb, False, False, 0)
                card.pack_start(info, True, True, 0)

                ap_btn = Gtk.Button(label="Apply")
                ap_btn.get_style_context().add_class("dbg-btn")
                ap_btn.set_sensitive(not self._busy)
                ap_btn.connect("clicked", lambda _b, n=idx: self._run_cmd(["restore", str(n)], f"Restoring history #{n}…"))
                card.pack_end(ap_btn, False, False, 0)

                fv_btn = Gtk.Button(label="★")
                fv_btn.get_style_context().add_class("dbg-btn")
                fv_btn.get_style_context().add_class("dbg-btn-fav")
                fv_btn.set_sensitive(not self._busy)
                fv_btn.set_tooltip_text("Save to favorite themes")
                fv_btn.connect("clicked", lambda _b, n=idx: self._run_cmd(["fav", "--from-history", str(n)], f"Saving history #{n} to favorites…"))
                card.pack_end(fv_btn, False, False, 0)
                self.pack_start(card, False, False, 0)

        self.show_all()

    def _add_section(self, title):
        lbl = Gtk.Label(label=title)
        lbl.set_xalign(0)
        lbl.get_style_context().add_class("dbg-section")
        self.pack_start(lbl, False, False, 0)

    def _on_delete_fav(self, name):
        if self._confirm_del == name:
            self._confirm_del = None
            self._run_cmd(["unfav", name, "--delete"], f"Removing {name}…")
        else:
            self._confirm_del = name
            self.refresh()
            def _reset(n=name):
                if self._confirm_del == n:
                    self._confirm_del = None
                    self.refresh()
                return False
            GLib.timeout_add(3000, _reset)
