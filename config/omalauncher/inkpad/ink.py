#!/usr/bin/env python3
"""Helper for the inkpad face (~/.config/omalauncher/widgets/inkpad.owl).

  ink.py new [--title T] [--context PDF]      a path for a new drawing (written with its first stroke)
  ink.py refile <ink> [--title T] [--context PDF] [--auto]   jev looks at the drawing, names it and moves it
                                              (and its .svg); --auto only if it isn't named yet and has strokes
  ink.py load <ink>                           the drawing as compact JSON
  ink.py add <ink> <stroke-json>              append one stroke {id, c, w, p:[[x,y],...], b:[x0,y0,x1,y1]}
  ink.py del <ink> <id,id,...>                remove strokes
  ink.py move <ink> <id,id,...> <dx> <dy>     move strokes
  ink.py clear <ink>                          remove every stroke (an empty drawing is removed)
  ink.py rm <ink>                             delete the drawing and its .svg
  ink.py pdf <file.pdf>                       render pages to PNGs in the cache (first two now, the rest in
                                              the background); prints {dir, n, aspect}
  ink.py recent                               files opened lately, newest first
  ink.py touch <path>                         note a file as opened
  ink.py export <file.pdf> [source]           a PDF exported from elsewhere (nvim's md2pdf): listed in
                                              exports.json, which the face watches to open it
  ink.py image <ink> png|pdf|svg [--bg paper|white|dark|none] [--scale N] [--share]
                                              the drawing as an image: PNGs in /sdcard/Pictures/Inkpad, PDFs
                                              and SVGs in /sdcard/Documents/Inkpad/exports; --share opens the
                                              share sheet for it
  ink.py unexport <file.pdf>                  take it off that list (the file stays); "last" is kept, so
                                              the face doesn't take it for a new export

Drawings are <name>.ink.json; every save also writes <name>.svg next to it, so notes show in Obsidian.
jev is the classifier from ~/.config/mail-tui/mail.py (Vercel AI Gateway); without it, drawings go to
/sdcard/Documents/Inkpad.
"""
import fcntl, hashlib, importlib.util, json, math, os, re, shlex, shutil, subprocess, sys, time

HOME = os.path.expanduser("~")
INBOX = "/sdcard/Documents/Inkpad"
ROOTS = ["/sdcard/Documents", os.path.join(HOME, "Documents"), os.path.join(HOME, "Work")]
SKIP = {"node_modules", "target", "dist", "build", "src", "lib", "assets", "attachments", "__pycache__"}
CACHE = os.path.join(HOME, ".cache/inkpad")
STATE = os.path.join(HOME, ".local/state/inkpad")
RECENT = os.path.join(STATE, "recent.json")
EXPORTS = os.path.join(STATE, "exports.json")
MAIL = os.path.join(HOME, ".config/mail-tui/mail.py")
SVG_COLORS = {"foreground": "#7d8590", "accent": "#4c8bf5", "red": "#e5534b", "green": "#3fb950",
              "yellow": "#d29922", "blue": "#539bf5", "magenta": "#c96198", "orange": "#e0823d"}


RESULT = os.path.join(CACHE, "result.json")
AGY_MODEL = "gemini-4-neon-medium"
ZOOM_DIR = os.path.join(CACHE, "zoom")


def agy_bin():
    for p in (shutil.which("agy"),
              os.path.join(HOME, ".local/share/mise/shims/agy"),
              os.path.join(HOME, ".local/share/mise/installs/antigravity-cli/latest/agy")):
        if p and os.path.exists(p):
            return p
    return "agy"


def render_ink_png(doc, out_png, box=None, frac=None, max_dim=1600, grid=False):
    """Render a drawing (full or cropped region) to crisp anti-aliased black-on-white PNG via rsvg-convert."""
    ss = [s for s in doc.get("strokes", []) if s.get("p")]
    if not ss:
        return None
    fx0 = min(s["b"][0] if s.get("b") else min(q[0] for q in s["p"]) for s in ss) - 16
    fy0 = min(s["b"][1] if s.get("b") else min(q[1] for q in s["p"]) for s in ss) - 16
    fx1 = max(s["b"][2] if s.get("b") else max(q[0] for q in s["p"]) for s in ss) + 16
    fy1 = max(s["b"][3] if s.get("b") else max(q[1] for q in s["p"]) for s in ss) + 16
    fw, fh = max(fx1 - fx0, 1.0), max(fy1 - fy0, 1.0)

    if box is not None:
        x0, y0, x1, y1 = box
        pad = max(12.0, min(abs(x1 - x0), abs(y1 - y0)) * 0.03)
        x0, x1 = min(x0, x1) - pad, max(x0, x1) + pad
        y0, y1 = min(y0, y1) - pad, max(y0, y1) + pad
    elif frac is not None:
        a, b, c, e = frac
        a, c = max(0.0, min(a, c)), min(1.0, max(a, c))
        b, e = max(0.0, min(b, e)), min(1.0, max(b, e))
        if c - a < 0.005:
            c = min(1.0, a + 0.05)
        if e - b < 0.005:
            e = min(1.0, b + 0.05)
        x0, x1 = fx0 + a * fw, fx0 + c * fw
        y0, y1 = fy0 + b * fh, fy0 + e * fh
    else:
        x0, y0, x1, y1 = fx0, fy0, fx1, fy1

    w, h = max(x1 - x0, 1.0), max(y1 - y0, 1.0)
    vis = []
    for s in ss:
        sb = s.get("b")
        if sb:
            if sb[2] < x0 - 12 or sb[0] > x1 + 12 or sb[3] < y0 - 12 or sb[1] > y1 + 12:
                continue
        vis.append(s)
    if not vis and (box is not None or frac is not None):
        return {"w": 0, "h": 0, "strokes": 0, "total_strokes": len(ss), "empty": True}

    scale = max_dim / max(w, h)
    pw, ph = max(1, int(round(w * scale))), max(1, int(round(h * scale)))
    cols = {"foreground": "#111111", "accent": "#1d4ed8", "red": "#c81e1e", "green": "#15803d",
            "yellow": "#a16207", "blue": "#1d4ed8", "magenta": "#a21caf", "orange": "#c2410c"}

    parts = [f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="{x0:.1f} {y0:.1f} {w:.1f} {h:.1f}" width="{pw}" height="{ph}">',
             f'<rect x="{x0:.1f}" y="{y0:.1f}" width="{w:.1f}" height="{h:.1f}" fill="#ffffff"/>']
    if grid:
        fs = max(w, h) * 0.017
        sw = max(w, h) * 0.0011
        for k in range(1, 10):
            t = k / 10.0
            gx, gy = x0 + t * w, y0 + t * h
            parts.append(f'<line x1="{gx:.1f}" y1="{y0:.1f}" x2="{gx:.1f}" y2="{y1:.1f}" stroke="#dbeafe" stroke-width="{sw:.2f}"/>')
            parts.append(f'<line x1="{x0:.1f}" y1="{gy:.1f}" x2="{x1:.1f}" y2="{gy:.1f}" stroke="#dbeafe" stroke-width="{sw:.2f}"/>')
            if k % 2 == 0 or (h / w > 1.8):
                parts.append(f'<text x="{x0 + fs*0.2:.1f}" y="{gy - fs*0.15:.1f}" font-family="monospace" font-size="{fs:.1f}" fill="#64748b">y={t:.1f}</text>')
            if k % 2 == 0:
                parts.append(f'<text x="{gx + fs*0.15:.1f}" y="{y0 + fs*1.05:.1f}" font-family="monospace" font-size="{fs:.1f}" fill="#64748b">x={t:.1f}</text>')

    eps = 0.12 if len(vis) <= 1500 else 0.25
    for s in vis:
        p = s["p"]
        col = cols.get(s.get("c"), "#111111")
        sw = s.get("w", 3)
        o = stroke_outline(p, sw, eps)
        if o:
            dd = "M" + " L".join(f"{q[0]} {q[1]}" for q in o) + " Z"
            parts.append(f'<path d="{dd}" fill="{col}"/>')
        else:
            parts.append(f'<circle cx="{p[0][0]}" cy="{p[0][1]}" r="{sw / 2 + 0.5}" fill="{col}"/>')
    parts.append("</svg>")
    os.makedirs(os.path.dirname(os.path.abspath(out_png)), exist_ok=True)
    tmp = out_png + f".{os.getpid()}.tmp.svg"
    with open(tmp, "w") as fp:
        fp.write("\n".join(parts))
    try:
        subprocess.run(["rsvg-convert", "-o", out_png, tmp], check=True, timeout=60)
    finally:
        try:
            os.remove(tmp)
        except OSError:
            pass
    return {"w": pw, "h": ph, "strokes": len(vis), "total_strokes": len(ss),
            "bounds": [round(fx0), round(fy0), round(fx1), round(fy1)]}


