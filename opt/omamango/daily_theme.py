#!/usr/bin/env python3
"""
daily_theme — Easy Dark-Mode Custom Theme API & Global UI Styler for Mango + omalauncher.

Importable Python API for scripts / Claude Code AND invoked by `daily-bg theme ...`:
  - synthesize_dark_palette(seed)        -> full 25-token dark Omarchy palette
  - extract_image_palette(img_path)      -> top dominant hex colors via ImageMagick
  - create_theme(name, seed, ...)        -> creates ~/.config/omarchy/themes/<name>/
  - apply_global_ui(scheme_name, colors) -> styles ALL desktop UI elements globally:
        Mango borders, Waybar, Kitty, mango-launcher, notif-daemon, notif-drawer,
        burger button, on-screen keyboard (wvkbd), fuzzel, mako, Claude Code theme
"""
import colorsys
import json
import os
import re
import shutil
import signal
import subprocess
import tempfile
import tomllib

HOME = os.path.expanduser("~")
USER_THEMES_DIR = os.path.join(HOME, ".config", "omarchy", "themes")
SYS_THEMES_DIR = os.path.join(HOME, ".local", "share", "omarchy", "themes")

MANGO_CACHE_DIR = os.path.join(HOME, ".cache", "omamango")
MANGO_STATE_DIR = os.environ.get("OMA_STATE") or os.path.join(MANGO_CACHE_DIR, "state")
MANGO_THEME_CONF = os.path.join(HOME, ".config", "mango", "theme.conf")
WAYBAR_STYLE_CSS = os.path.join(HOME, ".config", "waybar-mango", "style.css")
KITTY_THEME_CONF = os.path.join(HOME, ".config", "kitty", "theme.conf")
FUZZEL_INI = os.path.join(HOME, ".config", "fuzzel", "fuzzel.ini")
MAKO_CONF = os.path.join(HOME, ".config", "mako", "config")
CLAUDE_THEME_JSON = os.path.join(HOME, ".claude", "themes", "omarchy.json")
THEME_JSON_PATH = os.path.join(MANGO_CACHE_DIR, "theme.json")
THEME_CSS_PATH = os.path.join(MANGO_CACHE_DIR, "theme-colors.css")
KBD_STYLE_PATH = os.path.join(MANGO_STATE_DIR, "kbd-style")
KBD_COLORS_PATH = os.path.join(MANGO_STATE_DIR, "kbd-colors")
RT_DIR = os.environ.get("XDG_RUNTIME_DIR", "/run/user/0")


def _norm_hex(val, fallback):
    if not val:
        return fallback
    s = str(val).strip().lstrip("#")
    if len(s) == 3 and re.fullmatch(r"[0-9a-fA-F]{3}", s):
        s = "".join(ch * 2 for ch in s)
    if re.fullmatch(r"[0-9a-fA-F]{6}", s):
        return "#" + s.lower()
    return fallback


def hex_to_rgb(h):
    h = _norm_hex(h, "#18181c").lstrip("#")
    return int(h[0:2], 16), int(h[2:4], 16), int(h[4:6], 16)


def rgb_to_hex(r, g, b):
    return "#{:02x}{:02x}{:02x}".format(
        max(0, min(255, int(round(r)))),
        max(0, min(255, int(round(g)))),
        max(0, min(255, int(round(b)))),
    )


def hex_luma(h):
    r, g, b = hex_to_rgb(h)
    return (0.2126 * r + 0.7152 * g + 0.0722 * b) / 255.0


def mix_hex(h1, h2, t):
    r1, g1, b1 = hex_to_rgb(h1)
    r2, g2, b2 = hex_to_rgb(h2)
    return rgb_to_hex(r1 + (r2 - r1) * t, g1 + (g2 - g1) * t, b1 + (b2 - b1) * t)


def adjust_hsl(h, l_min=None, l_max=None, s_min=None, s_max=None, l_delta=0.0):
    r, g, b = [x / 255.0 for x in hex_to_rgb(h)]
    hue, lit, sat = colorsys.rgb_to_hls(r, g, b)
    lit = max(0.0, min(1.0, lit + l_delta))
    if l_min is not None:
        lit = max(l_min, lit)
    if l_max is not None:
        lit = min(l_max, lit)
    if s_min is not None:
        sat = max(s_min, sat)
    if s_max is not None:
        sat = min(s_max, sat)
    nr, ng, nb = colorsys.hls_to_rgb(hue, lit, sat)
    return rgb_to_hex(nr * 255, ng * 255, nb * 255)


def rgba(h, a):
    r, g, b = hex_to_rgb(h)
    return f"rgba({r}, {g}, {b}, {a})"


