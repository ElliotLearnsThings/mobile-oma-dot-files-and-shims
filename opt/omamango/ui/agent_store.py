"""Persistent thread store & detached launcher for agy and claude background agents.

Thread lifecycle:
  - working: detached agent-worker is actively running a turn
  - unread:  agent finished and produced a new response (remains visible in active list)
  - error:   turn failed or was stopped (remains visible until viewed/settled)
  - settled: acknowledged/settled (via swipe-left, Settle button, or viewing with no action);
             capped to the 20 most recent settled threads.
"""
import contextlib
import fcntl
import json
import os
import re
import shlex
import shutil
import signal
import subprocess
import sys
import time
import uuid

HOME = os.path.expanduser("~")
DATA_DIR = os.path.join(HOME, ".local", "share", "omamango-agents")
LOG_DIR = os.path.join(DATA_DIR, "logs")
IMAGES_DIR = os.path.join(DATA_DIR, "images")
STAGED_DIR = os.path.join(IMAGES_DIR, "_staged")
STORE_FILE = os.path.join(DATA_DIR, "threads.json")
STAGED_FILE = os.path.join(DATA_DIR, "staged.json")
LOCK_FILE = os.path.join(DATA_DIR, "threads.lock")
WORKER_BIN = os.path.join(os.path.dirname(os.path.realpath(__file__)), "agent-worker")

IMAGE_EXTS = (".png", ".jpg", ".jpeg", ".webp", ".gif", ".bmp")
MIME_TO_EXT = {
    "image/png": ".png",
    "image/jpeg": ".jpg",
    "image/jpg": ".jpg",
    "image/webp": ".webp",
    "image/gif": ".gif",
    "image/bmp": ".bmp",
}
MAX_SETTLED = 20
VALID_AGENTS = ("agy", "claude")
VALID_PUSH_STATES = ("unknown", "unpushed", "pushed", "clean")
PUSH_DONE_STATES = ("pushed", "clean")
_PUSH_STATE_ALIASES = {
    "pushed": "pushed",
    "done": "pushed",
    "yes": "pushed",
    "true": "pushed",
    "clean": "clean",
    "none": "clean",
    "no_changes": "clean",
    "no-changes": "clean",
    "unchanged": "clean",
    "unpushed": "unpushed",
    "dirty": "unpushed",
    "pending": "unpushed",
    "not_pushed": "unpushed",
    "not-pushed": "unpushed",
    "no": "unpushed",
    "false": "unpushed",
    "unknown": "unknown",
    "unset": "unknown",
}
DEFAULT_CWDS = {
    "agy": HOME,
    "claude": os.path.join(HOME, "claude") if os.path.isdir(os.path.join(HOME, "claude")) else HOME,
}


def _ensure_dirs():
    os.makedirs(LOG_DIR, exist_ok=True)
    os.makedirs(IMAGES_DIR, exist_ok=True)
    os.makedirs(STAGED_DIR, exist_ok=True)


def normalize_image_path(path):
    if not path or not isinstance(path, str):
        return None
    p = path.strip().strip("\"'<>")
    if p.startswith("file://"):
        import urllib.parse
        p = urllib.parse.unquote(urllib.parse.urlparse(p).path)
    p = os.path.expanduser(p)
    if not os.path.isabs(p):
        return None
    if os.path.isfile(p) and os.path.splitext(p)[1].lower() in IMAGE_EXTS:
        return os.path.realpath(p)
    return None


def is_image_path(path):
    return normalize_image_path(path) is not None


def _safe_filename(name):
    base = os.path.basename(name or "image.png")
    stem, ext = os.path.splitext(base)
    ext = ext.lower() if ext.lower() in IMAGE_EXTS else ".png"
    stem = re.sub(r"[^A-Za-z0-9._-]+", "_", stem).strip("._-") or "img"
    return f"{stem[:48]}{ext}"


def save_thread_images(tid, image_paths, move_if_staged=True):
    """Persist valid image files inside IMAGES_DIR/<tid>/ and return their paths."""
    if not image_paths:
        return []
    _ensure_dirs()
    dest_dir = os.path.join(IMAGES_DIR, tid)
    saved = []
    seen = set()
    staged_real = os.path.realpath(STAGED_DIR)
    dest_real = None
    ts_ms = int(time.time() * 1000)

    for idx, raw in enumerate(image_paths):
        src = normalize_image_path(raw)
        if not src or src in seen:
            continue
        seen.add(src)
        os.makedirs(dest_dir, exist_ok=True)
        if dest_real is None:
            dest_real = os.path.realpath(dest_dir)
        if src.startswith(dest_real + os.sep):
            saved.append(src)
            continue
        dst = os.path.join(dest_dir, f"{ts_ms}_{idx}_{_safe_filename(src)}")
        try:
            if move_if_staged and src.startswith(staged_real + os.sep):
                shutil.move(src, dst)
            else:
                shutil.copy2(src, dst)
            saved.append(dst)
        except OSError:
            pass
    return saved