def strip_frac(spec):
    """Parse 'K/N' (1-indexed horizontal band K of N, with small overlap) into (0, y0, 1, y1)."""
    m = re.match(r"^\s*(\d+)\s*/\s*(\d+)\s*$", spec)
    if not m:
        raise ValueError(f"bad --strip '{spec}' (expected K/N, e.g. 2/5)")
    k, n = int(m[1]), int(m[2])
    if n < 1 or k < 1 or k > n:
        raise ValueError(f"--strip {k}/{n} out of range")
    ov = 0.04 if n > 1 else 0.0
    y0 = max(0.0, (k - 1) / n - ov)
    y1 = min(1.0, k / n + ov)
    return (0.0, y0, 1.0, y1)


def pdf_crop_png(path, out_png, page=1, frac=None, max_dim=1600):
    """Render a PDF page (full or fractional 0..1 crop) to crisp PNG via pdftoppm."""
    os.makedirs(os.path.dirname(os.path.abspath(out_png)), exist_ok=True)
    base = out_png[:-4] if out_png.lower().endswith(".png") else out_png
    if frac is None:
        subprocess.run(["pdftoppm", "-f", str(page), "-l", str(page), "-singlefile", "-png",
                        "-scale-to", str(max_dim), path, base], check=True, timeout=60, capture_output=True)
        return
    a, b, c, e = frac
    a, c = max(0.0, min(a, c)), min(1.0, max(a, c))
    b, e = max(0.0, min(b, e)), min(1.0, max(b, e))
    if c - a < 0.02:
        c = min(1.0, a + 0.05)
    if e - b < 0.02:
        e = min(1.0, b + 0.05)
    info = subprocess.run(["pdfinfo", "-f", str(page), "-l", str(page), path],
                          capture_output=True, text=True, timeout=15).stdout
    m = re.search(r"Page\s+\d+\s+size:\s+([\d.]+)\s+x\s+([\d.]+)", info) or re.search(r"Page size:\s+([\d.]+)\s+x\s+([\d.]+)", info)
    pw_pt, ph_pt = (float(m[1]), float(m[2])) if m else (595.0, 842.0)
    # Pick DPI so cropped region's longest side is ~max_dim (capped at 450 dpi)
    cw_in = max((c - a) * pw_pt / 72.0, 0.25)
    ch_in = max((e - b) * ph_pt / 72.0, 0.25)
    dpi = int(max(120, min(450, max_dim / max(cw_in, ch_in))))
    full_w = pw_pt * dpi / 72.0
    full_h = ph_pt * dpi / 72.0
    x = int(round(a * full_w))
    y = int(round(b * full_h))
    W = max(16, int(round((c - a) * full_w)))
    H = max(16, int(round((e - b) * full_h)))
    subprocess.run(["pdftoppm", "-f", str(page), "-l", str(page), "-singlefile", "-png",
                    "-r", str(dpi), "-x", str(x), "-y", str(y), "-W", str(W), "-H", str(H),
                    path, base], check=True, timeout=60, capture_output=True)


def crop_cmd(path, frac=None, box=None, size=1800, grid=False, page=1):
    os.makedirs(ZOOM_DIR, exist_ok=True)
    mtime = os.path.getmtime(path) if os.path.exists(path) else 0
    if path.lower().endswith(".pdf"):
        sig = f"pdf:{path}:{mtime}:{page}:{frac}:{size}"
        dest = os.path.join(ZOOM_DIR, "z-" + hashlib.sha1(sig.encode()).hexdigest()[:14] + ".png")
        pdf_crop_png(path, dest, page=page, frac=frac, max_dim=size)
        print(dest)
        print(f"PDF page {page} rendered — inspect this PNG with read_file")
        return
    d = read_doc(path)
    sig = f"{path}:{mtime}:{frac}:{box}:{size}:{grid}"
    dest = os.path.join(ZOOM_DIR, "z-" + hashlib.sha1(sig.encode()).hexdigest()[:14] + ".png")
    info = render_ink_png(d, dest, box=box, frac=frac, max_dim=size, grid=grid)
    if not info or info.get("empty"):
        print("empty region (no strokes in that crop)")
        return
    print(dest)
    print(f"{info['w']}x{info['h']} px, {info['strokes']}/{info['total_strokes']} strokes — inspect this PNG with read_file")


def out(obj, op=None):
    obj = dict(obj)
    obj["t"] = round(time.time(), 3)  # a fresh value each run, so the face's `on` always fires
    text = json.dumps(obj, ensure_ascii=False, separators=(",", ":"))
    print(text)
    if op:  # new and refile also leave their answer where the face watches (file source), as run() may not
        obj["op"] = op
        os.makedirs(CACHE, exist_ok=True)
        with open(RESULT + ".tmp", "w") as f:
            json.dump(obj, f, ensure_ascii=False)
        os.replace(RESULT + ".tmp", RESULT)


