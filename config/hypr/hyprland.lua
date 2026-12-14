-- Hyprland in a phone launcher tab (omalauncher workspace face → hypr). Omarchy-style, gruvbox colours,
-- sized for touch. Started by /opt/omahypr/hypr-tile → hypr-session as the user hypr.
-- Apps start without the GPU-buffer shim (env -u LD_PRELOAD).
-- MESA_VK_WSI_DEBUG=sw: Turnip can't make a GPU swapchain on nested Hyprland ("zink: could not create
-- swapchain"), so GL/Vulkan apps copy frames through shared memory
local run      = "env -u LD_PRELOAD -u OMA_APP_ID -u WAYLAND_DEBUG MESA_VK_WSI_DEBUG=sw "
-- kitty if it can start (it needs GL), else foot
local terminal = run .. "/opt/omahypr/hypr-run sh -c 'kitty || foot'"
local menu     = run .. "/opt/omahypr/hypr-run fuzzel"
-- full-screen app grid (apps launch on their own: 0.57's hyprctl dispatch takes Lua, not "exec")
local drawer   = "/opt/omahypr/drawer-toggle"   -- app grid sized for the screen, most used apps first (see that script)

-- the launcher's window is the monitor; scale 2 = the phone's density (the shim renders at full res)
hl.monitor({ output = "", mode = "preferred", position = "auto", scale = 2 })

hl.on("hyprland.start", function()
    hl.exec_cmd(run .. "swaybg -m fill -i " .. os.getenv("HOME") .. "/.config/hypr/wallpaper.jpg")
    hl.exec_cmd(run .. "/opt/omahypr/hypr-fit")   -- follow the launcher window's size (rotation, keyboard)
    hl.exec_cmd(run .. "/root/.config/hypr/bar/bar-manager")    -- waybar: top bar, or the compact bottom one (barmode), narrower in portrait
    hl.exec_cmd(run .. "/root/.config/hypr/bar/burger") -- the ☰ button (compact mode only), bottom left, above fullscreen windows
    hl.exec_cmd(run .. "mako")
    -- on-screen keyboard with Alt/Ctrl/Super/Esc/arrows, hidden until the bar's ⌨ pill (SIGRTMIN toggles it)
    hl.exec_cmd(run .. "/opt/omahypr/hypr-kbd-run")
    -- keeps the keyboard's rectangle for libaquamarine, so fingers on the keyboard are real multi-touch
    hl.exec_cmd(run .. "/opt/omahypr/oma-touch-regions")
    hl.exec_cmd(run .. "/opt/omahypr/oma-app-usage")   -- counts app launches for the app grid's most-used strip
    -- touch on the empty desktop: long press opens the app grid, swipe left/right changes workspace
    hl.exec_cmd(run .. "/root/.config/hypr/bar/hypr-desk '" .. drawer .. "'")
    -- (a dock: nwg-dock-hyprland -x -i 40 -mb 8 -lp start -c '<drawer>'; dropped, the user prefers none)
    hl.exec_cmd(run .. "/root/.config/hypr/bar/clip watch")   -- clipboard history for Ctrl+Alt+Shift+V
    hl.exec_cmd(terminal)
end)

-- gruvbox (Omarchy's theme): yellow for the focused window
local fg, muted, bg = "rgb(d8a657)", "rgba(66, 92, 84, 0.0)", "rgb(1e1e1e)"

hl.config({
    general = {
        gaps_in = 5, gaps_out = 10, border_size = 2,
        col = { active_border = fg, inactive_border = muted },
        layout = "dwindle",
        resize_on_border = true,          -- drag a gap to resize, there's no Super+mouse on a phone
    },
    decoration = {
        rounding = 10,
        shadow = { enabled = false },
        -- translucent terminals over a softened wallpaper; light settings for the phone's GPU
        blur = { enabled = true, size = 5, passes = 2, new_optimizations = true,
                xray = true, noise = 0 },   -- xray: blur only the wallpaper, not windows beneath (tiled, so same look),
    },
    animations = { enabled = true },
    dwindle = { preserve_split = true },
    input = {
        follow_mouse = 1, kb_layout = "us",
        repeat_delay = 200, repeat_rate = 60,   -- quick key repeat (held keys, wvkbd too)
        scroll_factor = 0.4,                    -- the launcher's touch scrolling was too fast
    },
    cursor = { hide_on_touch = true, inactive_timeout = 3 },
    -- triple-buffered scheduling: Firefox scroll 48 -> 74 fps here (nested, 120 Hz); vfr made no difference
    render = { new_render_scheduling = true, cm_enabled = false },   -- cm off: skips the colour-management shader stage,
    misc = {
        disable_splash_rendering = true, disable_hyprland_logo = true, disable_watchdog_warning = true,
        background_color = bg,
    },
})

-- Keys: Alt+Ctrl navigates, Alt+Ctrl+Shift acts (phone keyboards rarely have Super).
local nav, mod = "ALT + CTRL", "ALT + CTRL + SHIFT"
for i = 1, 5 do
    hl.bind(nav .. " + " .. i, hl.dsp.focus({ workspace = i }))          -- go to workspace i
    hl.bind(mod .. " + " .. i, hl.dsp.window.move({ workspace = i }))    -- send the window there
end
-- Vim-style on Dvorak's home row (d h t n sit where h j k l do on qwerty): d left, h down, t up, n right.
-- Alt+Ctrl+<key> moves focus, Alt+Ctrl+Shift+<key> moves the window; the arrow keys do the same.
for key, dir in pairs({ left = "left", right = "right", up = "up", down = "down", d = "left", h = "down", t = "up", n = "right" }) do
    hl.bind(nav .. " + " .. key, hl.dsp.focus({ direction = dir }))
    hl.bind(mod .. " + " .. key, hl.dsp.window.move({ direction = dir }))
end
hl.bind(mod .. " + Return", hl.dsp.exec_cmd(terminal))
hl.bind(mod .. " + Space",  hl.dsp.exec_cmd(menu))     -- quick search
hl.bind(mod .. " + R",      hl.dsp.exec_cmd(menu))     -- app launcher
hl.bind(mod .. " + K",      hl.dsp.exec_cmd("/root/.config/hypr/bar/ui kbd"))  -- on-screen keyboard
-- the on-screen keyboard's own keys (our wvkbd build, /opt/omahypr/bin): ▼ sends F24 (hide it), ⎘ F23 (paste image)
hl.bind("code:202", hl.dsp.exec_cmd("/root/.config/hypr/bar/ui kbd"))
hl.bind("code:201", hl.dsp.exec_cmd(run .. "/opt/omahypr/hypr-paste-img"))
hl.bind("code:200", hl.dsp.exec_cmd(run .. "/opt/omahypr/hypr-run /root/.config/hypr/bar/clip pick"))  -- the keyboard's Clip key (F22, was Del): clipboard history
hl.bind(mod .. " + V",      hl.dsp.exec_cmd(run .. "/opt/omahypr/hypr-run /root/.config/hypr/bar/clip pick"))  -- clipboard history
hl.bind(mod .. " + A",      hl.dsp.exec_cmd(run .. drawer))  -- app grid
hl.bind(mod .. " + W",      hl.dsp.window.close())
hl.bind("SUPER + W", hl.dsp.exec_cmd("/root/.config/hypr/bar/ui bar"))   -- show/hide the bar (as ☰ does)
hl.bind("SUPER + S", hl.dsp.exec_cmd("sh -c 'grim - | wl-copy --type image/png'"))  -- whole screen to the clipboard
hl.bind(mod .. " + M",      hl.dsp.exec_cmd("/root/.config/hypr/bar/barmode toggle"))  -- waybar: top <-> compact
hl.bind(mod .. " + B",      hl.dsp.exec_cmd(run .. "/opt/omahypr/hypr-run /root/.local/bin/hypr-firefox"))  -- browser
hl.bind(mod .. " + P",      hl.dsp.exec_cmd(run .. "/opt/omahypr/hypr-run sh -c 'kitty -e spotify_player || foot spotify_player'"))  -- Spotify TUI
hl.bind(mod .. " + F",      hl.dsp.window.fullscreen())
hl.bind(mod .. " + G",      hl.dsp.window.float({ action = "toggle" }))  -- (was T; T now moves the window up)
hl.bind(mod .. " + X",      hl.dsp.layout("togglesplit"))   -- (was S; S is now the screenshot)
hl.bind(mod .. " + S",      hl.dsp.exec_cmd("sh -c 'grim - | wl-copy --type image/png'"))  -- whole screen to the clipboard
hl.bind(mod .. " + mouse:272", hl.dsp.window.drag(),   { mouse = true })
hl.bind(mod .. " + mouse:273", hl.dsp.window.resize(), { mouse = true })

-- Any keyboard input (physical or the on-screen keyboard) brings the compact bar back to the top.
-- Ignored for 2 s after a mode change, so the Alt+Ctrl+Shift+M chord that went compact doesn't undo itself.
-- `barmode auto off` disables this.
local home = os.getenv("HOME")
local last_switch = 0
hl.on("input.keyboard.key", function()
    local now = os.time()
    if now <= last_switch then return end
    local f = io.open(home .. "/.cache/omahypr/barmode")
    if not f then return end
    local mode, since = (f:read("l") or ""):match("^(%S+)%s*(%d*)")
    f:close()
    if mode ~= "compact" or now - (tonumber(since) or 0) < 2 then return end
    local a = io.open(home .. "/.cache/omahypr/barauto")
    local auto = a and a:read("l") or "on"
    if a then a:close() end
    if auto == "off" then return end
    last_switch = now
    hl.exec_cmd("/root/.config/hypr/bar/barmode top")
end)

-- three-finger touch gestures (libaquamarine turns three fingers on the launcher window into pointer swipe/pinch events)
hl.gesture({ fingers = 3, direction = "horizontal", action = "workspace" })                 -- swipe left/right: next/previous workspace
hl.gesture({ fingers = 3, direction = "up", action = { finish = function() hl.exec_cmd("/root/.config/hypr/bar/kbd-set show") end } })   -- swipe up: show the on-screen keyboard
hl.gesture({ fingers = 3, direction = "down", action = { finish = function() hl.exec_cmd("/root/.config/hypr/bar/kbd-set hide") end } })  -- swipe down: hide it
hl.gesture({ fingers = 3, direction = "pinch", action = "fullscreen" })                     -- pinch in or out: toggle fullscreen

-- momentum for the three-finger workspace swipe: a short flick is enough (speed forces the switch), the swipe finishes on a
-- slightly shorter distance, and the finish animation keeps the speed of the flick
hl.config({
    gestures = {
        workspace_swipe_cancel_ratio = 0.15,
        workspace_swipe_min_speed_to_force = 8,
        workspace_swipe_distance = 350,
    },
})