def persist_reply_images(tid, image_paths):
    """Keep assistant-referenced images accessible (copy volatile /tmp ones into thread dir)."""
    if not image_paths:
        return []
    _ensure_dirs()
    dest_dir = os.path.join(IMAGES_DIR, tid)
    out = []
    seen = set()
    ts_ms = int(time.time() * 1000)
    for idx, raw in enumerate(image_paths):
        src = normalize_image_path(raw)
        if not src or src in seen:
            continue
        seen.add(src)
        if src.startswith("/tmp/") or src.startswith("/run/"):
            os.makedirs(dest_dir, exist_ok=True)
            dst = os.path.join(dest_dir, f"out_{ts_ms}_{idx}_{_safe_filename(src)}")
            try:
                shutil.copy2(src, dst)
                out.append(dst)
                continue
            except OSError:
                pass
        out.append(src)
    return out


def extract_images_from_text(text, cwd=None, max_images=6):
    """Extract existing local image paths referenced in an assistant response."""
    if not text:
        return []
    candidates = []
    # 1. Markdown links/images: ![alt](target) or [label](target)
    for m in re.finditer(r"!?\[[^\]]*\]\(([^)\s]+)\)", text):
        candidates.append(m.group(1))
    # 2. file:// URIs
    for m in re.finditer(r"file://[^\s)\"'`<>]+", text):
        candidates.append(m.group(0))
    # 3. Bare absolute or ~/ paths ending in an image extension
    for m in re.finditer(
        r"(?:(?<=[\s(\"'`:=])|^)((?:/|~/)[A-Za-z0-9._/~+-]+\.(?:png|jpe?g|webp|gif|bmp))(?=$|[\s)\"'`,;:])",
        text,
        flags=re.IGNORECASE,
    ):
        candidates.append(m.group(1))

    out = []
    seen = set()
    for raw in candidates:
        p = raw.strip().strip("\"'<>")
        if p.startswith("file://"):
            norm = normalize_image_path(p)
        elif p.startswith("/") or p.startswith("~/"):
            norm = normalize_image_path(p)
        elif cwd and not re.match(r"^[a-zA-Z]+://", p):
            norm = normalize_image_path(os.path.join(cwd, p))
        else:
            norm = None
        if norm and norm not in seen:
            seen.add(norm)
            out.append(norm)
            if len(out) >= max_images:
                break
    return out


def grab_clipboard_image():
    """Copy an image from Wayland clipboard or Android /tmp/clipboard into STAGED_DIR."""
    _ensure_dirs()
    env = _worker_env()
    ts = int(time.time() * 1000)
    tag = uuid.uuid4().hex[:6]

    # 1. Wayland image MIME data via wl-paste
    wl_paste = shutil.which("wl-paste", path=env.get("PATH"))
    if wl_paste:
        try:
            r = subprocess.run(
                [wl_paste, "--list-types"],
                stdout=subprocess.PIPE,
                stderr=subprocess.DEVNULL,
                text=True,
                timeout=1.5,
                env=env,
            )
            if r.returncode == 0:
                types = [ln.strip() for ln in r.stdout.splitlines() if ln.strip()]
                for mime in ("image/png", "image/jpeg", "image/webp", "image/gif", "image/bmp"):
                    if mime in types:
                        data = subprocess.run(
                            [wl_paste, "--type", mime],
                            stdout=subprocess.PIPE,
                            stderr=subprocess.DEVNULL,
                            timeout=3.0,
                            env=env,
                        )
                        if data.returncode == 0 and data.stdout:
                            dst = os.path.join(STAGED_DIR, f"clip_{ts}_{tag}{MIME_TO_EXT[mime]}")
                            with open(dst, "wb") as f:
                                f.write(data.stdout)
                            return dst
                # 2. Wayland clipboard containing a local image path or file:// URI
                for mime in ("text/uri-list", "text/plain;charset=utf-8", "text/plain"):
                    if mime in types:
                        tr = subprocess.run(
                            [wl_paste, "--no-newline", "--type", mime],
                            stdout=subprocess.PIPE,
                            stderr=subprocess.DEVNULL,
                            text=True,
                            timeout=1.5,
                            env=env,
                        )
                        if tr.returncode == 0 and tr.stdout:
                            for line in tr.stdout.splitlines():
                                p = normalize_image_path(line)
                                if p:
                                    dst = os.path.join(STAGED_DIR, f"clip_{ts}_{tag}_{_safe_filename(p)}")
                                    shutil.copy2(p, dst)
                                    return dst
                            break
        except Exception:
            pass

    # 3. Android launcher clipboard images (/tmp/clipboard/*.png|jpg|jpeg|webp|gif)
    try:
        cands = []
        if os.path.isdir("/tmp/clipboard"):
            for fn in os.listdir("/tmp/clipboard"):
                fp = os.path.join("/tmp/clipboard", fn)
                if os.path.isfile(fp) and os.path.splitext(fn)[1].lower() in IMAGE_EXTS:
                    cands.append((os.path.getmtime(fp), fp))
        if cands:
            cands.sort()
            src = cands[-1][1]
            dst = os.path.join(STAGED_DIR, f"clip_{ts}_{tag}_{_safe_filename(src)}")
            shutil.copy2(src, dst)
            return dst
    except OSError:
        pass
    return None