def opt(args, name, default=""):
    if name in args:
        i = args.index(name)
        v = args[i + 1] if i + 1 < len(args) else default
        del args[i:i + 2]
        return v
    return default


# ---------- the drawing file ----------

def read_doc(path):
    try:
        with open(path) as f:
            d = json.load(f)
    except (OSError, ValueError):
        d = {}
    d.setdefault("v", 1)
    d.setdefault("strokes", [])
    return d


def write_doc(path, d):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    tmp = path + ".tmp"
    with open(tmp, "w") as f:
        json.dump(d, f, separators=(",", ":"))
    os.replace(tmp, path)
    write_svg(path, d)


def svg_path(path):
    return re.sub(r"\.ink\.json$", "", path) + ".svg"


def smooth_centerline(pts):
    """Two light Laplacian passes + 1 Chaikin corner-cutting pass, keeping endpoints pinned."""
    if len(pts) <= 2:
        return [list(q) for q in pts]
    clean = [pts[0]]
    for q in pts[1:]:
        if abs(q[0] - clean[-1][0]) + abs(q[1] - clean[-1][1]) > 0.25:
            clean.append(q)
    if len(clean) <= 2:
        return clean
    sm = clean
    for _ in range(2):
        nxt = [sm[0]]
        for i in range(1, len(sm) - 1):
            a, b, c = sm[i - 1], sm[i], sm[i + 1]
            nxt.append([0.2 * a[0] + 0.6 * b[0] + 0.2 * c[0],
                        0.2 * a[1] + 0.6 * b[1] + 0.2 * c[1]])
        nxt.append(sm[-1])
        sm = nxt
    if len(sm) <= 150:
        ch = [sm[0]]
        for i in range(len(sm) - 1):
            a, b = sm[i], sm[i + 1]
            if i > 0:
                ch.append([0.75 * a[0] + 0.25 * b[0], 0.75 * a[1] + 0.25 * b[1]])
            if i < len(sm) - 2:
                ch.append([0.25 * a[0] + 0.75 * b[0], 0.25 * a[1] + 0.75 * b[1]])
        ch.append(sm[-1])
        return ch
    return sm


def simplify_poly(pts, eps=0.10):
    """Drop near-collinear outline vertices to keep polygons compact and fast to draw."""
    if len(pts) <= 6:
        return [[round(q[0], 1), round(q[1], 1)] for q in pts]
    out_pts = [pts[0]]
    for i in range(1, len(pts) - 1):
        ax, ay = out_pts[-1]
        bx, by = pts[i]
        cx, cy = pts[i + 1]
        dx, dy = cx - ax, cy - ay
        d2 = dx * dx + dy * dy
        if d2 < 1e-6:
            continue
        if abs(dx * (ay - by) - (ax - bx) * dy) / math.sqrt(d2) >= eps:
            out_pts.append(pts[i])
    out_pts.append(pts[-1])
    return [[round(q[0], 1), round(q[1], 1)] for q in out_pts]


def stroke_outline(pts, w=3, eps=0.10):
    """Closed smooth ribbon polygon with gentle start taper, subtle speed thinning and fine tapered tail."""
    sp = smooth_centerline(pts)
    n = len(sp)
    if n < 2:
        return None
    cum = [0.0] * n
    for i in range(1, n):
        cum[i] = cum[i - 1] + math.hypot(sp[i][0] - sp[i - 1][0], sp[i][1] - sp[i - 1][1])
    total = cum[-1]
    if total < 0.4:
        return None

    base_r = w * 0.5
    taper_start = min(total * 0.16, w * 2.4)
    taper_end = min(total * 0.42, w * 9.5)

    raw_r = []
    for i in range(n):
        d_prev = (cum[i] - cum[i - 1]) if i > 0 else (cum[1] - cum[0])
        d_next = (cum[i + 1] - cum[i]) if i < n - 1 else d_prev
        step = 0.5 * (d_prev + d_next)
        spd = max(0.80, min(1.06, 1.08 - 0.038 * step))
        ts = 1.0
        if taper_start > 0.01 and cum[i] < taper_start:
            u = cum[i] / taper_start
            u = u * u * (3 - 2 * u)
            ts = 0.58 + 0.42 * u
        te = 1.0
        rem = total - cum[i]
        if taper_end > 0.01 and rem < taper_end:
            u = rem / taper_end
            u = 1.0 - (1.0 - u) * (1.0 - u)
            te = 0.14 + 0.86 * u
        raw_r.append(base_r * spd * min(ts, te))

    radii = list(raw_r)
    for i in range(1, n - 1):
        radii[i] = 0.25 * raw_r[i - 1] + 0.5 * raw_r[i] + 0.25 * raw_r[i + 1]

    left, right = [], []
    tx0 = ty0 = tx1 = ty1 = 0.0
    prev_tx, prev_ty = 1.0, 0.0
    for i in range(n):
        if i == 0:
            dx, dy = sp[1][0] - sp[0][0], sp[1][1] - sp[0][1]
        elif i == n - 1:
            dx, dy = sp[-1][0] - sp[-2][0], sp[-1][1] - sp[-2][1]
        else:
            dx, dy = sp[i + 1][0] - sp[i - 1][0], sp[i + 1][1] - sp[i - 1][1]
            if math.hypot(dx, dy) < (cum[i + 1] - cum[i - 1]) * 0.2:
                dx, dy = sp[i][0] - sp[i - 1][0], sp[i][1] - sp[i - 1][1]
        ln = math.hypot(dx, dy)
        if ln < 1e-5:
            tx, ty = prev_tx, prev_ty
        else:
            tx, ty = dx / ln, dy / ln
            prev_tx, prev_ty = tx, ty
        if i == 0:
            tx0, ty0 = tx, ty
        if i == n - 1:
            tx1, ty1 = tx, ty
        nx, ny = -ty, tx
        r = radii[i]
        x, y = sp[i]
        left.append([x + nx * r, y + ny * r])
        right.append([x - nx * r, y - ny * r])

    r0 = radii[0]
    x0, y0 = sp[0]
    s_cap = [
        [x0 + (-0.707 * tx0 + 0.707 * ty0) * r0, y0 + (-0.707 * ty0 - 0.707 * tx0) * r0],
        [x0 - tx0 * r0, y0 - ty0 * r0],
        [x0 + (-0.707 * tx0 - 0.707 * ty0) * r0, y0 + (-0.707 * ty0 + 0.707 * tx0) * r0],
    ]
    r1 = radii[-1]
    x1, y1 = sp[-1]
    e_cap = [[x1 + tx1 * r1 * 1.2, y1 + ty1 * r1 * 1.2]]
    return simplify_poly(s_cap + left + e_cap + right[::-1], eps)


