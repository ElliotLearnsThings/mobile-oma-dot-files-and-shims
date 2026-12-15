"""Touch-native Agent Threads panel embedded inside mango-launcher.

Supports:
  - Spawning detached `agy` or `claude` background agents with 1-tap toggle
  - Active working & unread new-response cards staying visible at the top
  - Swipe-left to settle (matching notif-drawer feel) + quick Settle / Attach buttons
  - Up to 20 Settled history items displayed as compact short-description rows
  - Full thread conversation view with follow-up replies & terminal Attach (`kitty`)
  - Automatic settle after viewing a thread with no follow-up action
"""
import os
import subprocess
import time

import gi
gi.require_version("Gtk", "3.0")
gi.require_version("Gdk", "3.0")
from gi.repository import Gtk, Gdk, GLib, Pango  # noqa: E402

import agent_store  # noqa: E402

TAP_SLOP = 16
SWIPE_DX = 80
SWIPE_DY = 55
HINT_DX = 18

AGENT_CSS = """
.ag-composer {
  background-color: @bg;
  border: 1.5px solid alpha(@accent, 0.30);
  border-radius: 16px;
  padding: 10px 12px;
}
.ag-composer:focus-within {
  border-color: @accent;
}
button.ag-seg {
  min-height: 36px;
  min-width: 72px;
  padding: 0 14px;
  border-radius: 18px;
  background-image: none;
  background-color: @surface;
  color: @fg_muted;
  border: 1px solid alpha(@fg, 0.14);
  font-size: 11pt;
  font-weight: bold;
  box-shadow: none;
}
button.ag-seg.active-agy {
  background-color: @accent;
  color: @bg_darker;
  border-color: @accent;
}
button.ag-seg.active-claude {
  background-color: @orange;
  color: @bg_darker;
  border-color: @orange;
}
entry.ag-input {
  background-color: alpha(@bg_dark, 0.85);
  background-image: none;
  border: 1px solid alpha(@fg, 0.16);
  border-radius: 12px;
  box-shadow: none;
  color: @fg_bright;
  font-size: 13pt;
  min-height: 44px;
  padding: 0 12px;
  caret-color: @accent;
}
entry.ag-input:focus {
  border-color: @accent;
}
entry.ag-input placeholder {
  color: @muted;
}
button.ag-send {
  min-height: 44px;
  min-width: 68px;
  padding: 0 14px;
  border-radius: 12px;
  background-image: none;
  background-color: @accent;
  color: @bg_darker;
  border: 1px solid @accent;
  font-size: 12pt;
  font-weight: bold;
  box-shadow: none;
}
button.ag-send:hover {
  background-color: alpha(@accent, 0.88);
}
button.ag-send:disabled {
  background-color: @surface;
  color: @muted;
  border-color: alpha(@fg, 0.10);
}
.ag-section-lbl {
  color: @accent;
  font-size: 11pt;
  font-weight: bold;
}
.ag-summary-lbl {
  color: @fg_muted;
  font-size: 10.5pt;
}
.ag-card {
  background-color: alpha(@bg, 0.92);
  border: 1px solid alpha(@fg, 0.12);
  border-radius: 16px;
  min-height: 68px;
}
.ag-card.ag-working {
  border-color: alpha(@blue, 0.55);
  background-color: alpha(@surface, 0.90);
}
.ag-card.ag-unread {
  border-color: alpha(@green, 0.50);
  background-color: alpha(@bg, 0.96);
}
.ag-card.ag-error {
  border-color: alpha(@red, 0.50);
}
.ag-card.hint-done {
  background-color: alpha(@green, 0.22);
  border-color: @green;
}
.ag-card.hint-back {
  background-color: alpha(@blue, 0.22);
  border-color: @blue;
}
.ag-stripe-working { background-color: @blue; border-radius: 16px 0 0 16px; }
.ag-stripe-unread { background-color: @green; border-radius: 16px 0 0 16px; }
.ag-stripe-error { background-color: @red; border-radius: 16px 0 0 16px; }
.ag-stripe-settled { background-color: @selection; border-radius: 12px 0 0 12px; }
.ag-badge-agy {
  background-color: alpha(@accent, 0.20);
  color: @accent;
  border-radius: 8px;
  padding: 2px 8px;
  font-size: 9.8pt;
  font-weight: bold;
}
.ag-badge-claude {
  background-color: alpha(@orange, 0.22);
  color: @orange;
  border-radius: 8px;
  padding: 2px 8px;
  font-size: 9.8pt;
  font-weight: bold;
}
.ag-status-working {
  background-color: alpha(@blue, 0.22);
  color: @blue;
  border-radius: 8px;
  padding: 2px 8px;
  font-size: 9.8pt;
  font-weight: bold;
}
.ag-status-unread {
  background-color: alpha(@green, 0.22);
  color: @green;
  border-radius: 8px;
  padding: 2px 8px;
  font-size: 9.8pt;
  font-weight: bold;
}
.ag-status-error {
  background-color: alpha(@red, 0.22);
  color: @red;
  border-radius: 8px;
  padding: 2px 8px;
  font-size: 9.8pt;
  font-weight: bold;
}
.ag-status-settled {
  background-color: alpha(@muted, 0.18);
  color: @fg_muted;
  border-radius: 8px;
  padding: 2px 8px;
  font-size: 9.8pt;
  font-weight: bold;
}
.ag-title {
  color: @fg_bright;
  font-size: 12.5pt;
  font-weight: bold;
}
.ag-preview {
  color: @fg_dim;
  font-size: 11pt;
}
.ag-age {
  color: @muted;
  font-size: 10pt;
}
button.ag-act {
  min-width: 42px;
  min-height: 42px;
  border-radius: 12px;
  background-image: none;
  background-color: @surface;
  color: @fg;
  border: 1px solid alpha(@fg, 0.14);
  font-size: 13pt;
  box-shadow: none;
  padding: 0 8px;
}
button.ag-act:hover {
  background-color: @surface_hi;
  border-color: @accent;
  color: @fg_bright;
}
button.ag-act-stop {
  color: @red;
  border-color: alpha(@red, 0.35);
}
button.ag-act-settle {
  color: @green;
  border-color: alpha(@green, 0.35);
}
button.ag-act-attach {
  color: @blue;
  border-color: alpha(@blue, 0.35);
}
button.ag-settled-toggle {
  min-height: 36px;
  padding: 0 12px;
  border-radius: 12px;
  background-image: none;
  background-color: alpha(@surface, 0.65);
  color: @fg_muted;
  border: 1px solid alpha(@fg, 0.10);
  font-size: 11pt;
  font-weight: bold;
  box-shadow: none;
}
button.ag-settled-toggle:hover {
  background-color: @surface;
  color: @fg_bright;
}
.ag-settled-row {
  background-color: alpha(@bg, 0.58);
  border: 1px solid alpha(@fg, 0.08);
  border-radius: 12px;
  min-height: 44px;
}
.ag-settled-row.hint-back {
  background-color: alpha(@blue, 0.22);
  border-color: @blue;
}
.ag-settled-desc {
  color: @fg_dim;
  font-size: 11.5pt;
}
.ag-thread-hdr {
  background-color: @bg;
  border: 1px solid alpha(@fg, 0.12);
  border-radius: 14px;
  padding: 8px 10px;
}
.ag-msg-user {
  background-color: alpha(@surface_hi, 0.85);
  border: 1px solid alpha(@fg, 0.14);
  border-radius: 14px;
  padding: 10px 12px;
}
.ag-msg-assistant {
  background-color: @bg;
  border: 1px solid alpha(@accent, 0.32);
  border-left: 3px solid @accent;
  border-radius: 14px;
  padding: 10px 12px;
}
.ag-msg-error {
  background-color: alpha(@red, 0.12);
  border: 1px solid alpha(@red, 0.40);
  border-radius: 14px;
  padding: 10px 12px;
}
.ag-msg-working {
  background-color: alpha(@blue, 0.14);
  border: 1px solid alpha(@blue, 0.45);
  border-radius: 14px;
  padding: 12px 14px;
}
.ag-msg-role {
  color: @accent;
  font-size: 10pt;
  font-weight: bold;
}
.ag-msg-role-user {
  color: @fg_muted;
  font-size: 10pt;
  font-weight: bold;
}
.ag-msg-role-err {
  color: @red;
  font-size: 10pt;
  font-weight: bold;
}
.ag-msg-body {
  color: @fg_bright;
  font-size: 12pt;
}
.ag-empty {
  color: @muted;
  font-size: 12pt;
}
button.agent-top-btn {
  min-width: 46px;
  min-height: 46px;
  border-radius: 13px;
  background-image: none;
  background-color: @surface;
  color: @fg;
  border: 1px solid alpha(@fg, 0.14);
  font-size: 13pt;
  font-weight: bold;
  box-shadow: none;
  padding: 0 12px;
}
button.agent-top-btn:hover {
  background-color: @surface_hi;
  color: @fg_bright;
}
button.agent-top-btn.has-new {
  background-color: alpha(@green, 0.20);
  color: @green;
  border-color: alpha(@green, 0.55);
}
button.agent-top-btn.has-working {
  background-color: alpha(@blue, 0.22);
  color: @blue;
  border-color: alpha(@blue, 0.55);
}
button.agent-top-btn.mode-active {
  background-color: @accent;
  color: @bg_darker;
  border-color: @accent;
}
"""


