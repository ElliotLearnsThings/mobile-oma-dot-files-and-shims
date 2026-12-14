#!/usr/bin/env python3
"""A file explorer's backend for owl widgets: see README.md next to this file.

  owl-fs.py ls <dir> [ext,ext,...]   the folder as JSON: {dir, parent, label, entries:[{n, p, d, s, m}]}
                                     folders first, then files matching the extensions (all without them)
  owl-fs.py roots                    the places worth starting from, that exist: {roots:[{n, p}]}, with the
                                     phone folders shared with the launcher as phone:<folder>
  owl-fs.py get phone:<f/path> --out f   copy a shared phone file into Linux; writes {paths} to f like pick
                                     (Linux sees only the files it saved itself in /sdcard: what other apps
                                     saved is reached through shared folders, or pick)
  owl-fs.py pick [dir] [--out f]    Android's file picker (omalauncher pick); copies the files picked into
                                     dir (~/Downloads) and prints {paths:[...]}, or writes it to f (for a widget:
                                     run it in the background and watch f with a file() source, since run()
                                     stops after 30 s and picking can take longer)
Only the Python standard library is used.
"""
import json, os, subprocess, sys, time

HOME = os.path.expanduser("~")
PLACES = [("home", HOME), ("downloads", os.path.join(HOME, "Downloads")), ("documents", "/sdcard/Documents"),
          ("phone dl", "/sdcard/Download"), ("work", os.path.join(HOME, "Work")), ("pictures", "/sdcard/Pictures")]


def out(obj):
    obj["t"] = round(time.time(), 3)
    print(json.dumps(obj, ensure_ascii=False, separators=(",", ":")))


def label(p):
    return p.replace(HOME, "~", 1) if p.startswith(HOME) else p


def phone_folders():
    try:
        r = subprocess.run(["omalauncher", "folders"], capture_output=True, text=True, timeout=10)
        return [f["name"] for f in json.loads(r.stdout or "[]")]
    except Exception:
        return []


def ls_phone(d, exts):
    """A phone folder shared with the launcher (settings › permissions), as phone:<folder>/<path>."""
    rel = d[len("phone:"):].strip("/")
    want = [e.lower().lstrip(".") for e in exts.split(",") if e.strip()] if exts else []
    parent = "phone:" + rel.rsplit("/", 1)[0] if "/" in rel else ""
    try:
        r = subprocess.run(["omalauncher", "ls", rel], capture_output=True, text=True, timeout=20)
        items = json.loads(r.stdout or "[]")
    except Exception as e:
        out({"dir": d, "parent": parent, "label": "📱 " + rel, "entries": [], "error": str(e)[:120]})
        return
    entries = []
    for it in items:
        n = it.get("name", "")
        if not n or n.startswith("."):
            continue
        isdir = bool(it.get("dir"))
        if not isdir and want and not any(n.lower().endswith("." + e) for e in want):
            continue
        entries.append({"n": n, "p": f"phone:{rel}/{n}", "d": isdir, "s": it.get("size", 0) or 0,
                        "m": int(it.get("modified", 0) or 0)})
    entries.sort(key=lambda e: (not e["d"], e["n"].lower()))
    out({"dir": d, "parent": parent, "label": "📱 " + rel, "entries": entries[:400]})


def out_paths(text):
    """The paths omalauncher pick/get printed: a JSON array (newer launchers) or one per line."""
    t = text.strip()
    if t.startswith("["):
        try:
            v = json.loads(t)
            return [x if isinstance(x, str) else x.get("path", "") for x in v if x]
        except (ValueError, AttributeError):
            pass
    return [l.strip() for l in t.splitlines() if l.strip()]


def fetch(src, dest_out):
    """Copy a phone:<folder>/<path> file into Linux, and write {paths} to dest_out, as pick does."""
    rel = src[len("phone:"):].strip("/")
    dest = os.path.join(HOME, ".cache/owl-fs/phone", os.path.dirname(rel))
    os.makedirs(dest, exist_ok=True)
    r = subprocess.run(["omalauncher", "get", rel, dest], capture_output=True, text=True, timeout=600)
    paths = out_paths(r.stdout) or [os.path.join(dest, os.path.basename(rel))]
    res = {"paths": [p for p in paths if os.path.exists(p)], "t": round(time.time(), 3)}
    if dest_out:
        os.makedirs(os.path.dirname(dest_out), exist_ok=True)
        with open(dest_out + ".tmp", "w") as f:
            json.dump(res, f)
        os.replace(dest_out + ".tmp", dest_out)
    else:
        out(res)


def ls(d, exts):
    if (d or "").startswith("phone:"):
        ls_phone(d, exts)
        return
    d = os.path.abspath(os.path.expanduser(d or HOME))
    if not os.path.isdir(d):
        d = HOME
    want = [e.lower().lstrip(".") for e in exts.split(",") if e.strip()] if exts else []
    entries = []
    try:
        names = os.listdir(d)
    except OSError as e:
        out({"dir": d, "parent": os.path.dirname(d), "label": label(d), "entries": [], "error": str(e)})
        return
    for n in names:
        if n.startswith("."):
            continue
        p = os.path.join(d, n)
        try:
            st = os.stat(p)
        except OSError:
            continue
        isdir = os.path.isdir(p)
        if not isdir and want and not any(n.lower().endswith("." + e) for e in want):
            continue
        entries.append({"n": n, "p": p, "d": isdir, "s": 0 if isdir else st.st_size, "m": int(st.st_mtime)})
    entries.sort(key=lambda e: (not e["d"], e["n"].lower()))
    out({"dir": d, "parent": os.path.dirname(d) if d != "/" else "", "label": label(d), "entries": entries[:400]})


def main():
    a = sys.argv[1:]
    cmd = a[0] if a else ""
    if cmd == "ls":
        ls(a[1] if len(a) > 1 else HOME, a[2] if len(a) > 2 else "")
    elif cmd == "roots":
        roots = [{"n": n, "p": p} for n, p in PLACES if os.path.isdir(p)]
        roots += [{"n": "📱 " + f, "p": "phone:" + f} for f in phone_folders()]
        out({"roots": roots})
    elif cmd == "get":
        i = a.index("--out") if "--out" in a else -1
        fetch(a[1], os.path.expanduser(a[i + 1]) if i > 0 else "")
    elif cmd == "pick":
        dest_out = ""
        if "--out" in a:
            i = a.index("--out"); dest_out = os.path.expanduser(a[i + 1]); del a[i:i + 2]
        dest = os.path.expanduser(a[1]) if len(a) > 1 else os.path.join(HOME, "Downloads")
        r = subprocess.run(["omalauncher", "pick", dest], capture_output=True, text=True, timeout=900)
        res = {"paths": out_paths(r.stdout), "t": round(time.time(), 3)}
        if dest_out:
            os.makedirs(os.path.dirname(dest_out), exist_ok=True)
            with open(dest_out + ".tmp", "w") as f:
                json.dump(res, f)
            os.replace(dest_out + ".tmp", dest_out)
        else:
            out(res)
    else:
        print(__doc__)
        sys.exit(2)


if __name__ == "__main__":
    main()