def atomic_write(path, text):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    fd, tmp = tempfile.mkstemp(dir=os.path.dirname(path), prefix=".tmp-")
    try:
        with os.fdopen(fd, "w", encoding="utf-8") as f:
            f.write(text)
        os.replace(tmp, path)
    except Exception:
        try:
            os.unlink(tmp)
        except OSError:
            pass
        raise


def extract_image_palette(img_path, n=6):
    """Extract top dominant hex colors from an image using ImageMagick."""
    try:
        r = subprocess.run(
            [
                "magick", img_path,
                "-resize", "140x140>",
                "+dither",
                "-colors", str(n),
                "-unique-colors",
                "txt:-",
            ],
            capture_output=True, text=True, timeout=15,
        )
        if r.returncode != 0:
            return []
        cols = []
        for line in r.stdout.splitlines():
            m = re.search(r"#([0-9A-Fa-f]{6})", line)
            if m:
                hx = "#" + m.group(1).lower()
                if hx not in cols:
                    cols.append(hx)
        # Sort darkest to brightest
        cols.sort(key=hex_luma)
        return cols
    except Exception:
        return []


def seed_from_image(img_path):
    """Derive a dark theme seed dict directly from an image's dominant colors."""
    cols = extract_image_palette(img_path, n=8)
    if not cols:
        return {"background": "#14161b", "accent": "#89b4ca"}
    darkest = cols[0]
    bg = adjust_hsl(darkest, l_min=0.06, l_max=0.11, s_max=0.35)

    # Pick most saturated medium-bright color as accent
    best_acc = None
    best_score = -1.0
    for c in cols:
        r, g, b = [x / 255.0 for x in hex_to_rgb(c)]
        _h, lit, sat = colorsys.rgb_to_hls(r, g, b)
        score = sat * 1.4 + (1.0 - abs(lit - 0.58)) * 0.6
        if score > best_score:
            best_score = score
            best_acc = c
    accent = adjust_hsl(best_acc or "#89b4ca", l_min=0.56, l_max=0.72, s_min=0.28, s_max=0.72)
    return {"background": bg, "accent": accent}


def synthesize_dark_palette(seed):
    """
    Build a complete, strict dark-mode 25-token Omarchy colors dict from minimal seed input.
    Accepts any subset of: background, accent, foreground, secondary, red, orange, yellow,
    green, cyan, blue, magenta, brown, selection, muted, etc.
    Always enforces dark background (luma <= 0.16) and crisp readable foreground (luma >= 0.72).
    """
    seed = seed or {}
    raw_bg = _norm_hex(seed.get("background") or seed.get("bg"), "#14161c")
    bg = adjust_hsl(raw_bg, l_min=0.06, l_max=0.13, s_max=0.38)
    dbg = _norm_hex(seed.get("dark_background"), adjust_hsl(bg, l_delta=-0.025, l_min=0.04, l_max=0.09))
    ddbg = _norm_hex(seed.get("darker_background"), adjust_hsl(bg, l_delta=-0.045, l_min=0.025, l_max=0.065))
    lbg = _norm_hex(seed.get("lighter_background"), adjust_hsl(bg, l_delta=0.065, l_min=0.12, l_max=0.22))

    raw_acc = _norm_hex(seed.get("accent"), "#7eb6c9")
    acc = adjust_hsl(raw_acc, l_min=0.54, l_max=0.74, s_min=0.25, s_max=0.78)

    raw_fg = _norm_hex(seed.get("foreground") or seed.get("fg"), mix_hex("#e4e6ea", acc, 0.12))
    fg = adjust_hsl(raw_fg, l_min=0.76, l_max=0.88, s_max=0.28)
    bfg = _norm_hex(seed.get("bright_foreground"), adjust_hsl(fg, l_delta=0.06, l_min=0.84, l_max=0.94))
    lfg = _norm_hex(seed.get("light_foreground"), mix_hex(fg, bg, 0.16))
    dfg = _norm_hex(seed.get("dark_foreground"), mix_hex(fg, bg, 0.52))

    sel = _norm_hex(seed.get("selection"), mix_hex(lbg, acc, 0.22))
    muted = _norm_hex(seed.get("muted"), mix_hex(fg, bg, 0.60))

    # Harmonize semantic ANSI colors gently with the palette temperature
    sec = _norm_hex(seed.get("secondary"), acc)

    def _ansi(key, default_hex):
        if seed.get(key):
            return adjust_hsl(_norm_hex(seed[key], default_hex), l_min=0.52, l_max=0.74, s_min=0.25, s_max=0.78)
        return adjust_hsl(mix_hex(default_hex, acc, 0.10), l_min=0.55, l_max=0.70)

    red = _ansi("red", "#d66b72")
    yellow = _ansi("yellow", "#d9b772")
    orange = _ansi("orange", "#d88e64")
    green = _ansi("green", "#85b58d")
    cyan = _ansi("cyan", "#74b0b8")
    blue = _ansi("blue", sec if not seed.get("blue") and seed.get("secondary") else "#7c9fd4")
    magenta = _ansi("magenta", "#b88ac4")
    brown = _norm_hex(seed.get("brown"), mix_hex(orange, dbg, 0.50))

    return {
        "mode": "dark",
        "accent": acc,
        "selection": sel,
        "muted": muted,
        "background": bg,
        "dark_background": dbg,
        "darker_background": ddbg,
        "lighter_background": lbg,
        "foreground": fg,
        "dark_foreground": dfg,
        "light_foreground": lfg,
        "bright_foreground": bfg,
        "red": red,
        "yellow": yellow,
        "orange": orange,
        "green": green,
        "cyan": cyan,
        "blue": blue,
        "magenta": magenta,
        "brown": brown,
        "bright_red": _norm_hex(seed.get("bright_red"), adjust_hsl(red, l_delta=0.07, l_max=0.80)),
        "bright_yellow": _norm_hex(seed.get("bright_yellow"), adjust_hsl(yellow, l_delta=0.07, l_max=0.82)),
        "bright_green": _norm_hex(seed.get("bright_green"), adjust_hsl(green, l_delta=0.07, l_max=0.80)),
        "bright_cyan": _norm_hex(seed.get("bright_cyan"), adjust_hsl(cyan, l_delta=0.07, l_max=0.80)),
        "bright_blue": _norm_hex(seed.get("bright_blue"), adjust_hsl(blue, l_delta=0.07, l_max=0.80)),
        "bright_magenta": _norm_hex(seed.get("bright_magenta"), adjust_hsl(magenta, l_delta=0.07, l_max=0.82)),
    }