def pick_phone_images():
    """Open Android's file picker via `omalauncher pick` and return picked image paths in STAGED_DIR."""
    _ensure_dirs()
    env = _worker_env()
    oma = shutil.which("omalauncher", path=env.get("PATH"))
    if not oma:
        return []
    try:
        r = subprocess.run(
            [oma, "pick", STAGED_DIR],
            stdout=subprocess.PIPE,
            stderr=subprocess.DEVNULL,
            text=True,
            timeout=180,
            env=env,
        )
        if r.returncode != 0:
            return []
        picked = []
        for line in r.stdout.splitlines():
            p = normalize_image_path(line)
            if p:
                picked.append(p)
        return picked
    except Exception:
        return []


def ensure_png_icon(img_path, max_px=512):
    """Return a PNG path suitable for `omalauncher notify --icon` (converts/scales if needed)."""
    src = normalize_image_path(img_path)
    if not src:
        return None
    try:
        if src.lower().endswith(".png") and os.path.getsize(src) <= 2 * 1024 * 1024:
            return src
    except OSError:
        return None
    try:
        import gi
        gi.require_version("GdkPixbuf", "2.0")
        from gi.repository import GdkPixbuf
        cache_dir = os.path.join(HOME, ".cache", "omamango", "notif-icons")
        os.makedirs(cache_dir, exist_ok=True)
        out = os.path.join(cache_dir, f"agent_{uuid.uuid4().hex[:10]}.png")
        pb = GdkPixbuf.Pixbuf.new_from_file_at_scale(src, max_px, max_px, True)
        pb.savev(out, "png", [], [])
        return out
    except Exception:
        return src if src.lower().endswith(".png") else None


def _read_staged_raw():
    try:
        with open(STAGED_FILE, "r", encoding="utf-8") as f:
            data = json.load(f)
        if isinstance(data, dict):
            return {k: [p for p in v if normalize_image_path(p)] for k, v in data.items() if isinstance(v, list)}
    except Exception:
        pass
    return {}


def _write_staged_raw(data):
    _ensure_dirs()
    tmp = f"{STAGED_FILE}.{os.getpid()}.tmp"
    with open(tmp, "w", encoding="utf-8") as f:
        json.dump(data, f, ensure_ascii=False, indent=2)
    os.replace(tmp, STAGED_FILE)


def load_staged():
    with _store_lock(exclusive=False):
        return _read_staged_raw()


def stage_add(slot, paths):
    """Stage one or more local image paths under `slot` (e.g. tile, screen, reply)."""
    _ensure_dirs()
    staged_real = os.path.realpath(STAGED_DIR)
    ts = int(time.time() * 1000)
    added = []
    for idx, raw in enumerate(paths or []):
        src = normalize_image_path(raw)
        if not src:
            continue
        if src.startswith(staged_real + os.sep):
            added.append(src)
        else:
            dst = os.path.join(STAGED_DIR, f"st_{ts}_{idx}_{_safe_filename(src)}")
            try:
                shutil.copy2(src, dst)
                added.append(dst)
            except OSError:
                pass
    if not added:
        return []
    with _store_lock(exclusive=True):
        data = _read_staged_raw()
        cur = data.get(slot, [])
        for p in added:
            if p not in cur:
                cur.append(p)
        data[slot] = cur[-8:]
        _write_staged_raw(data)
        return list(data[slot])


def stage_remove(slot, index):
    staged_real = os.path.realpath(STAGED_DIR)
    with _store_lock(exclusive=True):
        data = _read_staged_raw()
        cur = data.get(slot, [])
        if 0 <= index < len(cur):
            removed = cur.pop(index)
            if removed and os.path.realpath(removed).startswith(staged_real + os.sep):
                try:
                    os.unlink(removed)
                except OSError:
                    pass
        data[slot] = cur
        _write_staged_raw(data)
        return list(cur)


def stage_clear(slot):
    staged_real = os.path.realpath(STAGED_DIR)
    with _store_lock(exclusive=True):
        data = _read_staged_raw()
        for p in data.pop(slot, []):
            if p and os.path.realpath(p).startswith(staged_real + os.sep):
                try:
                    os.unlink(p)
                except OSError:
                    pass
        _write_staged_raw(data)