def write_svg(path, d):
    ss = d["strokes"]
    pts = [q for s in ss for q in s.get("p", [])]
    if pts:
        x0 = min(q[0] for q in pts) - 12; y0 = min(q[1] for q in pts) - 12
        x1 = max(q[0] for q in pts) + 12; y1 = max(q[1] for q in pts) + 12
    else:
        x0, y0, x1, y1 = 0, 0, 100, 100
    parts = [f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="{x0:.0f} {y0:.0f} {x1 - x0:.0f} {y1 - y0:.0f}" '
             f'width="{x1 - x0:.0f}" height="{y1 - y0:.0f}" fill="none" stroke-linecap="round" stroke-linejoin="round">']
    for s in ss:
        p = s.get("p", [])
        if not p:
            continue
        col = SVG_COLORS.get(s.get("c"), "#7d8590")
        w = s.get("w", 3)
        o = stroke_outline(p, w)
        if o:
            dd = "M" + " L".join(f"{q[0]} {q[1]}" for q in o) + " Z"
            parts.append(f'<path d="{dd}" fill="{col}"/>')
        else:
            parts.append(f'<circle cx="{p[0][0]}" cy="{p[0][1]}" r="{w / 2}" fill="{col}"/>')
    parts.append("</svg>")
    tmp = svg_path(path) + ".tmp"
    with open(tmp, "w") as f:
        f.write("\n".join(parts))
    os.replace(tmp, svg_path(path))


class locked:
    """One writer at a time: strokes are saved by separate commands that can overlap."""
    def __init__(self, path):
        os.makedirs(STATE, exist_ok=True)
        self.f = open(os.path.join(STATE, hashlib.sha1(path.encode()).hexdigest()[:12] + ".lock"), "w")

    def __enter__(self):
        fcntl.flock(self.f, fcntl.LOCK_EX)

    def __exit__(self, *a):
        fcntl.flock(self.f, fcntl.LOCK_UN)
        self.f.close()


def change(path, fn):
    """Change the drawing on disk. A drawing exists only while it has strokes: the first one creates the
    file, and taking the last one away removes it (and its .svg)."""
    with locked(path):
        existed = os.path.exists(path)
        d = read_doc(path)
        fn(d)
        if not d["strokes"]:
            remove_files(path)
            out({"ok": True, "n": 0, "removed": existed})
            return
        d.setdefault("created", int(time.time()))
        d["modified"] = int(time.time())
        write_doc(path, d)
    if not existed:
        note(path)
    out({"ok": True, "n": len(d["strokes"])})


def remove_files(path):
    for f in (path, svg_path(path)):
        try:
            os.remove(f)
        except OSError:
            pass
    forget(path)


def ids(arg):
    return {int(float(x)) for x in arg.split(",") if x.strip()}


# ---------- the drawing as a picture, for jev ----------

def png_of(d, size=512):
    """Black strokes on white, at most size px across, as PNG bytes (standard library only)."""
    import base64, struct, zlib
    ss = [s for s in d.get("strokes", []) if s.get("p")]
    if not ss:
        return None
    pts = [q for s in ss for q in s["p"]]
    x0 = min(q[0] for q in pts) - 10; y0 = min(q[1] for q in pts) - 10
    x1 = max(q[0] for q in pts) + 10; y1 = max(q[1] for q in pts) + 10
    k = min(1.5, size / max(x1 - x0, y1 - y0, 1))
    W, H = max(int((x1 - x0) * k), 1), max(int((y1 - y0) * k), 1)
    px = bytearray(b"\xff" * (W * H))

    def dot(cx, cy, r):
        ri = int(r) + 1
        for yy in range(max(0, int(cy) - ri), min(H, int(cy) + ri + 1)):
            for xx in range(max(0, int(cx) - ri), min(W, int(cx) + ri + 1)):
                if (xx - cx) ** 2 + (yy - cy) ** 2 <= r * r:
                    px[yy * W + xx] = 0
    for s in ss:
        r = max(1.0, s.get("w", 3) * k / 2)
        p = [((q[0] - x0) * k, (q[1] - y0) * k) for q in s["p"]]
        dot(*p[0], r)
        for (ax, ay), (bx, by) in zip(p, p[1:]):
            n = max(1, int(max(abs(bx - ax), abs(by - ay))))
            for i in range(1, n + 1):
                dot(ax + (bx - ax) * i / n, ay + (by - ay) * i / n, r)
    raw = b"".join(b"\x00" + bytes(px[y * W:(y + 1) * W]) for y in range(H))

    def chunk(t, b):
        return struct.pack(">I", len(b)) + t + b + struct.pack(">I", zlib.crc32(t + b) & 0xffffffff)
    png = (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", W, H, 8, 0, 0, 0, 0))
           + chunk(b"IDAT", zlib.compress(raw, 9)) + chunk(b"IEND", b""))
    return base64.b64encode(png).decode()


# ---------- haiku: where should a drawing live? ----------

CLASSIFY_SCHEMA = {
    "type": "object",
    "properties": {
        "folder": {"type": "string"},
        "name": {"type": "string"},
        "why": {"type": "string"},
    },
    "required": ["folder", "name", "why"],
}


def claude_bin():
    for p in (shutil.which("claude"),
              os.path.join(HOME, ".local/share/mise/shims/claude"),
              os.path.join(HOME, ".local/share/mise/installs/claude/latest/claude")):
        if p and os.path.exists(p):
            return p
    return "claude"


def folders():
    """Note folders under Obsidian and Inkpad (up to depth 5), skipping asset/code/export folders."""
    skip_dirs = SKIP | {"Excalidraw", "Textbooks", "Content", "exports", "repo", "feedback", "Scripts"}
    found = []
    for root in ("/sdcard/Documents/Obsidian", INBOX):
        if not os.path.isdir(root):
            continue
        if root == INBOX:
            found.append(INBOX)
            continue
        for cur, dirs, files in os.walk(root):
            depth = cur[len(root):].count(os.sep)
            dirs[:] = sorted(
                d for d in dirs
                if not d.startswith((".", "_"))
                and d not in skip_dirs
                and not d.endswith("_export")
                and not os.path.exists(os.path.join(cur, d, ".git"))
            )
            if cur != root:
                found.append(cur)
            if depth >= 4:
                dirs[:] = []
            if len(found) > 180:
                return found
    return found


def folder_catalog(cands):
    """Candidate folders with a few sample filenames in each so Haiku sees existing structure & style."""
    rows = []
    for f in cands:
        try:
            items = [
                x for x in sorted(os.listdir(f))
                if not x.startswith((".", "_"))
                and not x.endswith(".svg")
                and os.path.isfile(os.path.join(f, x))
            ][:6]
        except OSError:
            items = []
        rows.append({"path": f, "files": items} if items else {"path": f})
    return rows


