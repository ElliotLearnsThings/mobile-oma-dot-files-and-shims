#!/usr/bin/env python3
"""Browsing history of the workspace page's web tab, for other widgets to read.

  web-history.py add '<json entry>'   add or update one visit (same url and time → updated, e.g. with its title)
  web-history.py list [n]             print the last n visits (default 50), newest first

File: ~/.local/share/workspace/web-history.json, a JSON list of
  {"url", "title", "host", "t" (Unix seconds), "pane" ("pin"|"tab"), "ws" (workspace)}
oldest first, capped at 5000 visits.
"""
import json, os, sys, tempfile, time
from urllib.parse import urlparse

PATH = os.path.expanduser("~/.local/share/workspace/web-history.json")
CAP = 5000

def load():
    try:
        with open(PATH) as f:
            d = json.load(f)
            return d if isinstance(d, list) else []
    except (OSError, ValueError):
        return []

def save(items):
    os.makedirs(os.path.dirname(PATH), exist_ok=True)
    fd, tmp = tempfile.mkstemp(dir=os.path.dirname(PATH), prefix=".hist")
    with os.fdopen(fd, "w") as f:
        json.dump(items[-CAP:], f, ensure_ascii=False, indent=0)
    os.replace(tmp, PATH)

def add(raw):
    try:
        e = json.loads(raw)
    except ValueError:
        return
    url = str(e.get("url") or "")
    if not url.startswith("https://") and not url.startswith("http://"):
        return
    entry = {
        "url": url,
        "title": str(e.get("title") or ""),
        "host": urlparse(url).hostname or "",
        "t": int(e.get("t") or time.time()),
        "pane": e.get("pane") or "tab",
        "ws": str(e.get("ws") or ""),
    }
    items = load()
    # the same visit again (a re-run, or its title arriving): update it in place
    for i in range(len(items) - 1, max(-1, len(items) - 30), -1):
        it = items[i]
        if it.get("url") == url and abs(int(it.get("t", 0)) - entry["t"]) < 120:
            if entry["title"] or not it.get("title"):
                items[i] = {**it, **{k: v for k, v in entry.items() if v != ""}}
                save(items)
            return
    items.append(entry)
    save(items)

if __name__ == "__main__":
    cmd = sys.argv[1] if len(sys.argv) > 1 else "list"
    if cmd == "add" and len(sys.argv) > 2:
        add(sys.argv[2])
        print("ok")
    elif cmd == "list":
        n = int(sys.argv[2]) if len(sys.argv) > 2 else 50
        print(json.dumps(list(reversed(load()[-n:])), ensure_ascii=False, indent=1))
    else:
        print(__doc__)
