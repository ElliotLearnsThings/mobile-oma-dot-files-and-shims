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
STORE_FILE = os.path.join(DATA_DIR, "threads.json")
LOCK_FILE = os.path.join(DATA_DIR, "threads.lock")
WORKER_BIN = os.path.join(os.path.dirname(os.path.realpath(__file__)), "agent-worker")

MAX_SETTLED = 20
VALID_AGENTS = ("agy", "claude")
DEFAULT_CWDS = {
    "agy": HOME,
    "claude": os.path.join(HOME, "claude") if os.path.isdir(os.path.join(HOME, "claude")) else HOME,
}


def _ensure_dirs():
    os.makedirs(LOG_DIR, exist_ok=True)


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
        lp = os.path.join(LOG_DIR, f"{d.get('id', '')}.log")
        try:
            if os.path.exists(lp):
                os.unlink(lp)
        except OSError:
            pass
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
                t["updated_at"] = now
                t.setdefault("messages", []).append({
                    "role": "error",
                    "text": "Background agent process exited unexpectedly.",
                    "ts": now,
                })
                changed = True
            elif not pid and (now - started) > 6.0:
                t["status"] = "error"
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


def _worker_env():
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
            env=_worker_env(),
        )
    finally:
        log_f.close()
    return proc.pid


def create_thread(agent, prompt, cwd=None):
    agent = agent if agent in VALID_AGENTS else "agy"
    prompt = (prompt or "").strip()
    if not prompt:
        return None
    now = time.time()
    tid = f"t_{int(now)}_{uuid.uuid4().hex[:6]}"
    thread = {
        "id": tid,
        "agent": agent,
        "session_id": None,
        "title": make_short_desc(prompt, 64),
        "cwd": cwd or DEFAULT_CWDS.get(agent, HOME),
        "status": "working",
        "pid": None,
        "created_at": now,
        "updated_at": now,
        "turn_started_at": now,
        "settled_at": 0.0,
        "messages": [
            {"role": "user", "text": prompt, "ts": now},
        ],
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


def send_followup(tid, prompt):
    prompt = (prompt or "").strip()
    if not prompt:
        return None
    now = time.time()
    updated = None
    with _store_lock(exclusive=True):
        data = _read_raw()
        for t in data["threads"]:
            if t.get("id") == tid:
                if t.get("status") == "working" and _pid_is_worker(t.get("pid")):
                    return None
                t.setdefault("messages", []).append({"role": "user", "text": prompt, "ts": now})
                t["status"] = "working"
                t["pid"] = None
                t["updated_at"] = now
                t["turn_started_at"] = now
                t["settled_at"] = 0.0
                updated = dict(t)
                break
        if updated is not None:
            _write_raw(data)
    if updated is None:
        return None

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


def complete_turn(tid, worker_pid, session_id, role, text, duration_s=0.0):
    now = time.time()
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
                t.setdefault("messages", []).append({
                    "role": role,
                    "text": text,
                    "ts": now,
                    "duration_s": round(float(duration_s), 1),
                })
                t["status"] = "error" if role == "error" else "unread"
                t["pid"] = None
                t["updated_at"] = now
                t["settled_at"] = 0.0
                _write_raw(data)
                return dict(t)
    return None


def attach_in_terminal(thread):
    """Open kitty (or foot) interactively attached to this thread's agy/claude session."""
    if not thread:
        return False
    agent = thread.get("agent", "agy")
    sid = thread.get("session_id")
    cwd = thread.get("cwd") or DEFAULT_CWDS.get(agent, HOME)
    if not os.path.isdir(cwd):
        cwd = HOME

    if agent == "claude":
        if sid:
            inner = f"claude --resume {shlex.quote(sid)}"
        else:
            inner = "claude"
    else:
        if sid:
            inner = f"agy -r {shlex.quote(sid)} --dangerously-skip-permissions"
        else:
            inner = "agy --dangerously-skip-permissions"

    shell_cmd = (
        f"cd {shlex.quote(cwd)} && "
        f"{inner} || {{ echo ''; echo 'Agent exited with status '$?'. Press Enter to close...'; read -r _; }}"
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
        env=_worker_env(),
    )
    if thread.get("status") in ("unread", "error"):
        settle_thread(thread["id"])
    return True