def pdf_text(pdf, page=1):
    if not pdf or not os.path.isfile(pdf):
        return ""
    parts = []
    try:
        head = subprocess.run(["pdftotext", "-f", "1", "-l", "2", "-q", pdf, "-"],
                              capture_output=True, text=True, timeout=8).stdout.strip()[:700]
        if head:
            parts.append(f"[pages 1-2]\n{head}")
    except Exception:
        pass
    if page and page > 2:
        try:
            cur = subprocess.run(["pdftotext", "-f", str(page), "-l", str(page), "-q", pdf, "-"],
                                 capture_output=True, text=True, timeout=8).stdout.strip()[:1200]
            if cur:
                parts.append(f"[current page {page}]\n{cur}")
        except Exception:
            pass
    return "\n\n".join(parts)


def slug(s):
    s = re.sub(r"[^\w\- ]+", "", s, flags=re.U).strip().lower()
    return re.sub(r"\s+", "-", s)[:60] or "drawing"


def valid_target_folder(folder, cands):
    """Allow an existing candidate folder, or a clean 1-level subfolder under an Obsidian course folder."""
    if not folder:
        return INBOX
    folder = os.path.normpath(folder)
    if folder in cands or folder == INBOX:
        return folder
    obs_root = "/sdcard/Documents/Obsidian"
    parent = os.path.dirname(folder)
    leaf = os.path.basename(folder)
    if (parent in cands and parent.startswith(obs_root + "/")
            and parent.count("/") >= obs_root.count("/") + 2
            and leaf and not leaf.startswith((".", "_"))
            and not re.search(r'[\\/:*?"<>|]', leaf)):
        return folder
    return INBOX


def ask_haiku_classify(prompt, has_images=False, src_path=""):
    me = os.path.abspath(__file__)
    cmd = [
        claude_bin(), "-p", prompt,
        "--model", "haiku",
        "--output-format", "json",
        "--json-schema", json.dumps(CLASSIFY_SCHEMA),
        "--no-session-persistence",
        "--strict-mcp-config",
        "--setting-sources", "",
    ]
    if has_images:
        allow = [f"Read(/{CACHE}/**)"]
        if src_path and os.path.exists(src_path):
            allow.append(f"Bash(python3 {me} crop:*)")
        cmd += ["--tools", "Read,Bash", "--allowedTools", *allow,
                "--permission-mode", "dontAsk", "--add-dir", CACHE, "--max-turns", "6"]
    else:
        cmd += ["--tools", "", "--max-turns", "2"]
    r = subprocess.run(cmd, capture_output=True, text=True, timeout=60, cwd=CACHE if os.path.isdir(CACHE) else HOME)
    d = json.loads(r.stdout)
    res = d.get("structured_output")
    if res is None:
        txt = d.get("result", "")
        mm = re.search(r"\{.*\}", txt, re.S)
        res = json.loads(mm.group(0) if mm else txt)
    return res


def classify(title, pdf, doc=None, src_path="", page=1):
    stamp = time.strftime("%Y-%m-%d")
    cands = folders()
    if INBOX not in cands:
        cands.append(INBOX)
    fallback = {"folder": INBOX, "name": f"{slug(title) if title else 'untitled'}-{stamp}",
                "why": "no clear match", "by": "fallback", "named": bool(title)}
    has_strokes = bool(doc and doc.get("strokes"))
    if not title and not pdf and not has_strokes:
        fallback["why"] = "haiku names it once there's something drawn"
        return fallback
    imgs = []
    if has_strokes:
        os.makedirs(CACHE, exist_ok=True)
        ov = os.path.join(CACHE, "classify.png")
        info = render_ink_png(doc, ov, max_dim=1400, grid=len(doc["strokes"]) > 30)
        if info:
            imgs.append(("Full drawing overview (with 0.0–1.0 x/y grid)", ov))
            if info["h"] > info["w"] * 1.4 or len(doc["strokes"]) > 150:
                top = os.path.join(CACHE, "classify-top.png")
                tinfo = render_ink_png(doc, top, frac=(0.0, 0.0, 1.0, 0.35), max_dim=1400, grid=False)
                if tinfo and not tinfo.get("empty"):
                    imgs.append(("Top third close-up (headings/exercises)", top))
    me = os.path.abspath(__file__)
    img_lines = ""
    if imgs:
        img_lines = "\nImages to inspect with Read:\n" + "\n".join(f"- {label}: {p}" for label, p in imgs) + "\n"
        if src_path and os.path.exists(src_path):
            img_lines += f"If handwriting is still small, zoom any region with: python3 {me} crop {shlex.quote(src_path)} <fx0> <fy0> <fx1> <fy1>\n"
    ctx = {
        "title": title,
        "current_file": os.path.basename(src_path) if src_path else "",
        "current_folder": os.path.dirname(src_path) if src_path else "",
        "pdf": os.path.basename(pdf) if pdf else "",
        "pdf_folder": os.path.dirname(pdf) if pdf else "",
        "pdf_page": page if pdf else 0,
        "pdf_text": pdf_text(pdf, page),
        "folders": folder_catalog(cands),
    }
    prompt = (
        "You organize and name a handwritten math/study note made in inkpad on a phone.\n"
        "1. Inspect the drawing image(s) (if provided) and read the headings, exercise numbers, formulas, and topics, "
        "along with the PDF open beside it (especially the current page) and the user's folder tree.\n"
        "2. Pick the most specific appropriate folder:\n"
        "   - Prefer a specific course/chapter/week/homework subfolder (e.g. 'Chapter 1', 'Week 12', 'HW2') over a generic parent folder.\n"
        "   - If a course folder uses Chapter/Week/HW subfolders (like 'Chapter 1') and this note clearly belongs to a different chapter/week (e.g. Chapter 3 exercises), "
        "you MAY output that new 1-level subfolder path under the course folder (e.g. '<course>/Chapter 3').\n"
        "   - Avoid vault roots ('/sdcard/Documents/Obsidian', '.../Base', '.../Shared') unless nothing fits; use "
        f'"{INBOX}" when no course matches.\n'
        "3. Pick a clear, specific filename matching the style of sibling files: lowercase words joined by '-', "
        "at most 6 words, no date, no extension (e.g. 'ch3-conditional-independence-exercises', 'ex-2-7-gamma-transform').\n"
        'Return JSON: {"folder": "<exact path>", "name": "<slug>", "why": "<at most 8 words>"}\n'
        + img_lines
        + "\nContext JSON:\n"
        + json.dumps(ctx, ensure_ascii=False)
    )
    try:
        res = ask_haiku_classify(prompt, has_images=bool(imgs), src_path=src_path)
        folder = valid_target_folder(res.get("folder", ""), cands)
        name = slug(res.get("name") or title or "untitled")
        return {"folder": folder, "name": f"{name}-{stamp}", "why": str(res.get("why", ""))[:80], "by": "haiku",
                "named": True}
    except Exception as e:
        fallback["why"] = "haiku: " + str(e)[:80]
        return fallback


