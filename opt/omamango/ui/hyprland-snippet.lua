-- Notification drawer for Hyprland (additive; same app as on mango). Append to ~/.config/hypr/hyprland.lua.
-- Needs no hypr-run: the drawer is a plain Wayland layer-shell client that talks to mako over D-Bus.
hl.bind("SUPER + N", hl.dsp.exec_cmd("/opt/omamango/ui/notif-drawer toggle"))   -- notifications
hl.bind("code:203", hl.dsp.exec_cmd("/opt/omamango/ui/notif-drawer toggle"))    -- optional spare key
-- Swipe-down-from-top: the patched libaquamarine (v5) only knows 3-finger gestures; 3-finger down is already
-- "hide keyboard", and no hl.gesture line can express "starts at the top edge". Hyprland therefore uses the key bind
-- (or the bar's ☰ menu) until aquamarine gets an AQ_EDGE_TOP_CMD hook like mango's OMA_EDGE_TOP_CMD.
