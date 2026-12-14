# Mango migration plan
- Installed: mangowm 0.19.15, scenefx 0.5, wlroots0.20 0.20.2 (pacman). Hyprland untouched.
- Buffers: libomagbm-wlr.so = omagbm6 minus aquamarine damage/ring hooks, plus XBGR/ABGR8888 (scenefx effect fbs). Proven nested.
- Session: mango-session/mango-window (root, WLR_BACKENDS=wayland, appid-shim + shim preloaded, OMAGBM_SCALE=2).
- Touch: mango handles wlr_touch natively (touch_enable_mouse_emulation) and pointer gestures (gesturebind swipe). Plan: shim hooks
  wl_proxy_add_listener for wl_touch (+scale x/y), finger-count state machine; 2 fingers -> axis via backend pointer listener,
  3 fingers -> zwp_pointer_gesture swipe via backend listener / pinch + tap3 -> commands; fingers inside oma-touch-regions rect pass through.
  Test via an injection FIFO in the shim. Launcher needs the mango app_id in style.toml raw-touch.
- Helpers to port (hyprctl users): bar-manager, hypr-fit (not needed: wlroots follows window), oma-touch-regions, hypr-desk,
  clip, drawer-toggle, hypr-paste-img, hypr-firefox -> mmsg get all-monitors/focusing-client, mmsg dispatch. Waybar: dwl/tags + dwl/window.