def free_path(folder, name):
    p = os.path.join(folder, name + ".ink.json")
    i = 2
    while os.path.exists(p):
        p = os.path.join(folder, f"{name}-{i}.ink.json")
        i += 1
    return p


def new(title, pdf, page=1):
    c = classify(title, pdf, page=page)
    if not c["named"]:
        c["name"] = "untitled-" + time.strftime("%Y-%m-%d-%H%M%S")
    path = free_path(c["folder"], c["name"])
    # nothing is written yet: the file appears with the first stroke, so empty drawings never stay
    out({"ok": True, "path": path, "folder": c["folder"], "why": c["why"], "by": c["by"]}, "new")


def refile(path, title, pdf, auto=False, page=1):
    if not os.path.exists(path):
        out({"ok": False, "skip": True, "error": "gone"}, "refile")
        return
    d = read_doc(path)
    if auto and (d.get("named") or not d["strokes"]):
        out({"ok": False, "skip": True, "error": "nothing to do"}, "refile")  # named already, or still blank
        return
    title = title or d.get("title", "")
    c = classify(title, pdf or d.get("pdf", ""), doc=d, src_path=path, page=page)
    if not c["named"]:
        out({"ok": False, "error": c["why"]}, "refile")
        return
    dest = free_path(c["folder"], c["name"])
    with locked(path):
        d = read_doc(path)  # strokes drawn while haiku was thinking
        d["title"] = title
        d["named"] = True
        if pdf:
            d["pdf"] = pdf
        write_doc(dest, d)
        for old in (path, svg_path(path)):
            try:
                os.remove(old)
            except OSError:
                pass
    forget(path)
    note(dest)
    out({"ok": True, "path": dest, "old": path, "folder": c["folder"], "why": c["why"], "by": c["by"], "moved": True}, "refile")


# ---------- pdf pages ----------

def pdf(path):
    st = os.stat(path)
    key = hashlib.sha1(f"{path}:{st.st_mtime}:{st.st_size}".encode()).hexdigest()[:16]
    d = os.path.join(CACHE, key)
    os.makedirs(d, exist_ok=True)
    info = subprocess.run(["pdfinfo", path], capture_output=True, text=True, timeout=10).stdout
    n = int((re.search(r"^Pages:\s+(\d+)", info, re.M) or [0, 0])[1])
    m = re.search(r"^Page size:\s+([\d.]+) x ([\d.]+)", info, re.M)
    aspect = float(m[2]) / float(m[1]) if m else 1.414
    ready = os.path.join(d, "ready")
    done = int(open(ready).read() or 0) if os.path.exists(ready) else 0
    if done < n:
        for i in range(done + 1, min(n, done + 2) + 1):
            render_page(path, d, i)
        if done + 2 < n:
            subprocess.Popen([sys.executable, __file__, "_render", path, d, str(n)], stdout=subprocess.DEVNULL,
                             stderr=subprocess.DEVNULL, start_new_session=True)
    note(path)
    out({"ok": True, "dir": d, "n": n, "aspect": round(aspect, 4), "name": os.path.basename(path)})


def render_page(path, d, i, width=1300):
    base = os.path.join(d, f"tmp-{i}")
    subprocess.run(["pdftoppm", "-f", str(i), "-l", str(i), "-singlefile", "-png", "-scale-to", str(width),
                    path, base], capture_output=True, timeout=60)
    if os.path.exists(base + ".png"):
        os.replace(base + ".png", os.path.join(d, f"p-{i}.png"))
    with open(os.path.join(d, "ready.tmp"), "w") as f:
        f.write(str(i))
    os.replace(os.path.join(d, "ready.tmp"), os.path.join(d, "ready"))


def render_rest(path, d, n):
    lock = open(os.path.join(d, "render.lock"), "w")
    try:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
    except OSError:
        return  # another renderer already has this file
    ready = os.path.join(d, "ready")
    for i in range(int(open(ready).read() or 0) + 1, n + 1):
        render_page(path, d, i)


# ---------- recent files ----------

def recent_list():
    try:
        with open(RECENT) as f:
            return json.load(f)
    except (OSError, ValueError):
        return []


def save_recent(r):
    os.makedirs(STATE, exist_ok=True)
    with open(RECENT + ".tmp", "w") as f:
        json.dump(r[:30], f)
    os.replace(RECENT + ".tmp", RECENT)


def note(path):
    save_recent([{"p": path, "at": int(time.time())}] + [x for x in recent_list() if x["p"] != path])


def forget(path):
    save_recent([x for x in recent_list() if x["p"] != path])


def export(path, src=""):
    path = os.path.abspath(path)
    try:
        with open(EXPORTS) as f:
            items = json.load(f).get("items", [])
    except (OSError, ValueError, AttributeError):
        items = []
    st = os.stat(path)
    e = {"p": path, "n": re.sub(r"\.pdf$", "", os.path.basename(path), flags=re.I),
         "src": src.replace(HOME, "~"), "at": int(time.time()), "m": int(st.st_mtime * 1000)}
    items = [e] + [x for x in items if x.get("p") != path and os.path.exists(x.get("p", ""))]
    os.makedirs(STATE, exist_ok=True)
    with open(EXPORTS + ".tmp", "w") as f:
        json.dump({"last": e, "items": items[:12]}, f)
    os.replace(EXPORTS + ".tmp", EXPORTS)
    note(path)
    out({"ok": True, "path": path})


def unexport(path):
    try:
        with open(EXPORTS) as f:
            d = json.load(f)
    except (OSError, ValueError):
        return out({"ok": True})
    d["items"] = [x for x in d.get("items", []) if x.get("p") != path]
    with open(EXPORTS + ".tmp", "w") as f:
        json.dump(d, f)
    os.replace(EXPORTS + ".tmp", EXPORTS)
    out({"ok": True})


def recent():
    items = []
    for x in recent_list():
        if os.path.exists(x["p"]):
            name = os.path.basename(x["p"])
            items.append({"p": x["p"], "at": x["at"], "pdf": name.lower().endswith(".pdf"),
                          "n": re.sub(r"(\.ink\.json|\.pdf)$", "", name, flags=re.I),
                          "dir": os.path.dirname(x["p"]).replace(HOME, "~")})
    out({"items": items[:12]})