def stage_pop(slot):
    with _store_lock(exclusive=True):
        data = _read_staged_raw()
        items = list(data.pop(slot, []))
        _write_staged_raw(data)
        return [p for p in items if normalize_image_path(p)]


@contextlib.contextmanager
def _store_lock(exclusive=True):
    _ensure_dirs()
    fd = os.open(LOCK_FILE, os.O_CREAT | os.O_RDWR, 0o600)
    try:
        fcntl.flock(fd, fcntl.LOCK_EX if exclusive else fcntl.LOCK_SH)
        yield
    finally:
        try:
            fcntl.flock(fd, fcntl.LOCK_UN)
        finally:
            os.close(fd)


def _read_raw():
    try:
        with open(STORE_FILE, "r", encoding="utf-8") as f:
            data = json.load(f)
        if isinstance(data, dict) and isinstance(data.get("threads"), list):
            if data.get("default_agent") not in VALID_AGENTS:
                data["default_agent"] = "agy"
            return data
    except Exception:
        pass
    return {"default_agent": "agy", "threads": []}


def _write_raw(data):
    _ensure_dirs()
    tmp = f"{STORE_FILE}.{os.getpid()}.tmp"
    with open(tmp, "w", encoding="utf-8") as f:
        json.dump(data, f, ensure_ascii=False, indent=2)
    os.replace(tmp, STORE_FILE)


def _prune_settled(threads):
    """Keep all non-settled threads plus at most MAX_SETTLED most recently settled threads."""
    active = []
    settled = []
    for t in threads:
        if t.get("status") == "settled":
            settled.append(t)
        else:
            active.append(t)
    settled.sort(key=lambda t: float(t.get("settled_at") or t.get("updated_at") or 0), reverse=True)
    keep_settled = settled[:MAX_SETTLED]
    dropped = settled[MAX_SETTLED:]
    for d in dropped:
        did = d.get("id", "")
        lp = os.path.join(LOG_DIR, f"{did}.log")
        try:
            if os.path.exists(lp):
                os.unlink(lp)
        except OSError:
            pass
        if did:
            shutil.rmtree(os.path.join(IMAGES_DIR, did), ignore_errors=True)
    return active + keep_settled


def _pid_is_worker(pid):
    if not pid:
        return False
    try:
        pid = int(pid)
        if pid <= 1:
            return False
        os.kill(pid, 0)
        with open(f"/proc/{pid}/cmdline", "rb") as f:
            cmd = f.read()
        return b"agent-worker" in cmd
    except Exception:
        return False


def _reconcile_in_place(data):
    changed = False
    now = time.time()
    for t in data.get("threads", []):
        if t.get("status") == "working":
            pid = t.get("pid")
            started = float(t.get("turn_started_at") or t.get("updated_at") or 0)
            # Give a newly spawned worker 3 seconds to write its PID before reconciling
            if pid and not _pid_is_worker(pid):
                t["status"] = "error"
                t["pid"] = None
                t["pending_action"] = None
                t["queued_messages"] = []
                t["updated_at"] = now
                t.setdefault("messages", []).append({
                    "role": "error",
                    "text": "Background agent process exited unexpectedly.",
                    "ts": now,
                })
                changed = True
            elif not pid and (now - started) > 6.0:
                t["status"] = "error"
                t["pending_action"] = None
                t["updated_at"] = now
                t.setdefault("messages", []).append({
                    "role": "error",
                    "text": "Background agent failed to start.",
                    "ts": now,
                })
                changed = True
    return changed


def snapshot_sig():
    try:
        st = os.stat(STORE_FILE)
        return (st.st_mtime_ns, st.st_size)
    except OSError:
        return (0, 0)


def make_short_desc(text, max_len=64):
    clean = re.sub(r"\s+", " ", (text or "").strip())
    if not clean:
        return "Untitled task"
    if len(clean) <= max_len:
        return clean
    return clean[: max_len - 1].rstrip() + "…"


def format_age(ts, now=None):
    if not ts:
        return ""
    now = now or time.time()
    sec = max(0, int(now - float(ts)))
    if sec < 60:
        return f"{sec}s"
    if sec < 3600:
        return f"{sec // 60}m"
    if sec < 86400:
        return f"{sec // 3600}h"
    return f"{sec // 86400}d"


def load_state(reconcile=True):
    with _store_lock(exclusive=reconcile):
        data = _read_raw()
        if reconcile and _reconcile_in_place(data):
            data["threads"] = _prune_settled(data["threads"])
            _write_raw(data)
        return data


def list_threads(reconcile=True):
    data = load_state(reconcile=reconcile)
    return data.get("threads", []), data.get("default_agent", "agy")