def _set_class(widget, cls, enabled):
    ctx = widget.get_style_context()
    if enabled:
        ctx.add_class(cls)
    else:
        ctx.remove_class(cls)


def _fire_kbd(action):
    try:
        subprocess.Popen(
            ["/root/.config/mango/bar/kbd-set", action],
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
        )
    except OSError:
        pass


class AgentPanel(Gtk.Box):
    """Embeddable GTK3 Agent Threads panel for mango-launcher."""

    def __init__(self, on_close_launcher, on_request_resize, on_counts_changed=None):
        super().__init__(orientation=Gtk.Orientation.VERTICAL, spacing=8)
        self.on_close_launcher = on_close_launcher
        self.on_request_resize = on_request_resize
        self.on_counts_changed = on_counts_changed

        self.threads = []
        self.selected_agent = "agy"
        self.settled_expanded = True
        self._last_sig = None
        self._tick_count = 0
        self._poll_id = 0
        self._working_labels = []  # list of (Gtk.Label, turn_started_at, prefix)

        # Currently viewed thread tracking ("after view no action -> settled")
        self._viewing_tid = None
        self._viewing_took_action = False
        self._thread_reply_entry = None
        self._thread_send_btn = None

        self.stack = Gtk.Stack()
        self.stack.set_transition_type(Gtk.StackTransitionType.CROSSFADE)
        self.stack.set_transition_duration(90)
        self.pack_start(self.stack, True, True, 0)

        self.list_page = self._build_list_page()
        self.thread_page = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=8)
        self.stack.add_named(self.list_page, "list")
        self.stack.add_named(self.thread_page, "thread")
        self.stack.set_visible_child_name("list")

        self.reload(force=True)

    # ---------------------------------------------------------------- public API

    def start_polling(self):
        if not self._poll_id:
            self._poll_id = GLib.timeout_add(650, self._on_poll_tick)

    def stop_polling(self):
        if self._poll_id:
            GLib.source_remove(self._poll_id)
            self._poll_id = 0

    def prefill_prompt(self, text, focus=True):
        """Carry a typed prompt into the Agent composer and focus it."""
        self.show_list()
        if text:
            self.ask_entry.set_text(text)
            self.ask_entry.set_position(-1)
        if focus:
            self.ask_entry.grab_focus()

    def focus_composer(self):
        if self.stack.get_visible_child_name() == "thread" and self._thread_reply_entry is not None:
            self._thread_reply_entry.grab_focus()
        else:
            self.ask_entry.grab_focus()

    def is_in_thread_view(self):
        return self.stack.get_visible_child_name() == "thread"

    def handle_escape(self):
        """If in Thread View, return to List View (and settle if no action); else return False."""
        if self.is_in_thread_view():
            self.show_list()
            return True
        return False

    def finalize_viewed_thread(self):
        """Auto-settle the currently viewed thread if the user took no action."""
        tid = self._viewing_tid
        took = self._viewing_took_action
        self._viewing_tid = None
        self._viewing_took_action = False
        if tid and not took:
            t = agent_store.get_thread(tid)
            if t and t.get("status") in ("unread", "error"):
                agent_store.settle_thread(tid)
                self.reload(force=True)

    def show_list(self):
        self.finalize_viewed_thread()
        self.stack.set_visible_child_name("list")
        self.reload(force=True)

    # ---------------------------------------------------------------- list page UI

    def _build_list_page(self):
        box = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=10)

        # Quick Ask Composer
        comp = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=8)
        comp.get_style_context().add_class("ag-composer")

        top_row = Gtk.Box(orientation=Gtk.Orientation.HORIZONTAL, spacing=8)
        self.seg_btns = {}
        for ag, label in (("agy", "󰚩 agy"), ("claude", "󰧑 claude")):
            b = Gtk.Button(label=label)
            b.get_style_context().add_class("ag-seg")
            b.connect("clicked", self._on_select_agent, ag)
            self.seg_btns[ag] = b
            top_row.pack_start(b, False, False, 0)

        self.summary_lbl = Gtk.Label(label="")
        self.summary_lbl.get_style_context().add_class("ag-summary-lbl")
        self.summary_lbl.set_xalign(1.0)
        top_row.pack_end(self.summary_lbl, True, True, 2)
        comp.pack_start(top_row, False, False, 0)

        in_row = Gtk.Box(orientation=Gtk.Orientation.HORIZONTAL, spacing=8)
        self.ask_entry = Gtk.Entry()
        self.ask_entry.get_style_context().add_class("ag-input")
        self.ask_entry.set_hexpand(True)
        self.ask_entry.add_events(Gdk.EventMask.BUTTON_PRESS_MASK | Gdk.EventMask.TOUCH_MASK)
        self.ask_entry.connect("activate", lambda *_: self._on_submit_new())
        self.ask_entry.connect("button-press-event", self._on_input_tap)
        self.ask_entry.connect("touch-event", self._on_input_touch)
        in_row.pack_start(self.ask_entry, True, True, 0)

        self.ask_btn = Gtk.Button(label="󰒊 Ask")
        self.ask_btn.get_style_context().add_class("ag-send")
        self.ask_btn.connect("clicked", lambda *_: self._on_submit_new())
        in_row.pack_end(self.ask_btn, False, False, 0)
        comp.pack_start(in_row, False, False, 0)

        box.pack_start(comp, False, False, 0)

        # Scrollable active + settled list
        self.list_scroll = Gtk.ScrolledWindow()
        self.list_scroll.set_policy(Gtk.PolicyType.NEVER, Gtk.PolicyType.AUTOMATIC)
        self.list_scroll.set_overlay_scrolling(True)
        self.list_scroll.set_kinetic_scrolling(True)
        self.list_scroll.set_vexpand(True)

        self.list_content = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=8)
        self.list_scroll.add(self.list_content)
        box.pack_start(self.list_scroll, True, True, 0)
        return box

    def _update_agent_pills(self):
        for ag, b in self.seg_btns.items():
            _set_class(b, "active-agy", ag == "agy" and self.selected_agent == "agy")
            _set_class(b, "active-claude", ag == "claude" and self.selected_agent == "claude")
        self.ask_entry.set_placeholder_text(f"Ask {self.selected_agent} (detached)...")

    def _on_select_agent(self, _btn, ag):
        self.selected_agent = ag
        agent_store.set_default_agent(ag)
        self._update_agent_pills()
        self.ask_entry.grab_focus()

    def _on_input_tap(self, _w, _ev):
        _fire_kbd("show")
        if self.on_request_resize:
            GLib.timeout_add(160, self.on_request_resize)
        return False

    def _on_input_touch(self, w, ev):
        if ev.type == Gdk.EventType.TOUCH_BEGIN:
            self._on_input_tap(w, ev)
        return False

    def _on_submit_new(self):
        prompt = self.ask_entry.get_text().strip()
        if not prompt:
            return
        self.ask_entry.set_text("")
        agent_store.create_thread(self.selected_agent, prompt)
        _fire_kbd("hide")
        if self.on_request_resize:
            GLib.timeout_add(160, self.on_request_resize)
        self.reload(force=True)
        self.list_scroll.get_vadjustment().set_value(0)

    # ---------------------------------------------------------------- polling & reload

    def _on_poll_tick(self):
        self._tick_count += 1
        # Update live elapsed-time labels every tick without rebuilding widgets
        now = time.time()
        for lbl, started, prefix in list(self._working_labels):
            try:
                sec = max(0, int(now - float(started)))
                lbl.set_text(f"{prefix}{sec}s")
            except Exception:
                pass

        # Periodically reconcile dead workers if any are marked working
        need_reconcile = (self._tick_count % 4 == 0) and any(
            t.get("status") == "working" for t in self.threads
        )
        sig = agent_store.snapshot_sig()
        if sig != self._last_sig or need_reconcile:
            self.reload(force=need_reconcile, reconcile=need_reconcile)
        return True

    def reload(self, force=False, reconcile=True):
        sig = agent_store.snapshot_sig()
        if not force and sig == self._last_sig:
            return
        self.threads, default_ag = agent_store.list_threads(reconcile=reconcile)
        self._last_sig = agent_store.snapshot_sig()
        if not self.selected_agent:
            self.selected_agent = default_ag
        elif force and self._tick_count == 0:
            self.selected_agent = default_ag
        self._update_agent_pills()

        working, unread, error, settled = agent_store.counts(self.threads)
        parts = []
        if working:
            parts.append(f"{working} working")
        if unread:
            parts.append(f"{unread} new")
        if error:
            parts.append(f"{error} err")
        if not parts:
            parts.append(f"{settled} settled" if settled else "idle")
        self.summary_lbl.set_text(" · ".join(parts))

        if self.on_counts_changed:
            self.on_counts_changed(working, unread, error, settled)

        self._working_labels = []
        if self.stack.get_visible_child_name() == "thread" and self._viewing_tid:
            self._rebuild_thread_view(self._viewing_tid)
        else:
            self._rebuild_list_view()

    # ---------------------------------------------------------------- list rendering

    def _rebuild_list_view(self):
        vadj = self.list_scroll.get_vadjustment()
        saved_v = vadj.get_value() if vadj else 0

        for ch in self.list_content.get_children():
            ch.destroy()

        active, settled = agent_store.active_and_settled(self.threads)

        if active:
            hdr = Gtk.Label(label=f"Active & New ({len(active)})")
            hdr.set_xalign(0)
            hdr.get_style_context().add_class("ag-section-lbl")
            self.list_content.pack_start(hdr, False, False, 0)
            for t in active:
                self.list_content.pack_start(self._build_active_card(t), False, False, 0)
        else:
            empty = Gtk.Label(label="No active agents · ask above to start a detached thread")
            empty.set_xalign(0.5)
            empty.set_margin_top(14)
            empty.set_margin_bottom(8)
            empty.get_style_context().add_class("ag-empty")
            self.list_content.pack_start(empty, False, False, 0)

        if settled:
            arrow = "▾" if self.settled_expanded else "▸"
            tog = Gtk.Button(label=f"{arrow}  Settled History ({len(settled)}/{agent_store.MAX_SETTLED})")
            tog.get_style_context().add_class("ag-settled-toggle")
            tog.set_margin_top(6)
            tog.connect("clicked", self._on_toggle_settled)
            self.list_content.pack_start(tog, False, False, 0)

            if self.settled_expanded:
                for t in settled:
                    self.list_content.pack_start(self._build_settled_row(t), False, False, 0)

        self.list_content.show_all()
        if vadj:
            GLib.idle_add(lambda: (vadj.set_value(min(saved_v, max(0, vadj.get_upper() - vadj.get_page_size()))), False)[1])

    def _on_toggle_settled(self, _btn):
        self.settled_expanded = not self.settled_expanded
        self._rebuild_list_view()

    def _build_active_card(self, thread):
        tid = thread["id"]
        status = thread.get("status", "unread")
        agent = thread.get("agent", "agy")

        outer = Gtk.EventBox()
        outer.set_visible_window(False)

        card = Gtk.Box(orientation=Gtk.Orientation.HORIZONTAL, spacing=0)
        card.get_style_context().add_class("ag-card")
        card.get_style_context().add_class(f"ag-{status}")

        stripe = Gtk.Box()
        stripe.set_size_request(6, -1)
        stripe.get_style_context().add_class(f"ag-stripe-{status}")
        card.pack_start(stripe, False, False, 0)

        body = Gtk.Box(orientation=Gtk.Orientation.HORIZONTAL, spacing=10)
        body.set_border_width(10)

        col = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=4)
        col.set_hexpand(True)

        # Meta line: [agy/claude] [Working 12s / NEW / ERR]  age
        meta = Gtk.Box(orientation=Gtk.Orientation.HORIZONTAL, spacing=6)
        ag_lbl = Gtk.Label(label=agent)
        ag_lbl.get_style_context().add_class(f"ag-badge-{agent}")
        meta.pack_start(ag_lbl, False, False, 0)

        if status == "working":
            started = float(thread.get("turn_started_at") or thread.get("updated_at") or time.time())
            sec = max(0, int(time.time() - started))
            st_lbl = Gtk.Label(label=f"Working · {sec}s")
            st_lbl.get_style_context().add_class("ag-status-working")
            self._working_labels.append((st_lbl, started, "Working · "))
        elif status == "error":
            st_lbl = Gtk.Label(label="Error")
            st_lbl.get_style_context().add_class("ag-status-error")
        else:
            st_lbl = Gtk.Label(label="New response")
            st_lbl.get_style_context().add_class("ag-status-unread")
        meta.pack_start(st_lbl, False, False, 0)

        msgs = thread.get("messages") or []
        turns = sum(1 for m in msgs if m.get("role") == "user")
        age_txt = agent_store.format_age(thread.get("updated_at"))
        if turns > 1:
            age_txt = f"{turns} turns · {age_txt}" if age_txt else f"{turns} turns"
        age = Gtk.Label(label=age_txt)
        age.get_style_context().add_class("ag-age")
        meta.pack_end(age, False, False, 0)
        col.pack_start(meta, False, False, 0)

        # Short title
        title = Gtk.Label(label=thread.get("title", "Untitled"))
        title.set_xalign(0)
        title.set_ellipsize(Pango.EllipsizeMode.END)
        title.get_style_context().add_class("ag-title")
        col.pack_start(title, False, False, 0)

        # Latest response / status preview
        preview_txt = self._thread_preview(thread)
        if preview_txt:
            prev = Gtk.Label(label=preview_txt)
            prev.set_xalign(0)
            prev.set_line_wrap(True)
            prev.set_line_wrap_mode(Pango.WrapMode.WORD_CHAR)
            prev.set_lines(2)
            prev.set_ellipsize(Pango.EllipsizeMode.END)
            prev.get_style_context().add_class("ag-preview")
            col.pack_start(prev, False, False, 0)

        body.pack_start(col, True, True, 0)

        # Right-side quick buttons
        acts = Gtk.Box(orientation=Gtk.Orientation.HORIZONTAL, spacing=6)
        acts.set_valign(Gtk.Align.CENTER)
        if status == "working":
            stop_b = Gtk.Button(label="■")
            stop_b.set_tooltip_text("Stop agent")
            stop_b.get_style_context().add_class("ag-act")
            stop_b.get_style_context().add_class("ag-act-stop")
            stop_b.connect("clicked", lambda _b, t_id=tid: self._on_stop(t_id))
            acts.pack_end(stop_b, False, False, 0)
        else:
            settle_b = Gtk.Button(label="✓")
            settle_b.set_tooltip_text("Settle thread (or swipe left)")
            settle_b.get_style_context().add_class("ag-act")
            settle_b.get_style_context().add_class("ag-act-settle")
            settle_b.connect("clicked", lambda _b, t_id=tid: self._on_settle(t_id))
            acts.pack_end(settle_b, False, False, 0)

            attach_b = Gtk.Button(label="󰆍")
            attach_b.set_tooltip_text("Attach in terminal")
            attach_b.get_style_context().add_class("ag-act")
            attach_b.get_style_context().add_class("ag-act-attach")
            attach_b.connect("clicked", lambda _b, tr=thread: self._on_attach(tr))
            acts.pack_end(attach_b, False, False, 0)

        body.pack_end(acts, False, False, 0)
        card.pack_start(body, True, True, 0)
        outer.add(card)

        self._attach_card_gestures(outer, card, thread, settled=False)
        return outer

    def _build_settled_row(self, thread):
        tid = thread["id"]
        agent = thread.get("agent", "agy")

        outer = Gtk.EventBox()
        outer.set_visible_window(False)

        row = Gtk.Box(orientation=Gtk.Orientation.HORIZONTAL, spacing=0)
        row.get_style_context().add_class("ag-settled-row")

        stripe = Gtk.Box()
        stripe.set_size_request(4, -1)
        stripe.get_style_context().add_class("ag-stripe-settled")
        row.pack_start(stripe, False, False, 0)

        inner = Gtk.Box(orientation=Gtk.Orientation.HORIZONTAL, spacing=8)
        inner.set_margin_start(10)
        inner.set_margin_end(10)
        inner.set_margin_top(6)
        inner.set_margin_bottom(6)

        ag_lbl = Gtk.Label(label=agent)
        ag_lbl.get_style_context().add_class(f"ag-badge-{agent}")
        inner.pack_start(ag_lbl, False, False, 0)

        desc = Gtk.Label(label=thread.get("title", "Untitled"))
        desc.set_xalign(0)
        desc.set_ellipsize(Pango.EllipsizeMode.END)
        desc.get_style_context().add_class("ag-settled-desc")
        inner.pack_start(desc, True, True, 0)

        age_txt = agent_store.format_age(thread.get("settled_at") or thread.get("updated_at"))
        age = Gtk.Label(label=age_txt)
        age.get_style_context().add_class("ag-age")
        inner.pack_end(age, False, False, 0)

        row.pack_start(inner, True, True, 0)
        outer.add(row)

        self._attach_card_gestures(outer, row, thread, settled=True)
        return outer

    def _thread_preview(self, thread):
        msgs = thread.get("messages") or []
        if thread.get("status") == "working":
            for m in reversed(msgs):
                if m.get("role") == "user":
                    return agent_store.make_short_desc(m.get("text", ""), 140)
            return "Working…"
        for m in reversed(msgs):
            if m.get("role") in ("assistant", "error"):
                return agent_store.make_short_desc(m.get("text", ""), 150)
        return ""

    def _attach_card_gestures(self, outer, card, thread, settled=False):
        tid = thread["id"]
        status = thread.get("status")
        drag = Gtk.GestureDrag.new(outer)
        outer._drag = drag

        def hint(dx, dy):
            ok = abs(dy) < SWIPE_DY
            if not settled and status in ("unread", "error"):
                _set_class(card, "hint-done", ok and dx <= -HINT_DX)
            elif settled:
                _set_class(card, "hint-back", ok and dx >= HINT_DX)

        def on_upd(_g, dx, dy):
            hint(dx, dy)

        def on_end(_g, dx, dy):
            hint(0, 0)
            if abs(dx) <= TAP_SLOP and abs(dy) <= TAP_SLOP:
                self.open_thread(tid)
                return
            if abs(dx) > SWIPE_DX and abs(dy) < SWIPE_DY:
                if not settled and dx < 0 and status in ("unread", "error"):
                    self._on_settle(tid)
                elif settled and dx > 0:
                    agent_store.unsettle_thread(tid)
                    self.reload(force=True)

        drag.connect("drag-update", on_upd)
        drag.connect("drag-end", on_end)

    # ---------------------------------------------------------------- thread detail view

    def open_thread(self, tid):
        # If switching directly from another viewed thread, finalize previous first
        if self._viewing_tid and self._viewing_tid != tid:
            self.finalize_viewed_thread()
        self._viewing_tid = tid
        self._viewing_took_action = False
        self._rebuild_thread_view(tid)
        self.stack.set_visible_child_name("thread")

    def _rebuild_thread_view(self, tid):
        thread = None
        for t in self.threads:
            if t.get("id") == tid:
                thread = t
                break
        if thread is None:
            thread = agent_store.get_thread(tid)
        if thread is None:
            self._viewing_tid = None
            self.stack.set_visible_child_name("list")
            self._rebuild_list_view()
            return

        # Preserve any in-progress reply text across live updates
        draft = ""
        had_focus = False
        if self._thread_reply_entry is not None:
            try:
                draft = self._thread_reply_entry.get_text()
                had_focus = self._thread_reply_entry.has_focus()
            except Exception:
                pass

        for ch in self.thread_page.get_children():
            ch.destroy()
        self._thread_reply_entry = None
        self._thread_send_btn = None

        status = thread.get("status", "unread")
        agent = thread.get("agent", "agy")

        # Header
        hdr = Gtk.Box(orientation=Gtk.Orientation.HORIZONTAL, spacing=8)
        hdr.get_style_context().add_class("ag-thread-hdr")

        back_b = Gtk.Button(label="←")
        back_b.set_tooltip_text("Back to agents")
        back_b.get_style_context().add_class("ag-act")
        back_b.connect("clicked", lambda *_: self.show_list())
        hdr.pack_start(back_b, False, False, 0)

        ag_lbl = Gtk.Label(label=agent)
        ag_lbl.get_style_context().add_class(f"ag-badge-{agent}")
        hdr.pack_start(ag_lbl, False, False, 0)

        title_lbl = Gtk.Label(label=thread.get("title", "Thread"))
        title_lbl.set_xalign(0)
        title_lbl.set_ellipsize(Pango.EllipsizeMode.END)
        title_lbl.get_style_context().add_class("ag-title")
        hdr.pack_start(title_lbl, True, True, 0)

        if status == "working":
            started = float(thread.get("turn_started_at") or thread.get("updated_at") or time.time())
            sec = max(0, int(time.time() - started))
            st_lbl = Gtk.Label(label=f"Working · {sec}s")
            st_lbl.get_style_context().add_class("ag-status-working")
            self._working_labels.append((st_lbl, started, "Working · "))
            hdr.pack_start(st_lbl, False, False, 0)

            stop_b = Gtk.Button(label="■ Stop")
            stop_b.get_style_context().add_class("ag-act")
            stop_b.get_style_context().add_class("ag-act-stop")
            stop_b.connect("clicked", lambda *_: self._on_stop(tid))
            hdr.pack_end(stop_b, False, False, 0)
        else:
            st_map = {
                "unread": ("New", "ag-status-unread"),
                "error": ("Error", "ag-status-error"),
                "settled": ("Settled", "ag-status-settled"),
            }
            st_txt, st_cls = st_map.get(status, ("Settled", "ag-status-settled"))
            st_lbl = Gtk.Label(label=st_txt)
            st_lbl.get_style_context().add_class(st_cls)
            hdr.pack_start(st_lbl, False, False, 0)

            attach_b = Gtk.Button(label="󰆍 Attach")
            attach_b.set_tooltip_text("Attach interactively in terminal")
            attach_b.get_style_context().add_class("ag-act")
            attach_b.get_style_context().add_class("ag-act-attach")
            attach_b.connect("clicked", lambda _b, tr=thread: self._on_attach(tr))
            hdr.pack_end(attach_b, False, False, 0)

            if status in ("unread", "error"):
                settle_b = Gtk.Button(label="✓")
                settle_b.set_tooltip_text("Settle & return")
                settle_b.get_style_context().add_class("ag-act")
                settle_b.get_style_context().add_class("ag-act-settle")
                settle_b.connect("clicked", lambda *_: self._on_settle_and_back(tid))
                hdr.pack_end(settle_b, False, False, 0)

        self.thread_page.pack_start(hdr, False, False, 0)

        # Scrollable messages
        msg_scroll = Gtk.ScrolledWindow()
        msg_scroll.set_policy(Gtk.PolicyType.NEVER, Gtk.PolicyType.AUTOMATIC)
        msg_scroll.set_overlay_scrolling(True)
        msg_scroll.set_kinetic_scrolling(True)
        msg_scroll.set_vexpand(True)

        msg_box = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=8)
        for m in thread.get("messages") or []:
            msg_box.pack_start(self._build_msg_card(m, agent), False, False, 0)

        if status == "working":
            wcard = Gtk.Box(orientation=Gtk.Orientation.HORIZONTAL, spacing=10)
            wcard.get_style_context().add_class("ag-msg-working")
            started = float(thread.get("turn_started_at") or thread.get("updated_at") or time.time())
            sec = max(0, int(time.time() - started))
            wlbl = Gtk.Label(label=f"󰔟  {agent} is working in background… {sec}s")
            wlbl.set_xalign(0)
            wlbl.get_style_context().add_class("ag-msg-body")
            self._working_labels.append((wlbl, started, f"󰔟  {agent} is working in background… "))
            wcard.pack_start(wlbl, True, True, 0)
            msg_box.pack_start(wcard, False, False, 0)

        msg_scroll.add(msg_box)
        self.thread_page.pack_start(msg_scroll, True, True, 0)

        # Reply bar
        reply_row = Gtk.Box(orientation=Gtk.Orientation.HORIZONTAL, spacing=8)
        entry = Gtk.Entry()
        entry.get_style_context().add_class("ag-input")
        entry.set_hexpand(True)
        entry.add_events(Gdk.EventMask.BUTTON_PRESS_MASK | Gdk.EventMask.TOUCH_MASK)
        if status == "working":
            entry.set_placeholder_text("Wait for agent to finish before replying...")
            entry.set_sensitive(False)
        else:
            entry.set_placeholder_text(f"Reply to {agent} thread...")
            if draft:
                entry.set_text(draft)
                entry.set_position(-1)
        entry.connect("activate", lambda *_: self._on_submit_reply(tid))
        entry.connect("button-press-event", self._on_input_tap)
        entry.connect("touch-event", self._on_input_touch)
        self._thread_reply_entry = entry
        reply_row.pack_start(entry, True, True, 0)

        send_b = Gtk.Button(label="󰒊 Send")
        send_b.get_style_context().add_class("ag-send")
        send_b.set_sensitive(status != "working")
        send_b.connect("clicked", lambda *_: self._on_submit_reply(tid))
        self._thread_send_btn = send_b
        reply_row.pack_end(send_b, False, False, 0)

        self.thread_page.pack_start(reply_row, False, False, 0)
        self.thread_page.show_all()

        if had_focus and status != "working":
            entry.grab_focus()

        # Auto-scroll to latest message
        def _scroll_bottom():
            adj = msg_scroll.get_vadjustment()
            if adj:
                adj.set_value(max(0, adj.get_upper() - adj.get_page_size()))
            return False

        GLib.idle_add(_scroll_bottom)

    def _build_msg_card(self, msg, agent):
        role = msg.get("role", "assistant")
        card = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=4)
        if role == "user":
            card.get_style_context().add_class("ag-msg-user")
            who = "You"
            role_cls = "ag-msg-role-user"
        elif role == "error":
            card.get_style_context().add_class("ag-msg-error")
            who = f"{agent} · Error"
            role_cls = "ag-msg-role-err"
        else:
            card.get_style_context().add_class("ag-msg-assistant")
            who = agent
            role_cls = "ag-msg-role"

        meta = Gtk.Box(orientation=Gtk.Orientation.HORIZONTAL, spacing=6)
        rlbl = Gtk.Label(label=who)
        rlbl.set_xalign(0)
        rlbl.get_style_context().add_class(role_cls)
        meta.pack_start(rlbl, False, False, 0)

        dur = msg.get("duration_s")
        age_txt = agent_store.format_age(msg.get("ts"))
        if dur:
            age_txt = f"{dur}s · {age_txt}" if age_txt else f"{dur}s"
        albl = Gtk.Label(label=age_txt)
        albl.get_style_context().add_class("ag-age")
        meta.pack_end(albl, False, False, 0)
        card.pack_start(meta, False, False, 0)

        body = Gtk.Label(label=(msg.get("text") or "").strip())
        body.set_xalign(0)
        body.set_line_wrap(True)
        body.set_line_wrap_mode(Pango.WrapMode.WORD_CHAR)
        body.set_selectable(True)
        body.get_style_context().add_class("ag-msg-body")
        card.pack_start(body, False, False, 0)
        return card

    # ---------------------------------------------------------------- actions

    def _on_submit_reply(self, tid):
        if self._thread_reply_entry is None:
            return
        text = self._thread_reply_entry.get_text().strip()
        if not text:
            return
        self._viewing_took_action = True
        self._thread_reply_entry.set_text("")
        agent_store.send_followup(tid, text)
        _fire_kbd("hide")
        if self.on_request_resize:
            GLib.timeout_add(160, self.on_request_resize)
        self.reload(force=True)

    def _on_settle(self, tid):
        agent_store.settle_thread(tid)
        self.reload(force=True)

    def _on_settle_and_back(self, tid):
        self._viewing_took_action = True
        agent_store.settle_thread(tid)
        self.show_list()

    def _on_stop(self, tid):
        self._viewing_took_action = True
        agent_store.stop_thread(tid)
        self.reload(force=True)

    def _on_attach(self, thread):
        self._viewing_took_action = True
        agent_store.attach_in_terminal(thread)
        _fire_kbd("hide")
        if self.on_close_launcher:
            self.on_close_launcher()