PICTURES = "/sdcard/Pictures/Inkpad"
EXPORT_DIR = os.path.join(INBOX, "exports")
# background, then the pen colours that need to change to stay readable on it
IMAGE_BGS = {"white": ("#ffffff", {"foreground": "#24292f", "yellow": "#9a6700"}),
             "paper": ("#fbf8f1", {"foreground": "#2b2b2b", "yellow": "#9a6700"}),
             "dark": ("#0d1117", {"foreground": "#e6edf3"}),
             "none": (None, {})}


def image_svg(d, bg="white", pad=24):
    fill, over = IMAGE_BGS.get(bg, IMAGE_BGS["white"])
    cols = dict(SVG_COLORS, **over)
    ss = [s for s in d["strokes"] if s.get("p")]
    if not ss:
        raise ValueError("the drawing is empty")
    x0 = min(q[0] - s.get("w", 3) for s in ss for q in s["p"]) - pad
    y0 = min(q[1] - s.get("w", 3) for s in ss for q in s["p"]) - pad
    x1 = max(q[0] + s.get("w", 3) for s in ss for q in s["p"]) + pad
    y1 = max(q[1] + s.get("w", 3) for s in ss for q in s["p"]) + pad
    w, h = x1 - x0, y1 - y0
    parts = [f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="{x0:.1f} {y0:.1f} {w:.1f} {h:.1f}" '
             f'width="{w:.0f}" height="{h:.0f}" fill="none" stroke-linecap="round" stroke-linejoin="round">']
    if fill:
        parts.append(f'<rect x="{x0:.1f}" y="{y0:.1f}" width="{w:.1f}" height="{h:.1f}" fill="{fill}"/>')
    for s in ss:
        p, col, sw = s["p"], cols.get(s.get("c"), cols["foreground"]), s.get("w", 3)
        o = stroke_outline(p, sw)
        if o:
            dd = "M" + " L".join(f"{q[0]} {q[1]}" for q in o) + " Z"
            parts.append(f'<path d="{dd}" fill="{col}"/>')
        else:
            parts.append(f'<circle cx="{p[0][0]}" cy="{p[0][1]}" r="{sw / 2 + 0.5}" fill="{col}"/>')
    parts.append("</svg>")
    return "\n".join(parts)


