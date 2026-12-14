# Mobile Oma Dotfiles & Shims

Dotfiles, Wayland compositor configs (Mango & Hyprland), omalauncher `.owl` faces/widgets, custom Wayland/GBM/touch shims, and upstream patches for running a mobile Linux desktop inside Android [omalauncher](https://github.com/SimonSchubert/omalauncher) (Arch Linux ARM under proot, tuned for foldable phones like Galaxy Z Fold).

## Layout

- **`config/`** — `~/.config` files (excluding `nvim` and any credentials/browser profiles):
  - `omalauncher/` — launcher `style.toml`, `home/layout.toml`, custom `.owl` faces/widgets (`mango.owl`, `30-pwrtop.owl`, `inbox.owl`, `inkpad.owl`, `mango-window.owl`, etc.), and Inkpad Python helpers.
  - `mango/` & `waybar-mango/` — Mango WM `config.conf`, `bar/` managers (`bar-manager`, `kbd-set`, `barmode`, `burger`, `clip`, `hypr-desk`), and 4 responsive Waybar configs (landscape/portrait × top/compact, with hole-punch spacer).
  - `hypr/` & `waybar/` — Hyprland `hyprland.lua`, `bar/` helpers, and Waybar configs.
  - `foot/`, `kitty/`, `fuzzel/`, `mako/`, `btop/`, `fastfetch/`, `fontconfig/`, `gtk-3.0/`, `gtk-4.0/`, `nwg-drawer/`, `nwg-dock-hyprland/`, `pipewire/`, `wireplumber/`, `xdg-desktop-portal*`, `zathura/`, `lazygit/`, `tmux/`, `starship.toml`, `chromium-flags.conf`, `code-flags.conf`, `mimeapps.list`.
- **`home/`** — Shell & terminal dotfiles (`.bashrc`, `.zshrc`, `.zshenv`, `.tmux.conf`, `.octaverc`).
- **`opt/omamango/`** — Mango runtime scripts, UI daemons, webapps, mail/calendar notifiers, and C/C++ shim sources:
  - Session & tile lifecycle: `mango-tile`, `mango-session`, `mango-window`, `mango-beat`, `mango-idle-watch`, `mango-kbd`, `mango-kbd-run`, `oma-touch-regions`, `oma-dictate`.
  - `ui/` — `notif-daemon` (GTK3 LayerShell popup daemon with tap-to-open, swipe/button dismiss-to-unhandled, and `makoctl` D-Bus compatibility), `notif-drawer`, `notify-bridge`, `notify-tui`, `mango-launcher`.
  - `mail/` — `mail-notify`, `cal-notify`, `mail-open` (Google Gmail/Calendar notification pollers; tokens kept outside repo in `~/.config/mail-tui/`).
  - `webapps/` — `webapp-launch` (with `MOBILE=1` mobile UA + forced touch events), `webapp-manager`, `webapp-add`, `appid-shim2.c`, `apps/*.env`.
  - `src/`:
    - `omagbm-wlr/` — `libomagbm-wlr.so` (zero-copy GBM/Wayland buffer shim + multi-finger gesture engine, bottom/top edge gestures, side touch deadzone, native `wlr_cursor` swipe injection, and selftest).
    - `kbd-mode/` — fast C live keyboard mode switcher (`translucent` / `pan` / `pan-full` / `pan-translucent` / `resize`) via `flock` + Mango IPC + `SIGRTMIN+2` to `wvkbd-mobintl`.
    - `wvkbd-popupfix/`, `procroot-shim/`, `xdpw-gbm-guard/`, `mango-inkpad/`.
- **`opt/omahypr/`** — Hyprland session/tile scripts, `oma-swipe`, `oma-touch-regions`, and `omagbm.c`.
- **`local/`** — Custom scripts from `~/.local/bin`, `omazen` C shims, D-Bus service override (`fr.emersion.mako.service`), and custom `.desktop` entries.
- **`patches/`** — Clean upstream diffs & custom build sources:
  - `mango-0.19.15/mango-0.19.15-omamango.patch` — GPU keyboard screen panning (`kbd-pan` auto/full/manual IPC), `nudge-frame` IPC for idle tile re-attachment, and `SIGSEGV`/`SIGABRT`/`SIGBUS`/`SIGFPE`/`SIGUSR1` backtrace handler.
  - `wvkbd-mobintl/wvkbd-mobintl-omamango.patch` — split landscape layout, center-gap live opacity drag + HUD, horizontal edge padding (`--pad-x` / `--pad-x-landscape`), `KbdMode` button, and live `SIGRTMIN+2` mode reload without restarting `wvkbd`.
  - `omahypr-appid/appid-shim.c` — `xdg_toplevel.set_app_id` rewrite + `SIGUSR2` live tile re-attachment.
  - `omagbm6/` & `aq-touch/` — Hyprland GBM shim and Aquamarine touch support.

## Excluded Intentionally

- `~/.config/nvim` (managed separately)
- OAuth tokens, credentials, browser profiles, caches, and compiled `.so` / ELF binaries