def write_colors_toml(path, c):
    lines = [
        'mode = "dark"',
        "",
        f'accent = "{c["accent"]}"',
        f'selection = "{c["selection"]}"',
        f'muted = "{c["muted"]}"',
        "",
        f'background = "{c["background"]}"',
        f'dark_background = "{c["dark_background"]}"',
        f'darker_background = "{c["darker_background"]}"',
        f'lighter_background = "{c["lighter_background"]}"',
        "",
        f'foreground = "{c["foreground"]}"',
        f'dark_foreground = "{c["dark_foreground"]}"',
        f'light_foreground = "{c["light_foreground"]}"',
        f'bright_foreground = "{c["bright_foreground"]}"',
        "",
        f'red = "{c["red"]}"',
        f'yellow = "{c["yellow"]}"',
        f'orange = "{c["orange"]}"',
        f'green = "{c["green"]}"',
        f'cyan = "{c["cyan"]}"',
        f'blue = "{c["blue"]}"',
        f'magenta = "{c["magenta"]}"',
        f'brown = "{c["brown"]}"',
        "",
        f'bright_red = "{c["bright_red"]}"',
        f'bright_yellow = "{c["bright_yellow"]}"',
        f'bright_green = "{c["bright_green"]}"',
        f'bright_cyan = "{c["bright_cyan"]}"',
        f'bright_blue = "{c["bright_blue"]}"',
        f'bright_magenta = "{c["bright_magenta"]}"',
        "",
    ]
    atomic_write(path, "\n".join(lines))


