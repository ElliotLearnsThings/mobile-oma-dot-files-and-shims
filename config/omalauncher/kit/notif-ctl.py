#!/usr/bin/env python3
"""Lightweight CLI bridge between omalauncher OWL widgets and mango's notif_store."""
import json
import os
import sys

sys.path.insert(0, "/opt/omamango/ui")
import notif_store  # noqa: E402


def _fmt_rec(rec, is_cur, is_handled):
    return {
        "id": rec.get("id", ""),
        "t": rec.get("t", 0),
        "app": rec.get("app") or rec.get("app_id") or "Linux",
        "app_id": rec.get("app_id") or rec.get("app") or "",
        "title": rec.get("title") or "",
        "text": rec.get("text") or "",
        "current": bool(is_cur),
        "handled": bool(is_handled),
    }


def cmd_dump():
    records = notif_store.load_all()
    handled = notif_store.get_handled()
    current = notif_store.get_current()

    open_raw = [r for r in records if r.get("id") not in handled]
    open_raw.sort(key=lambda r: 0 if r.get("id") in current else 1)
    cur_raw = [r for r in open_raw if r.get("id") in current]
    hand_raw = [r for r in records if r.get("id") in handled]

    out = {
        "counts": {
            "open": len(open_raw),
            "current": len(cur_raw),
            "handled": len(hand_raw),
        },
        "open": [_fmt_rec(r, r.get("id") in current, False) for r in open_raw[:40]],
        "current": [_fmt_rec(r, True, False) for r in cur_raw[:25]],
        "handled": [_fmt_rec(r, False, True) for r in hand_raw[:30]],
    }
    sys.stdout.write(json.dumps(out, ensure_ascii=False))


def main():
    if len(sys.argv) < 2:
        cmd_dump()
        return

    cmd = sys.argv[1]
    if cmd == "dump":
        cmd_dump()
    elif cmd == "handle" and len(sys.argv) >= 3:
        notif_store.set_handled(sys.argv[2], True)
    elif cmd == "unhandle" and len(sys.argv) >= 3:
        notif_store.set_handled(sys.argv[2], False)
    elif cmd == "current" and len(sys.argv) >= 3:
        notif_store.set_current(sys.argv[2], True)
    elif cmd == "uncurrent" and len(sys.argv) >= 3:
        notif_store.set_current(sys.argv[2], False)
    elif cmd == "handle-all":
        records = notif_store.load_all()
        handled = notif_store.get_handled()
        current = notif_store.get_current()
        for r in records:
            rid = r.get("id")
            if rid and rid not in handled and rid not in current:
                notif_store.set_handled(rid, True)
    else:
        sys.stderr.write(f"unknown command: {cmd}\n")
        sys.exit(2)


if __name__ == "__main__":
    main()
