"""Shared live dark-theme CSS helper for all omamango GTK3 UI elements."""
import os

THEME_CSS_PATH = os.path.expanduser("~/.cache/omamango/theme-colors.css")

DEFAULT_DEFS = """
@define-color bg #282828;
@define-color bg_dark #1d2021;
@define-color bg_darker #141617;
@define-color surface #32302f;
@define-color surface_hi #3c3836;
@define-color selection #504945;
@define-color muted #928374;
@define-color fg #d4be98;
@define-color fg_bright #ebdbb2;
@define-color fg_dim #bdae93;
@define-color fg_muted #a89984;
@define-color accent #d8a657;
@define-color red #ea6962;
@define-color orange #e78a4e;
@define-color yellow #d8a657;
@define-color green #a9b665;
@define-color cyan #89b482;
@define-color blue #7daea3;
@define-color magenta #d3869b;
"""


def get_color_defs():
    try:
        with open(THEME_CSS_PATH, "r", encoding="utf-8") as f:
            data = f.read().strip()
        if data:
            return DEFAULT_DEFS + "\n" + data + "\n"
    except OSError:
        pass
    return DEFAULT_DEFS + "\n"


def load_themed_css(css_body):
    return (get_color_defs() + "\n" + css_body).encode("utf-8")


def watch_theme_css(provider, css_body, interval_ms=2000):
    """For persistent GTK3 daemons (notif-daemon, burger): reload CSS live when theme changes."""
    from gi.repository import GLib

    last_mtime = [0.0]
    try:
        last_mtime[0] = os.path.getmtime(THEME_CSS_PATH)
    except OSError:
        pass

    def _check():
        try:
            mt = os.path.getmtime(THEME_CSS_PATH)
        except OSError:
            return True
        if mt != last_mtime[0]:
            last_mtime[0] = mt
            try:
                provider.load_from_data(load_themed_css(css_body))
            except Exception:
                pass
        return True

    GLib.timeout_add(interval_ms, _check)