def get_thread(tid):
    data = load_state(reconcile=False)
    for t in data.get("threads", []):
        if t.get("id") == tid:
            return t
    return None


def set_default_agent(agent):
    if agent not in VALID_AGENTS:
        return
    with _store_lock(exclusive=True):
        data = _read_raw()
        data["default_agent"] = agent
        _write_raw(data)


def counts(threads=None):
    if threads is None:
        threads, _ = list_threads(reconcile=False)
    working = unread = error = settled = 0
    for t in threads:
        st = t.get("status")
        if st == "working":
            working += 1
        elif st == "unread":
            unread += 1
        elif st == "error":
            error += 1
        elif st == "settled":
            settled += 1
    return working, unread, error, settled


def active_and_settled(threads):
    """Split threads into (active_list, settled_list) sorted nicely for UI."""
    order = {"working": 0, "unread": 1, "error": 2}
    active = [t for t in threads if t.get("status") != "settled"]
    settled = [t for t in threads if t.get("status") == "settled"]
    active.sort(key=lambda t: (order.get(t.get("status"), 3), -float(t.get("updated_at") or 0)))
    settled.sort(key=lambda t: -float(t.get("settled_at") or t.get("updated_at") or 0))
    return active, settled[:MAX_SETTLED]


def _worker_env(tid=None):
    env = os.environ.copy()
    extra = [
        "/root/.local/share/mise/shims",
        "/root/.local/bin",
        "/opt/omamango/bin",
        "/opt/omamango",
        "/usr/local/bin",
        "/usr/bin",
    ]
    cur = env.get("PATH", "")
    parts = [p for p in cur.split(":") if p]
    for p in reversed(extra):
        if p not in parts:
            parts.insert(0, p)
    env["PATH"] = ":".join(parts)
    env.setdefault("HOME", HOME)
    if tid:
        env["OMAMANGO_THREAD_ID"] = str(tid)
    return env


def _spawn_worker(tid):
    _ensure_dirs()
    log_path = os.path.join(LOG_DIR, f"{tid}.log")
    log_f = open(log_path, "a", encoding="utf-8")
    try:
        proc = subprocess.Popen(
            [sys.executable, WORKER_BIN, tid],
            stdin=subprocess.DEVNULL,
            stdout=log_f,
            stderr=log_f,
            start_new_session=True,
            close_fds=True,
            env=_worker_env(tid),
        )
    finally:
        log_f.close()
    return proc.pid


def normalize_push_state(state):
    key = (state or "").strip().lower()
    return _PUSH_STATE_ALIASES.get(key)


def is_push_done(thread):
    if not thread:
        return False
    return thread.get("push_state") in PUSH_DONE_STATES


def _derive_repo_name(repo):
    s = (repo or "").strip().rstrip("/")
    if not s:
        return None
    if s.endswith(".git"):
        s = s[:-4]
    base = os.path.basename(s)
    return base or s


def _detect_git_branch(repo_path):
    if not repo_path:
        return None
    expanded = os.path.expanduser(repo_path)
    if not os.path.isdir(expanded):
        return None
    try:
        res = subprocess.run(
            ["git", "-C", expanded, "rev-parse", "--abbrev-ref", "HEAD"],
            stdin=subprocess.DEVNULL,
            stdout=subprocess.PIPE,
            stderr=subprocess.DEVNULL,
            text=True,
            timeout=2.0,
        )
        if res.returncode == 0:
            br = (res.stdout or "").strip()
            if br and br != "HEAD":
                return br
    except Exception:
        pass
    return None


def report_thread_state(
    tid,
    repo=None,
    name=None,
    branch=None,
    remote=None,
    clear_repo=False,
    push_state=None,
    note=None,
):
    """Update a thread's registered repo metadata and/or push state."""
    if not tid:
        return None
    norm_push = None
    if push_state is not None:
        norm_push = normalize_push_state(push_state)
        if norm_push is None:
            raise ValueError(
                f"Invalid push state {push_state!r}; expected one of: pushed, unpushed, clean, unknown"
            )

    repo_clean = None
    if repo is not None:
        repo_clean = repo.strip()
        if repo_clean.lower() in ("", "none", "null", "-"):
            clear_repo = True
            repo_clean = None

    detected_branch = None
    if repo_clean and branch is None:
        detected_branch = _detect_git_branch(repo_clean)

    now = time.time()
    with _store_lock(exclusive=True):
        data = _read_raw()
        for t in data["threads"]:
            if t.get("id") == tid:
                if clear_repo:
                    t["repo"] = None
                    t["repo_name"] = None
                    t["repo_branch"] = None
                    t["repo_remote"] = None
                elif repo_clean:
                    expanded = os.path.expanduser(repo_clean)
                    if os.path.isdir(expanded):
                        repo_store = os.path.realpath(expanded)
                    else:
                        repo_store = repo_clean
                    t["repo"] = repo_store
                    t["repo_name"] = (name or "").strip() or _derive_repo_name(repo_store)
                    if branch is not None:
                        t["repo_branch"] = branch.strip() or None
                    elif detected_branch:
                        t["repo_branch"] = detected_branch
                    if remote is not None:
                        t["repo_remote"] = remote.strip() or None
                else:
                    if name is not None:
                        t["repo_name"] = name.strip() or t.get("repo_name")
                    if branch is not None:
                        t["repo_branch"] = branch.strip() or None
                    if remote is not None:
                        t["repo_remote"] = remote.strip() or None

                if norm_push is not None:
                    t["push_state"] = norm_push
                    t["push_updated_at"] = now
                    if note is not None:
                        t["push_note"] = note.strip() or None
                    elif norm_push == "unknown":
                        t["push_note"] = None
                elif note is not None:
                    t["push_note"] = note.strip() or None
                    t["push_updated_at"] = now

                _write_raw(data)
                return dict(t)
    return None