def make_theme_assets(tdir, c, img_path=None):
    swatches = [
        c["darker_background"], c["background"], c["lighter_background"],
        c["accent"], c["red"], c["orange"], c["yellow"],
        c["green"], c["cyan"], c["blue"], c["magenta"], c["foreground"],
    ]
    pal_png = os.path.join(tdir, "palette.png")
    cmd = ["magick"]
    for col in swatches:
        cmd += ["-size", "40x60", f"xc:{col}"]
    cmd += ["+append", pal_png]
    subprocess.run(cmd, check=False, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=15)

    prev_png = os.path.join(tdir, "preview.png")
    if img_path and os.path.isfile(img_path):
        bar_tmp = prev_png + ".bar.png"
        tmp = prev_png + ".tmp.png"
        try:
            cmd2 = ["magick"]
            for col in swatches[:10]:
                cmd2 += ["-size", "64x44", f"xc:{col}"]
            cmd2 += ["+append", bar_tmp]
            subprocess.run(cmd2, check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=15)
            subprocess.run(
                [
                    "magick", img_path, "-auto-orient",
                    "-resize", "640x356^", "-gravity", "center", "-extent", "640x356",
                    bar_tmp, "-append", tmp,
                ],
                check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=20,
            )
            os.replace(tmp, prev_png)
        except Exception:
            pass
        finally:
            for p in (bar_tmp, tmp):
                if os.path.exists(p):
                    try:
                        os.unlink(p)
                    except OSError:
                        pass
    else:
        subprocess.run(
            [
                "magick", "-size", "640x400",
                f"gradient:{c['lighter_background']}-{c['darker_background']}",
                "-fill", c["background"], "-draw", "roundrectangle 40,40 600,340 20,20",
                "-fill", c["accent"], "-draw", "roundrectangle 64,68 240,86 9,9",
                "-fill", c["foreground"], "-draw", "roundrectangle 64,108 420,120 6,6",
                "-fill", c["muted"], "-draw", "roundrectangle 64,136 340,146 5,5",
                "-fill", c["blue"], "-draw", "roundrectangle 64,280 124,312 10,10",
                "-fill", c["green"], "-draw", "roundrectangle 140,280 200,312 10,10",
                "-fill", c["yellow"], "-draw", "roundrectangle 216,280 276,312 10,10",
                "-fill", c["orange"], "-draw", "roundrectangle 292,280 352,312 10,10",
                "-fill", c["magenta"], "-draw", "roundrectangle 368,280 428,312 10,10",
                "-fill", c["cyan"], "-draw", "roundrectangle 444,280 504,312 10,10",
                prev_png,
            ],
            check=False, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=15,
        )


def slugify_theme_name(name):
    s = re.sub(r"[^a-z0-9-]+", "-", str(name).lower()).strip("-")
    return s[:40] or "custom-dark"


def create_theme(name, seed=None, img_path=None, custom_marker=False, desc=""):
    """
    Create or update a dark Omarchy theme in ~/.config/omarchy/themes/<name>/.
    If `seed` is empty and `img_path` is provided, extracts dominant colors automatically.
    Returns (theme_name, theme_dir, colors_dict).
    """
    tname = slugify_theme_name(name)
    merged = {}
    if img_path and os.path.isfile(img_path):
        merged.update(seed_from_image(img_path))
    if isinstance(seed, dict):
        merged.update({k: v for k, v in seed.items() if v})

    colors = synthesize_dark_palette(merged)
    tdir = os.path.join(USER_THEMES_DIR, tname)
    os.makedirs(os.path.join(tdir, "backgrounds"), exist_ok=True)
    write_colors_toml(os.path.join(tdir, "colors.toml"), colors)
    if custom_marker:
        atomic_write(os.path.join(tdir, ".daily-bg-custom"), json.dumps({"name": tname, "desc": desc}) + "\n")
    make_theme_assets(tdir, colors, img_path=img_path)
    return tname, tdir, colors


def prune_unused_custom_themes(keep_names):
    """Remove auto-generated (.daily-bg-custom) themes no longer in active/buffer/history."""
    if not os.path.isdir(USER_THEMES_DIR):
        return
    keep = set(keep_names or ())
    for name in os.listdir(USER_THEMES_DIR):
        if name in keep or name.startswith("fav-"):
            continue
        tdir = os.path.join(USER_THEMES_DIR, name)
        if os.path.isfile(os.path.join(tdir, ".daily-bg-custom")) and not os.path.exists(os.path.join(tdir, ".daily-bg-favorite")):
            try:
                shutil.rmtree(tdir)
            except OSError:
                pass


def _find_mango_sock():
    pid_file = os.path.join(MANGO_CACHE_DIR, "pid")
    try:
        mpid = int(open(pid_file).read().strip())
        if open(f"/proc/{mpid}/comm").read().strip() == "mango":
            sock = os.path.join(RT_DIR, f"mango-{mpid}.sock")
            if os.path.exists(sock):
                return sock
    except Exception:
        pass
    return None


