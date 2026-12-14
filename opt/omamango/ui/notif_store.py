"""Persistent notification history (stdlib only).

Store dir: $NOTIF_HISTORY_DIR or ~/.local/share/notif-history/ (0700).
One JSONL file per app, <appkey>.jsonl (0600), each line:
  {"id": "<epoch-ms>-<4 hex>", "t": <epoch s>, "app": <app_name>,
   "app_id": <desktop-entry hint or app_name>, "title": <plain text>,
   "text": <plain one-line body, max 200 chars>, "icon": <str>}
Files are trimmed to the last 50 records once they pass 60 lines.
handled.json holds {"<record id>": epoch} for records marked handled.
"""
import html
import json
import os
import re
import secrets
import tempfile
import time

KEEP = 50
TRIM_AT = 60
DEDUPE_MS = 2000
TEXT_MAX = 200
_TAG = re.compile(r'<[^>]*>')
_SAFE = re.compile(r'[^a-z0-9._-]')


def store_dir():
    return os.environ.get('NOTIF_HISTORY_DIR') or os.path.expanduser('~/.local/share/notif-history')


def _ensure_dir(d):
    os.makedirs(d, mode=0o700, exist_ok=True)
    os.chmod(d, 0o700)


def appkey(app_id, app_name):
    raw = (app_id or app_name or '').lower()
    key = _SAFE.sub('_', raw)[:100]
    return key or '_'


def _plain(s, limit=None):
    s = '' if s is None else str(s)
    s = _TAG.sub(' ', s)
    s = html.unescape(s)
    s = ' '.join(s.split())
    return s[:limit] if limit else s


def _id_ms(rec_id):
    try:
        return int(str(rec_id).split('-', 1)[0])
    except ValueError:
        return 0


def _read_lines(path):
    try:
        with open(path, 'rb') as f:
            data = f.read()
    except FileNotFoundError:
        return []
    return [ln for ln in data.split(b'\n') if ln]


def _parse(line):
    try:
        rec = json.loads(line.decode('utf-8'))
        return rec if isinstance(rec, dict) else None
    except (ValueError, UnicodeDecodeError):
        return None


def _atomic_write(d, path, data):
    fd, tmp = tempfile.mkstemp(dir=d, prefix='.tmp-')
    try:
        with os.fdopen(fd, 'wb') as f:
            f.write(data)
            f.flush()
            os.fsync(f.fileno())
        os.chmod(tmp, 0o600)
        os.replace(tmp, path)
    except BaseException:
        try:
            os.unlink(tmp)
        except OSError:
            pass
        raise


def _handled_path(d):
    return os.path.join(d, 'handled.json')


def _current_path(d):
    return os.path.join(d, 'current.json')


def _load_id_map(path):
    try:
        with open(path, 'r', encoding='utf-8') as f:
            data = json.load(f)
        return data if isinstance(data, dict) else {}
    except (OSError, ValueError):
        return {}


def _load_handled(d):
    return _load_id_map(_handled_path(d))


def _load_current(d):
    return _load_id_map(_current_path(d))


def add(app, app_id, title, text, icon=''):
    """Append one record. Returns the record dict, or None if deduplicated."""
    d = store_dir()
    _ensure_dir(d)
    app = '' if app is None else str(app)
    app_id = str(app_id or app)
    title = _plain(title)
    text = _plain(text, TEXT_MAX)
    icon = '' if icon is None else str(icon)
    path = os.path.join(d, appkey(app_id, app) + '.jsonl')

    lines = _read_lines(path)
    now_ms = int(time.time() * 1000)
    if lines:
        last = _parse(lines[-1])
        if (last and last.get('app') == app and last.get('title') == title
                and last.get('text') == text
                and 0 <= now_ms - _id_ms(last.get('id')) <= DEDUPE_MS):
            return None

    rec = {
        'id': f'{now_ms}-{secrets.token_hex(2)}',
        't': now_ms // 1000,
        'app': app,
        'app_id': app_id,
        'title': title,
        'text': text,
        'icon': icon,
    }
    line = (json.dumps(rec) + '\n').encode('utf-8')
    fd = os.open(path, os.O_WRONLY | os.O_APPEND | os.O_CREAT, 0o600)
    with os.fdopen(fd, 'ab') as f:
        f.write(line)
    os.chmod(path, 0o600)

    if len(lines) + 1 > TRIM_AT:
        _trim(d, path, lines + [line.rstrip(b'\n')])
    return rec


def _trim(d, path, lines):
    kept = lines[-KEEP:]
    _atomic_write(d, path, b''.join(ln + b'\n' for ln in kept))
    # Prune handled and current ids whose records no longer exist anywhere in the store.
    handled = _load_handled(d)
    current = _load_current(d)
    if handled or current:
        live = set()
        for name in os.listdir(d):
            if name.endswith('.jsonl'):
                for ln in _read_lines(os.path.join(d, name)):
                    rec = _parse(ln)
                    if rec and 'id' in rec:
                        live.add(rec['id'])
        if handled:
            pruned = {k: v for k, v in handled.items() if k in live}
            if len(pruned) != len(handled):
                _write_handled(d, pruned)
        if current:
            pruned_c = {k: v for k, v in current.items() if k in live}
            if len(pruned_c) != len(current):
                _write_current(d, pruned_c)


def _write_handled(d, data):
    _atomic_write(d, _handled_path(d),
                  json.dumps(data, sort_keys=True).encode('utf-8'))


def _write_current(d, data):
    _atomic_write(d, _current_path(d),
                  json.dumps(data, sort_keys=True).encode('utf-8'))


def load_all():
    """All records across all app files, newest first, at most KEEP per app."""
    d = store_dir()
    if not os.path.isdir(d):
        return []
    out = []
    for name in os.listdir(d):
        if not name.endswith('.jsonl'):
            continue
        recs = [r for r in (_parse(ln) for ln in _read_lines(os.path.join(d, name))) if r]
        out.extend(recs[-KEEP:])
    out.sort(key=lambda r: (_id_ms(r.get('id')), r.get('t', 0)), reverse=True)
    return out


def get_handled():
    """Set of record ids marked handled."""
    return set(_load_handled(store_dir()).keys())


def set_handled(rec_id, handled=True):
    d = store_dir()
    _ensure_dir(d)
    key = str(rec_id)
    data = _load_handled(d)
    if handled:
        data[key] = int(time.time())
        cur = _load_current(d)
        if key in cur:
            cur.pop(key, None)
            _write_current(d, cur)
    else:
        data.pop(key, None)
    _write_handled(d, data)


def get_current():
    """Set of record ids pinned as current."""
    return set(_load_current(store_dir()).keys())


def set_current(rec_id, current=True):
    d = store_dir()
    _ensure_dir(d)
    key = str(rec_id)
    data = _load_current(d)
    if current:
        data[key] = int(time.time())
        # Pinning as current ensures it is open (not handled)
        h = _load_handled(d)
        if key in h:
            h.pop(key, None)
            _write_handled(d, h)
    else:
        data.pop(key, None)
    _write_current(d, data)


def snapshot_sig():
    """Cheap change signature: sorted (name, mtime_ns, size) for every file in the dir."""
    d = store_dir()
    try:
        names = sorted(os.listdir(d))
    except FileNotFoundError:
        return ()
    sig = []
    for name in names:
        try:
            st = os.stat(os.path.join(d, name))
        except OSError:
            continue
        if os.path.isfile(os.path.join(d, name)):
            sig.append((name, st.st_mtime_ns, st.st_size))
    return tuple(sig)