def set_thread_repo(tid, repo, name=None, branch=None, remote=None, clear=False):
    return report_thread_state(
        tid, repo=repo, name=name, branch=branch, remote=remote, clear_repo=clear
    )


def set_thread_push_state(tid, push_state, note=None):
    return report_thread_state(tid, push_state=push_state, note=note)


def create_thread(agent, prompt, cwd=None, images=None):
    agent = agent if agent in VALID_AGENTS else "agy"
    prompt = (prompt or "").strip()
    now = time.time()
    tid = f"t_{int(now)}_{uuid.uuid4().hex[:6]}"
    saved_imgs = save_thread_images(tid, images)
    if not prompt and not saved_imgs:
        return None
    if prompt:
        title = make_short_desc(prompt, 64)
    elif len(saved_imgs) == 1:
        title = make_short_desc(f"Image: {os.path.basename(saved_imgs[0])}", 64)
    else:
        title = f"{len(saved_imgs)} images"
    msg = {"role": "user", "text": prompt, "ts": now}
    if saved_imgs:
        msg["images"] = saved_imgs
    thread = {
        "id": tid,
        "agent": agent,
        "session_id": None,
        "title": title,
        "cwd": cwd or DEFAULT_CWDS.get(agent, HOME),
        "repo": None,
        "repo_name": None,
        "repo_branch": None,
        "repo_remote": None,
        "push_state": "unknown",
        "push_note": None,
        "push_updated_at": 0.0,
        "pending_action": None,
        "status": "working",
        "pid": None,
        "created_at": now,
        "updated_at": now,
        "turn_started_at": now,
        "settled_at": 0.0,
        "queued_messages": [],
        "messages": [msg],
    }
    with _store_lock(exclusive=True):
        data = _read_raw()
        data["default_agent"] = agent
        data["threads"].insert(0, thread)
        data["threads"] = _prune_settled(data["threads"])
        _write_raw(data)

    pid = _spawn_worker(tid)
    with _store_lock(exclusive=True):
        data = _read_raw()
        for t in data["threads"]:
            if t.get("id") == tid and t.get("status") == "working":
                t["pid"] = pid
                break
        _write_raw(data)
    thread["pid"] = pid
    return thread


def send_followup(tid, prompt, images=None, pending_action=None, reset_push_state=True):
    prompt = (prompt or "").strip()
    saved_imgs = save_thread_images(tid, images)
    if not prompt and not saved_imgs:
        return None
    now = time.time()
    updated = None
    queued_only = False
    msg = {"role": "user", "text": prompt, "ts": now}
    if saved_imgs:
        msg["images"] = saved_imgs
    with _store_lock(exclusive=True):
        data = _read_raw()
        for t in data["threads"]:
            if t.get("id") == tid:
                if t.get("status") == "working" and _pid_is_worker(t.get("pid")):
                    qitem = {
                        "id": f"q_{int(now * 1000)}_{uuid.uuid4().hex[:4]}",
                        "text": prompt,
                        "ts": now,
                    }
                    if saved_imgs:
                        qitem["images"] = saved_imgs
                    if pending_action:
                        qitem["pending_action"] = pending_action
                    t.setdefault("queued_messages", []).append(qitem)
                    if reset_push_state and t.get("push_state") in PUSH_DONE_STATES:
                        t["push_state"] = "unknown"
                        t["push_note"] = None
                    t["updated_at"] = now
                    updated = dict(t)
                    queued_only = True
                    break
                t.setdefault("messages", []).append(msg)
                t["status"] = "working"
                t["pid"] = None
                t["pending_action"] = pending_action
                if reset_push_state and t.get("push_state") in PUSH_DONE_STATES:
                    t["push_state"] = "unknown"
                    t["push_note"] = None
                t["updated_at"] = now
                t["turn_started_at"] = now
                t["settled_at"] = 0.0
                updated = dict(t)
                break
        if updated is not None:
            _write_raw(data)
    if updated is None:
        return None
    if queued_only:
        return updated

    pid = _spawn_worker(tid)
    with _store_lock(exclusive=True):
        data = _read_raw()
        for t in data["threads"]:
            if t.get("id") == tid and t.get("status") == "working":
                t["pid"] = pid
                updated = dict(t)
                break
        _write_raw(data)
    return updated