def apply_global_ui(scheme_name, colors):
    """
    Globally style ALL desktop UI elements from one dark Omarchy palette:
      1. Shared GTK3 theme bus (~/.cache/omamango/theme-colors.css + theme.json)
         -> live-watched by notif-daemon & burger; loaded by mango-launcher & notif-drawer
      2. Mango WM borders (~/.config/mango/theme.conf + mmsg reload_config)
      3. Waybar pill bar (~/.config/waybar-mango/style.css + SIGUSR2)
      4. Kitty terminals (~/.config/kitty/theme.conf + SIGUSR1)
      5. On-screen keyboard (~/.cache/omamango/state/kbd-style + clean reload if hidden)
      6. Fuzzel launcher (~/.config/fuzzel/fuzzel.ini)
      7. Mako notifications (~/.config/mako/config)
      8. Claude Code Omarchy theme (~/.claude/themes/omarchy.json)
    """
    c = synthesize_dark_palette(colors) if colors.get("mode") != "dark" or "darker_background" not in colors else colors
    bg = c.get("background", "#1d2021")
    dbg = c.get("dark_background", "#151718")
    ddbg = c.get("darker_background", "#101213")
    lbg = c.get("lighter_background", "#2e3236")
    surf = mix_hex(bg, lbg, 0.55)
    fg = c.get("foreground", "#d4be98")
    bfg = c.get("bright_foreground", fg)
    lfg = c.get("light_foreground", fg)
    dfg = c.get("dark_foreground", "#7c6f64")
    muted = c.get("muted", dfg)
    sel = c.get("selection", lbg)
    acc = c.get("accent", "#d8a657")
    red = c.get("red", "#ea6962")
    orange = c.get("orange", "#e78a4e")
    green = c.get("green", "#a9b665")
    yellow = c.get("yellow", "#d8a657")
    blue = c.get("blue", "#7daea3")
    magenta = c.get("magenta", "#d3869b")
    cyan = c.get("cyan", "#89b482")
    bred = c.get("bright_red", red)
    bgreen = c.get("bright_green", green)
    byellow = c.get("bright_yellow", yellow)
    bblue = c.get("bright_blue", blue)
    bmagenta = c.get("bright_magenta", magenta)
    bcyan = c.get("bright_cyan", cyan)

    # 1. Shared GTK3 theme bus (mango-launcher, notif-daemon, notif-drawer, burger)
    os.makedirs(MANGO_CACHE_DIR, exist_ok=True)
    os.makedirs(MANGO_STATE_DIR, exist_ok=True)
    theme_json = dict(c)
    theme_json["name"] = scheme_name
    theme_json["surface"] = surf
    atomic_write(THEME_JSON_PATH, json.dumps(theme_json, indent=2) + "\n")

    theme_css = f"""/* Managed by daily-bg — scheme: {scheme_name} */
@define-color bg {bg};
@define-color bg_dark {dbg};
@define-color bg_darker {ddbg};
@define-color surface {surf};
@define-color surface_hi {lbg};
@define-color selection {sel};
@define-color muted {muted};
@define-color fg {fg};
@define-color fg_bright {bfg};
@define-color fg_dim {lfg};
@define-color fg_muted {dfg};
@define-color accent {acc};
@define-color red {red};
@define-color orange {orange};
@define-color yellow {yellow};
@define-color green {green};
@define-color cyan {cyan};
@define-color blue {blue};
@define-color magenta {magenta};
"""
    atomic_write(THEME_CSS_PATH, theme_css)

    # 2. Mango WM borders
    if os.path.isdir(os.path.dirname(MANGO_THEME_CONF)):
        mango_theme = (
            f"# Managed by daily-bg — scheme: {scheme_name}\n"
            f"focus_color=0x{acc.lstrip('#').lower()}ff\n"
            f"border_color=0x{lbg.lstrip('#').lower()}bb\n"
            f"root_color=0x{ddbg.lstrip('#').lower()}ff\n"
        )
        atomic_write(MANGO_THEME_CONF, mango_theme)
        sock = _find_mango_sock()
        if sock and shutil.which("mmsg"):
            env = os.environ.copy()
            env["MANGO_INSTANCE_SIGNATURE"] = sock
            subprocess.run(
                ["mmsg", "dispatch", "reload_config"],
                env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=3, check=False,
            )

    # 3. Waybar pill bar
    if os.path.isdir(os.path.dirname(WAYBAR_STYLE_CSS)):
        waybar_css = f"""/* {scheme_name} (managed by daily-bg) — floating glass pill-island bar */
* {{
  font-family: "GeistMono Nerd Font", "Symbols Nerd Font", monospace;
  font-size: 12.5px;
  font-weight: 600;
  min-height: 0;
  border: none;
  border-radius: 0;
}}

window#waybar {{
  background: transparent;
  color: {fg};
}}

#workspaces {{
  background: {rgba(dbg, 0.88)};
  border: 1px solid {rgba(acc, 0.24)};
  border-radius: 12px;
  padding: 2px 3px;
}}

#workspaces button {{
  padding: 0 10px;
  margin: 1px 1px;
  color: {lfg};
  background: {rgba(acc, 0.08)};
  border-radius: 9px;
  transition: background-color 140ms ease, color 140ms ease;
}}

#workspaces button.empty {{
  color: {dfg};
  background: transparent;
}}

#workspaces button.active {{
  background: {acc};
  color: {ddbg};
  font-weight: 700;
}}

#workspaces button.urgent {{
  background: {red};
  color: {ddbg};
}}

#window {{
  background: {rgba(dbg, 0.78)};
  border: 1px solid {rgba(fg, 0.12)};
  border-radius: 12px;
  color: {lfg};
  padding: 0 14px;
  font-weight: 500;
}}

window#waybar.empty #window {{
  background: transparent;
  border: none;
  padding: 0;
}}

#custom-launcher {{
  background: {rgba(dbg, 0.92)};
  border: 1px solid {rgba(acc, 0.55)};
  color: {acc};
  border-radius: 13px;
  padding: 0 14px;
  margin-right: 6px;
  font-size: 14px;
}}

#custom-launcher:hover {{
  background: {acc};
  color: {ddbg};
}}

#custom-battery,
#custom-sys,
#custom-clock,
#cpu,
#memory,
#clock,
#custom-notif,
#custom-top,
#custom-compact,
#custom-kbd,
#custom-full,
#custom-close,
#custom-home {{
  background: {rgba(dbg, 0.92)};
  border: 1px solid {rgba(fg, 0.16)};
  color: {fg};
  border-radius: 13px;
  padding: 0 13px;
  margin-left: 5px;
  transition: background-color 140ms ease, color 140ms ease, border-color 140ms ease;
}}

#custom-battery {{
  color: {green};
  border-color: {rgba(green, 0.28)};
  padding: 0 11px;
}}

#custom-battery.charging {{
  color: {bgreen};
  border-color: {rgba(green, 0.55)};
}}

#custom-battery.low {{
  color: {yellow};
  border-color: {rgba(yellow, 0.45)};
}}

#custom-battery.critical {{
  color: {red};
  border-color: {rgba(red, 0.65)};
  background: {rgba(red, 0.16)};
  font-weight: 700;
}}

#custom-battery.expanded {{
  padding: 0 12px;
}}

#custom-sys {{
  color: {blue};
  border-color: {rgba(blue, 0.28)};
  padding: 0 11px;
}}

#custom-sys.med {{
  color: {yellow};
  border-color: {rgba(yellow, 0.45)};
}}

#custom-sys.high {{
  color: {red};
  border-color: {rgba(red, 0.60)};
  background: {rgba(red, 0.14)};
}}

#custom-sys.expanded {{
  padding: 0 12px;
}}

#custom-clock {{
  color: {bfg};
  font-weight: 700;
  padding: 0 12px;
}}

#custom-clock.expanded {{
  border-color: {rgba(acc, 0.38)};
}}

#cpu {{
  color: {blue};
}}

#memory {{
  color: {magenta};
}}

#clock {{
  color: {bfg};
  font-weight: 700;
}}

#custom-notif {{
  color: {acc};
  padding: 0 14px;
}}

#custom-notif.unread {{
  background: {acc};
  color: {ddbg};
  border-color: {acc};
  font-weight: 700;
}}

#custom-top,
#custom-compact {{
  color: {muted};
  padding: 0 10px;
}}

#custom-kbd {{
  color: {acc};
  border-color: {rgba(acc, 0.28)};
  padding: 0 11px;
}}

#custom-full {{
  color: {cyan};
  padding: 0 11px;
}}

#custom-close {{
  color: {red};
  border-color: {rgba(red, 0.28)};
  padding: 0 11px;
}}

#custom-home {{
  color: {green};
  border-color: {rgba(green, 0.42)};
  font-size: 14px;
  font-weight: 700;
  padding: 0 12px;
}}

#custom-battery:hover,
#custom-sys:hover,
#custom-clock:hover,
#custom-notif:hover,
#custom-top:hover,
#custom-compact:hover,
#custom-kbd:hover,
#custom-full:hover {{
  background: {rgba(lbg, 0.95)};
}}

#custom-close:hover {{
  background: {rgba(red, 0.22)};
}}

#custom-home:hover {{
  background: {rgba(green, 0.24)};
  border-color: {green};
}}

/* Fold cover-screen hole-punch spacer + unfolded landscape right-half hole-punch spacer */
#custom-punch {{
  min-width: 48px;
  background: transparent;
  border: none;
  padding: 0;
  margin: 0;
}}

#custom-punch-r {{
  min-width: 0;
  background: transparent;
  border: none;
  padding: 0;
  margin: 0;
}}

#custom-punch-r.active {{
  min-width: 120px;
}}

window#waybar.portrait #custom-launcher {{
  padding: 0 10px;
  margin-right: 4px;
}}

window#waybar.portrait #workspaces button {{
  padding: 0 7px;
}}

window#waybar.portrait #clock {{
  padding: 0 9px;
  margin-left: 4px;
}}

window#waybar.portrait #custom-battery,
window#waybar.portrait #custom-notif,
window#waybar.portrait #custom-top,
window#waybar.portrait #custom-compact,
window#waybar.portrait #custom-kbd,
window#waybar.portrait #custom-full,
window#waybar.portrait #custom-close,
window#waybar.portrait #custom-home {{
  padding: 0 8px;
  margin-left: 4px;
}}
"""
        atomic_write(WAYBAR_STYLE_CSS, waybar_css)
        subprocess.run(["pkill", "-USR2", "-x", "waybar"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=False)

    # 4. Kitty terminal palette
    if os.path.isdir(os.path.dirname(KITTY_THEME_CONF)):
        kitty_theme = (
            f"# Managed by daily-bg — scheme: {scheme_name}\n"
            f"foreground {fg}\n"
            f"background {bg}\n"
            f"selection_foreground {bfg}\n"
            f"selection_background {sel}\n"
            f"cursor {acc}\n"
            f"url_color {cyan}\n"
            f"active_tab_foreground {ddbg}\n"
            f"active_tab_background {acc}\n"
            f"inactive_tab_foreground {dfg}\n"
            f"inactive_tab_background {lbg}\n"
            f"color0  {lbg}\n"
            f"color1  {red}\n"
            f"color2  {green}\n"
            f"color3  {yellow}\n"
            f"color4  {blue}\n"
            f"color5  {magenta}\n"
            f"color6  {cyan}\n"
            f"color7  {fg}\n"
            f"color8  {muted}\n"
            f"color9  {bred}\n"
            f"color10 {bgreen}\n"
            f"color11 {byellow}\n"
            f"color12 {bblue}\n"
            f"color13 {bmagenta}\n"
            f"color14 {bcyan}\n"
            f"color15 {bfg}\n"
        )
        atomic_write(KITTY_THEME_CONF, kitty_theme)
        subprocess.run(["pkill", "-USR1", "-x", "kitty"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=False)

    # 5. On-screen keyboard (wvkbd via SIGRTMIN+3 live color reload + kbd-style for fresh boots)
    h = lambda x: x.lstrip("#").lower()
    kbd_style = (
        f"-R 9 --fn 'GeistMono Nerd Font 15' "
        f"--bg {h(dbg)}f0 --fg {h(lbg)} --fg-sp {h(surf)} "
        f"--press {h(acc)} --press-sp {h(acc)} "
        f"--swipe {h(acc)}40 --swipe-sp {h(acc)}40 "
        f"--text {h(bfg)} --text-sp {h(acc)} "
        f"--text-press {h(ddbg)} --text-press-sp {h(ddbg)} "
        f"--text-swipe {h(bfg)} --text-swipe-sp {h(acc)}"
    )
    atomic_write(KBD_STYLE_PATH, kbd_style + "\n")
    kbd_colors = (
        f"bg={h(dbg)}f0\n"
        f"fg={h(lbg)}\n"
        f"fg_sp={h(surf)}\n"
        f"press={h(acc)}\n"
        f"press_sp={h(acc)}\n"
        f"swipe={h(acc)}40\n"
        f"swipe_sp={h(acc)}40\n"
        f"text={h(bfg)}\n"
        f"text_sp={h(acc)}\n"
        f"text_press={h(ddbg)}\n"
        f"text_press_sp={h(ddbg)}\n"
        f"text_swipe={h(bfg)}\n"
        f"text_swipe_sp={h(acc)}\n"
    )
    atomic_write(KBD_COLORS_PATH, kbd_colors)
    try:
        wvkbd_pid = int(open(os.path.join(MANGO_STATE_DIR, "wvkbd.pid")).read().strip())
        os.kill(wvkbd_pid, signal.SIGRTMIN + 3)
    except Exception:
        pass

    # 6. Fuzzel [colors] section
    if os.path.isfile(FUZZEL_INI):
        try:
            orig = open(FUZZEL_INI, "r", encoding="utf-8").read()
            new_colors = (
                "[colors]\n"
                f"background={h(dbg)}f5\n"
                f"text={h(bfg)}ff\n"
                f"prompt={h(acc)}ff\n"
                f"placeholder={h(muted)}ff\n"
                f"input={h(bfg)}ff\n"
                f"match={h(acc)}ff\n"
                f"counter={h(muted)}ff\n"
                f"selection={h(sel)}ff\n"
                f"selection-text={h(bfg)}ff\n"
                f"selection-match={h(orange)}ff\n"
                f"border={h(acc)}cc\n"
            )
            if re.search(r"(?ms)^\[colors\].*?(?=^\[|\Z)", orig):
                updated = re.sub(r"(?ms)^\[colors\].*?(?=^\[|\Z)", new_colors + "\n", orig)
            else:
                updated = orig.rstrip() + "\n\n" + new_colors
            atomic_write(FUZZEL_INI, updated)
        except Exception:
            pass

    # 7. Mako fallback notification config
    if os.path.isfile(MAKO_CONF):
        try:
            mako_txt = f"""# {scheme_name} (managed by daily-bg) — touch-friendly floating notification banners
font=JetBrains Mono 11.5
layer=overlay
anchor=top-center
width=480
height=150
outer-margin=58,12,0,12
margin=8
padding=14,18,14,18

background-color={dbg}f5
text-color={bfg}
border-color={sel}
border-size=2
border-radius=20
progress-color=over {lbg}

icons=1
max-icon-size=44
icon-border-radius=12
icon-location=left
markup=1
actions=1
max-visible=3
group-by=app-name
default-timeout=6000
ignore-timeout=1

on-touch=dismiss
on-button-left=dismiss
on-button-middle=invoke-default-action
on-button-right=dismiss

format=<span foreground="{acc}" weight="bold" size="small">%a</span>\\n<b>%s</b>\\n<span foreground="{lfg}">%b</span>

[urgency=low]
border-color={sel}
default-timeout=3000

[urgency=normal]
border-color={acc}cc

[urgency=critical]
border-color={red}
default-timeout=15000

[category=email]
border-color={blue}
default-timeout=0
format=<span foreground="{blue}" weight="bold" size="small">󰇮 %a</span>\\n<b>%s</b>\\n<span foreground="{lfg}">%b</span>

[category=email.arrived]
border-color={red}
default-timeout=0
format=<span foreground="{red}" weight="bold" size="small">󰇮 %a</span>\\n<b>%s</b>\\n<span foreground="{lfg}">%b</span>

[category=im.received]
border-color={green}
format=<span foreground="{green}" weight="bold" size="small">󰍡 %a</span>\\n<b>%s</b>\\n<span foreground="{lfg}">%b</span>

[category=transfer.complete]
border-color={cyan}
default-timeout=7000

[category=device.error]
border-color={red}
default-timeout=15000

[category=presence.online]
default-timeout=2000

[app-name=Firefox]
border-color={magenta}

[app-name=progress]
progress-color=over {green}

[mode=do-not-disturb]
invisible=1
"""
            atomic_write(MAKO_CONF, mako_txt)
        except Exception:
            pass

    # 8. Claude Code omarchy theme (~/.claude/themes/omarchy.json)
    if os.path.isdir(os.path.dirname(CLAUDE_THEME_JSON)):
        claude_theme = {
            "name": "Omarchy",
            "base": "dark",
            "overrides": {
                "claude": acc,
                "claudeShimmer": bfg,
                "text": fg,
                "inverseText": ddbg,
                "inactive": dfg,
                "inactiveShimmer": lfg,
                "subtle": muted,
                "suggestion": cyan,
                "permission": blue,
                "permissionShimmer": bblue,
                "remember": yellow,
                "success": green,
                "error": red,
                "warning": yellow,
                "warningShimmer": byellow,
                "merged": magenta,
                "promptBorder": acc,
                "promptBorderShimmer": bfg,
                "planMode": cyan,
                "autoAccept": yellow,
                "bashBorder": byellow,
                "ide": bcyan,
                "diffAdded": mix_hex(bg, green, 0.18),
                "diffRemoved": mix_hex(bg, red, 0.20),
                "diffAddedDimmed": mix_hex(bg, green, 0.10),
                "diffRemovedDimmed": mix_hex(bg, red, 0.12),
                "diffAddedWord": mix_hex(bg, green, 0.30),
                "diffRemovedWord": mix_hex(bg, red, 0.32),
                "userMessageBackground": lbg,
                "userMessageBackgroundHover": surf,
                "composerSidebarBackground": dbg,
                "bashMessageBackgroundColor": lbg,
                "memoryBackgroundColor": lbg,
                "selectionBg": sel,
                "rate_limit_fill": acc,
                "rate_limit_empty": muted,
                "briefLabelYou": yellow,
                "briefLabelClaude": acc,
            },
        }
        atomic_write(CLAUDE_THEME_JSON, json.dumps(claude_theme, indent=2) + "\n")