def image(path, fmt, bg="white", scale=2.0, share=False):
    fmt = fmt.lower()
    if fmt not in ("png", "pdf", "svg"):
        raise ValueError(f"unknown format {fmt}")
    d = read_doc(path)
    svg = image_svg(d, bg)
    name = re.sub(r"\.ink\.json$", "", os.path.basename(path))
    folder = PICTURES if fmt == "png" else EXPORT_DIR
    os.makedirs(folder, exist_ok=True)
    dest = os.path.join(folder, f"{name}.{fmt}")
    tmp = os.path.join(CACHE, f"export-{os.getpid()}.svg")
    os.makedirs(CACHE, exist_ok=True)
    with open(tmp, "w") as f:
        f.write(svg)
    try:
        if fmt == "svg":
            shutil.copyfile(tmp, dest)
        else:
            part = os.path.join(CACHE, f"export-{os.getpid()}.{fmt}")
            args = ["rsvg-convert", "-f", fmt, "-o", part]
            if fmt == "png":
                args += ["-z", str(max(0.5, min(float(scale), 6)))]
            r = subprocess.run(args + [tmp], capture_output=True, text=True, timeout=60)
            if r.returncode != 0:
                raise RuntimeError((r.stderr or "rsvg-convert failed").strip())
            shutil.copyfile(part, dest)  # Android's media folders refuse odd names, so no rename in place
            os.remove(part)
    finally:
        try:
            os.remove(tmp)
        except OSError:
            pass
    if share:
        subprocess.Popen(["omalauncher", "share", dest], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    out({"ok": True, "path": dest, "fmt": fmt, "shared": share}, "image")


def feedback(path, pdf_path, page, question, speak, view=""):
    """Short feedback from Neon (via agy) on what's showing: viewport crop + overview + zoom tool + PDF page text."""
    d = read_doc(path) if path else {"strokes": []}
    ptxt = ""
    if pdf_path and os.path.isfile(pdf_path):
        try:
            ptxt = subprocess.run(["pdftotext", "-f", str(page), "-l", str(page), "-q", pdf_path, "-"],
                                  capture_output=True, text=True, timeout=8).stdout[:2500]
        except Exception:
            pass
    shot = ""
    view_shot = ""
    ov_info = None
    if d.get("strokes"):
        os.makedirs(CACHE, exist_ok=True)
        shot = os.path.join(CACHE, "feedback.png")
        ov_info = render_ink_png(d, shot, max_dim=1400, grid=len(d["strokes"]) > 30)
        if view:
            try:
                vbox = tuple(float(v) for v in view.split(","))
                if len(vbox) == 4:
                    vs = os.path.join(CACHE, "feedback-view.png")
                    vinfo = render_ink_png(d, vs, box=vbox, max_dim=1600, grid=False)
                    if vinfo and not vinfo.get("empty"):
                        view_shot = vs
            except ValueError:
                pass
    # each note keeps its own conversation: the last questions and answers go with the next one
    key = hashlib.sha1((path or pdf_path or "none").encode()).hexdigest()[:12]
    hf = os.path.join(STATE, "fb-" + key + ".json")
    try:
        hist = json.load(open(hf))
    except Exception:
        hist = []
    past = "".join(f"Q: {h['q']}\nA: {h['a']}\n" for h in hist[-12:])
    me = os.path.abspath(__file__)
    ask_py = os.path.join(os.path.dirname(me), "ask.py")
    img_note = ""
    if view_shot and shot:
        img_note = (
            f"Current zoomed viewport (what the user is looking at right now): {view_shot} — read this first with read_file.\n"
            f"Full drawing overview (with 0.0–1.0 x/y coordinate grid): {shot}.\n"
        )
    elif shot:
        img_note = f"The drawing overview (with 0.0–1.0 x/y coordinate grid) is at {shot}: inspect it with read_file.\n"
    else:
        img_note = "Nothing is drawn yet.\n"
    zoom_note = ""
    if path and os.path.exists(path):
        zoom_note += (
            f"If any handwriting is small or cut off, zoom into any region of the drawing with:\n"
            f"  python3 {me} crop {shlex.quote(path)} <fx0> <fy0> <fx1> <fy1>\n"
            f"(normalized 0.0–1.0 coordinates from the overview grid, or `--strip K/N` e.g. `--strip 3/5`), "
            f"then open the printed PNG path with read_file.\n"
        )
    if pdf_path and os.path.isfile(pdf_path):
        zoom_note += (
            f"To inspect or zoom into a PDF page visually, run:\n"
            f"  python3 {me} crop {shlex.quote(pdf_path)} --page {page} [<fx0> <fy0> <fx1> <fy1>]\n"
        )
    prompt = (
        "You give quick spoken-style feedback on handwritten notes on a phone. Be brief: at most two short "
        "sentences, plain words, no markdown, no lists, no preamble. Answer only what was asked; if something "
        "looks wrong, say what and why in a few words. If asked nothing specific, give the single most useful "
        "remark. Reply with only the feedback text.\n\n"
        + img_note
        + zoom_note
        + (f"Text of the PDF page beside it (page {page}):\n{ptxt}\n" if ptxt else "")
        + (f"\nEarlier in this conversation about the same note:\n{past}" if past else "")
        + f"\nQuestion: {question}")
    add_dirs = [CACHE]
    for p in (path, pdf_path):
        if p:
            parent = os.path.dirname(os.path.abspath(p))
            if os.path.isdir(parent) and parent not in add_dirs:
                add_dirs.append(parent)
    cmd = [agy_bin(), "-p", prompt,
           "--model", AGY_MODEL,
           "--dangerously-skip-permissions",
           "--disable-slash-commands",
           "--output-format", "text"]
    for ad in add_dirs:
        cmd += ["--add-dir", ad]
    try:
        r = subprocess.run(cmd, capture_output=True, text=True, timeout=120, cwd=CACHE)
        res = {"say": r.stdout.strip() or r.stderr.strip()[:200]}
    except Exception as e:
        res = {"say": "feedback failed: " + str(e)[:80]}
    say = " ".join(str(res.get("say", "")).split())[:400] or "I couldn't tell."
    if not say.startswith("feedback failed"):
        try:
            os.makedirs(STATE, exist_ok=True)
            json.dump((hist + [{"q": question, "a": say}])[-30:], open(hf, "w"), ensure_ascii=False)
        except Exception:
            pass
    out({"ok": True, "text": say}, "feedback")
    if speak:
        subprocess.run([os.path.expanduser("~/.local/bin/speak"), say], timeout=60)


def main():
    a = sys.argv[1:]
    cmd = a.pop(0) if a else ""
    try:
        if cmd == "new":
            new(opt(a, "--title"), opt(a, "--context"), int(opt(a, "--page", "1") or 1))
        elif cmd == "refile":
            path = a.pop(0)
            auto = "--auto" in a
            if auto:
                a.remove("--auto")
            refile(path, opt(a, "--title"), opt(a, "--context"), auto, int(opt(a, "--page", "1") or 1))
        elif cmd == "load":
            d = read_doc(a[0])
            ss = d["strokes"]
            eps = 0.10 if len(ss) <= 2000 else 0.18 if len(ss) <= 4000 else 0.28
            loaded = []
            for s in ss:
                p = s.get("p", [])
                o = stroke_outline(p, s.get("w", 3), eps) if len(p) > 1 else None
                b = s.get("b")
                if not b and p:
                    b = [min(q[0] for q in p), min(q[1] for q in p), max(q[0] for q in p), max(q[1] for q in p)]
                loaded.append({**s, "b": b or [0, 0, 0, 0], "o": o})
            chunks = []
            for i in range(0, len(loaded), 200):
                cs = loaded[i:i + 200]
                cb = [min(s["b"][0] for s in cs), min(s["b"][1] for s in cs),
                      max(s["b"][2] for s in cs), max(s["b"][3] for s in cs)]
                chunks.append({"b": cb, "s": cs})
            out({"ok": True, "path": a[0], "title": d.get("title", ""), "chunks": chunks})
        elif cmd == "sync":
            path = a[0]
            with locked(path):
                d = read_doc(path)
                if d["strokes"]:
                    d.setdefault("created", int(time.time()))
                    d["modified"] = int(time.time())
                    write_doc(path, d)
            out({"ok": True, "path": path, "n": len(d["strokes"])}, "save")
        elif cmd == "add":
            s = json.loads(a[1])
            change(a[0], lambda d: d["strokes"].append(s))
        elif cmd == "del":
            gone = ids(a[1])
            change(a[0], lambda d: d.__setitem__("strokes", [s for s in d["strokes"] if int(s["id"]) not in gone]))
        elif cmd == "move":
            moved, dx, dy = ids(a[1]), float(a[2]), float(a[3])

            def mv(d):
                for s in d["strokes"]:
                    if int(s["id"]) in moved:
                        s["p"] = [[round(q[0] + dx, 1), round(q[1] + dy, 1)] for q in s["p"]]
                        b = s.get("b")
                        if b:
                            s["b"] = [b[0] + dx, b[1] + dy, b[2] + dx, b[3] + dy]
            change(a[0], mv)
        elif cmd == "rm":
            with locked(a[0]):
                remove_files(a[0])
            out({"ok": True})
        elif cmd == "clear":
            change(a[0], lambda d: d.__setitem__("strokes", []))
        elif cmd == "pdf":
            pdf(a[0])
        elif cmd == "_render":
            render_rest(a[0], a[1], int(a[2]))
        elif cmd == "recent":
            recent()
        elif cmd == "export":
            export(a[0], a[1] if len(a) > 1 else "")
        elif cmd == "image":
            image(a[0], a[1] if len(a) > 1 else "png", opt(a, "--bg", "white"), float(opt(a, "--scale", "2") or 2),
                  "--share" in a)
        elif cmd == "crop":
            path = a.pop(0)
            size = int(opt(a, "--size", "1800") or 1800)
            page = int(opt(a, "--page", "1") or 1)
            grid = "--grid" in a
            if grid:
                a.remove("--grid")
            strip = opt(a, "--strip")
            box_s = opt(a, "--box")
            if strip:
                crop_cmd(path, frac=strip_frac(strip), size=size, grid=grid, page=page)
            elif box_s:
                crop_cmd(path, box=tuple(float(v) for v in box_s.split(",")), size=size, grid=grid, page=page)
            elif len(a) >= 4:
                crop_cmd(path, frac=(float(a[0]), float(a[1]), float(a[2]), float(a[3])), size=size, grid=grid, page=page)
            elif len(a) == 1 and "," in a[0]:
                crop_cmd(path, frac=tuple(float(v) for v in a[0].split(",")), size=size, grid=grid, page=page)
            else:
                crop_cmd(path, size=size, grid=not path.lower().endswith(".pdf"), page=page)
        elif cmd == "feedback":
            speak = "--speak" in a
            if speak:
                a.remove("--speak")
            view = opt(a, "--view")
            feedback(a[0], a[1], int(a[2] or 1), " ".join(a[3:]), speak, view)
        elif cmd == "unexport":
            unexport(a[0])
        elif cmd == "touch":
            note(a[0])
            out({"ok": True})
        else:
            print(__doc__)
            sys.exit(2)
    except Exception as e:
        out({"ok": False, "error": str(e)[:200]}, cmd if cmd in ("new", "refile", "image", "feedback", "save") else None)


if __name__ == "__main__":
    main()