def cancel_queued(tid, qid=None):
    """Remove a specific queued message (by id) or clear all queued messages on a thread."""
    now = time.time()
    with _store_lock(exclusive=True):
        data = _read_raw()
        for t in data["threads"]:
            if t.get("id") == tid:
                q = list(t.get("queued_messages") or [])
                if not q:
                    return False
                if qid:
                    new_q = [x for x in q if x.get("id") != qid]
                else:
                    new_q = []
                if len(new_q) == len(q):
                    return False
                t["queued_messages"] = new_q
                t["updated_at"] = now
                _write_raw(data)
                return True
    return False


def push_thread(tid):
    """Trigger a quick push via the thread's agent session, or ask the agent for repo context if none is registered."""
    thread = get_thread(tid)
    if not thread:
        return None
    if thread.get("status") == "working" and _pid_is_worker(thread.get("pid")):
        return None

    repo = (thread.get("repo") or "").strip()
    branch = (thread.get("repo_branch") or "").strip()
    remote = (thread.get("repo_remote") or "").strip()

    if repo:
        details = [f"repo: {repo}"]
        if branch:
            details.append(f"branch: {branch}")
        if remote:
            details.append(f"remote: {remote}")
        detail_str = ", ".join(details)
        prompt = (
            f"[Quick Push] Please push the changes from this session ({detail_str}). "
            "Review git status and diff for changes made in this session, commit any uncommitted work with a clear commit message, "
            "and push to the appropriate session-specific remote and branch (if the remote or branch is ambiguous, ask me instead of guessing). "
            "When finished, report the state with:\n"
            "  agent-ctl set-push pushed --note \"<short summary>\"\n"
            "(or `agent-ctl set-push clean` if there are no changes to push, or `agent-ctl set-push unpushed --note \"<reason>\"` if not pushed)."
        )
        return send_followup(tid, prompt, pending_action="push", reset_push_state=False)

    prompt = (
        "[Quick Push — No Repo Registered] No repository is registered for this thread yet. "
        "Please check your session context and give me context: which git repository (path, branch, and remote) "
        "are you working under, and what uncommitted or unpushed changes exist from this session? "
        "Register the repo immediately using:\n"
        "  agent-ctl set-repo \"<repo_path>\" --branch \"<branch>\" --remote \"<remote>\"\n"
        "and report its current push state with:\n"
        "  agent-ctl set-push <unpushed|pushed|clean> --note \"<short status>\"\n"
        "Wait for my confirmation or context before pushing (unless there is nothing to push)."
    )
    return send_followup(tid, prompt, pending_action="context", reset_push_state=False)


def settle_thread(tid):
    now = time.time()
    with _store_lock(exclusive=True):
        data = _read_raw()
        changed = False
        for t in data["threads"]:
            if t.get("id") == tid:
                if t.get("status") in ("unread", "error"):
                    t["status"] = "settled"
                    t["settled_at"] = now
                    changed = True
                break
        if changed:
            data["threads"] = _prune_settled(data["threads"])
            _write_raw(data)
        return changed


def unsettle_thread(tid):
    now = time.time()
    with _store_lock(exclusive=True):
        data = _read_raw()
        changed = False
        for t in data["threads"]:
            if t.get("id") == tid and t.get("status") == "settled":
                t["status"] = "unread"
                t["settled_at"] = 0.0
                t["updated_at"] = now
                changed = True
                break
        if changed:
            _write_raw(data)
        return changed


def stop_thread(tid):
    now = time.time()
    pid = None
    with _store_lock(exclusive=True):
        data = _read_raw()
        for t in data["threads"]:
            if t.get("id") == tid and t.get("status") == "working":
                pid = t.get("pid")
                t["status"] = "error"
                t["pid"] = None
                t["pending_action"] = None
                t["queued_messages"] = []
                t["updated_at"] = now
                t.setdefault("messages", []).append({
                    "role": "error",
                    "text": "Stopped by user.",
                    "ts": now,
                })
                _write_raw(data)
                break
    if pid and _pid_is_worker(pid):
        try:
            os.killpg(int(pid), signal.SIGTERM)
        except OSError:
            try:
                os.kill(int(pid), signal.SIGTERM)
            except OSError:
                pass
    return True


def delete_thread(tid):
    with _store_lock(exclusive=True):
        data = _read_raw()
        before = len(data["threads"])
        data["threads"] = [t for t in data["threads"] if t.get("id") != tid]
        if len(data["threads"]) != before:
            _write_raw(data)
    lp = os.path.join(LOG_DIR, f"{tid}.log")
    try:
        if os.path.exists(lp):
            os.unlink(lp)
    except OSError:
        pass
    if tid:
        shutil.rmtree(os.path.join(IMAGES_DIR, tid), ignore_errors=True)


def complete_turn(tid, worker_pid, session_id, role, text, duration_s=0.0, images=None):
    now = time.time()
    saved_imgs = persist_reply_images(tid, images) if images else []
    with _store_lock(exclusive=True):
        data = _read_raw()
        for t in data["threads"]:
            if t.get("id") == tid:
                # If user manually stopped it, don't overwrite stopped state
                if t.get("status") != "working":
                    return None
                if t.get("pid") and int(t["pid"]) != int(worker_pid):
                    return None
                if session_id:
                    t["session_id"] = session_id
                msg = {
                    "role": role,
                    "text": text,
                    "ts": now,
                    "duration_s": round(float(duration_s), 1),
                }
                if saved_imgs:
                    msg["images"] = saved_imgs
                t.setdefault("messages", []).append(msg)
                queued = list(t.get("queued_messages") or [])
                if queued:
                    q_texts = [(q.get("text") or "").strip() for q in queued if (q.get("text") or "").strip()]
                    q_imgs = []
                    seen_img = set()
                    for q in queued:
                        for ip in (q.get("images") or []):
                            if ip not in seen_img:
                                seen_img.add(ip)
                                q_imgs.append(ip)
                    q_action = None
                    for q in reversed(queued):
                        if q.get("pending_action"):
                            q_action = q.get("pending_action")
                            break
                    next_msg = {"role": "user", "text": "\n\n".join(q_texts), "ts": now}
                    if q_imgs:
                        next_msg["images"] = q_imgs
                    t["messages"].append(next_msg)
                    t["queued_messages"] = []
                    t["status"] = "working"
                    t["pid"] = int(worker_pid)
                    t["pending_action"] = q_action
                    t["turn_started_at"] = now
                    t["updated_at"] = now
                    t["settled_at"] = 0.0
                else:
                    t["status"] = "error" if role == "error" else "unread"
                    t["pid"] = None
                    t["pending_action"] = None
                    t["updated_at"] = now
                    t["settled_at"] = 0.0
                _write_raw(data)
                return dict(t)
    return None


def tmux_session_name(thread):
    """Tmux session name under the agent name (e.g. 'agy' or 'claude')."""
    agent = (thread.get("agent") or "agy").strip().lower()
    clean = re.sub(r"[^a-z0-9_-]+", "-", agent).strip("-")
    return clean or "agy"


def tmux_window_name(thread):
    """Short, readable tmux window name derived from the thread's title."""
    title = (thread.get("title") or "").strip().lower()
    slug = re.sub(r"[^a-z0-9]+", "-", title).strip("-")
    if slug:
        slug = slug[:20].rstrip("-")
    if not slug:
        slug = (thread.get("id") or "thread")[-6:]
    return slug


def attach_in_terminal(thread):
    """Open kitty (or foot) attached to this thread inside existing/new tmux under the agent name.
    Works both when idle and while the agent is actively working."""
    if not thread:
        return False
    tid = thread.get("id")
    if not tid:
        return False
    agent = thread.get("agent", "agy")
    cwd = thread.get("cwd") or DEFAULT_CWDS.get(agent, HOME)
    if not os.path.isdir(cwd):
        cwd = HOME

    ctl_bin = os.path.join(os.path.dirname(os.path.realpath(__file__)), "agent-ctl")
    inner = f"python3 {shlex.quote(ctl_bin)} attach-exec {shlex.quote(tid)}"
    shell_cmd = (
        f"cd {shlex.quote(cwd)} && "
        f"{inner} || {{ echo ''; echo 'Attach exited with status '$?'. Press Enter to close...'; read -r _; }}"
    )
    term = shutil.which("kitty") or shutil.which("foot")
    if not term:
        return False
    if os.path.basename(term) == "kitty":
        argv = [term, "--directory", cwd, "-e", "zsh", "-ic", shell_cmd]
    else:
        argv = [term, "-D", cwd, "zsh", "-ic", shell_cmd]

    subprocess.Popen(
        argv,
        stdin=subprocess.DEVNULL,
        stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
        start_new_session=True,
        close_fds=True,
        env=_worker_env(tid),
    )
    if thread.get("status") in ("unread", "error"):
        settle_thread(tid)
    return True
