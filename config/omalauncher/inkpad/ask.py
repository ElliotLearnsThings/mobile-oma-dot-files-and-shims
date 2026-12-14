#!/usr/bin/env python3
"""Ask Gemini 4 Neon (via agy) to find notes for the inkpad face's open… dialog.

  ask.py "<query>" [--phone] [--context <pdf>]     runs in the background; writes ~/.cache/inkpad/ask.json
  ask.py look <file> [--page N] [--crop fx0,fy0,fx1,fy1] [--strip K/N]
                                                   a drawing (.ink.json/.svg) or PDF page (or zoomed region) as a PNG,
                                                   for the agent to read with read_file; prints the PNG's path
  ask.py text <file.pdf> [--pages A-B]             a PDF's text, page by page
  ask.py pdfgrep <regex> [folder]                  search inside every PDF under the allowed folders
  ask.py rename <path> <new-name>                  rename a note (keeps the extension; an .ink.json's .svg too)
  ask.py index                                     update the mirror of the shared phone folders (see --phone)

The agent sees only ALLOWED below; look/text/pdfgrep/rename refuse anything outside them. With --phone it
also searches the phone folders shared with the launcher, through a mirror in ~/.cache/inkpad/phone
(notes as they are, PDFs as text), brought up to date before each question.
"""
import hashlib, json, os, re, shutil, subprocess, sys, time

HOME = os.path.expanduser("~")
HERE = os.path.dirname(os.path.abspath(__file__))
ME = os.path.abspath(__file__)
# where the agent may look: the Obsidian vaults, inkpad's drawings and nvim's md2pdf exports
ALLOWED = ["/sdcard/Documents/Obsidian", "/sdcard/Documents/Inkpad", "/sdcard/Documents/md2pdf"]
# where it may rename: notes only, not exports
RENAMABLE = ["/sdcard/Documents/Obsidian", "/sdcard/Documents/Inkpad"]
CACHE = os.path.join(HOME, ".cache/inkpad")
LOOK = os.path.join(CACHE, "look")
PHONE = os.path.join(CACHE, "phone")       # a searchable mirror of the phone folders shared with the launcher
PHONE_PDF = os.path.join(CACHE, "phone-pdf")  # originals of mirrored PDFs, fetched when the agent looks at one
MIRROR_EXTS = (".md", ".txt", ".svg", ".png", ".jpg", ".jpeg", ".webp", ".csv", ".tex", ".m", ".py")
TEXTS = os.path.join(CACHE, "pdftext")
OUT = os.path.join(CACHE, "ask.json")
SKIP_DIRS = {".obsidian", ".trash", ".git", "node_modules"}


def inside(path, roots):
    rp = os.path.realpath(os.path.expanduser(path))
    return any(rp == r or rp.startswith(r.rstrip("/") + "/") for r in map(os.path.realpath, roots))


def need(path, roots=None):
    roots = roots or (ALLOWED + [PHONE])
    if not inside(path, roots):
        sys.exit(f"refused: {path} is outside the allowed folders ({', '.join(roots)})")
    if not os.path.exists(path):
        sys.exit(f"no such file: {path}")


# ---------- tools for the agent ----------

def phone_of(path):
    """A mirror path as the phone path it stands for (phone:<folder>/<path>), or None."""
    rp = os.path.realpath(path)
    if not rp.startswith(PHONE + "/"):
        return None
    rel = rp[len(PHONE) + 1:]
    return "phone:" + re.sub(r"\.pdf\.txt$", ".pdf", rel, flags=re.I)


def readable(p):
    """/sdcard shows files other apps wrote (stat works) but won't open them: only those Linux wrote."""
    try:
        with open(p, "rb") as f:
            f.read(1)
        return True
    except OSError:
        return False


def original(path):
    """A mirrored PDF's text (x.pdf.txt) -> the PDF itself, copied from the phone."""
    ph = phone_of(path)
    if not ph or not ph.lower().endswith(".pdf"):
        return path
    rel = ph[len("phone:"):]
    dest = os.path.join(PHONE_PDF, rel)
    if not os.path.exists(dest) or os.path.getmtime(dest) < os.path.getmtime(path) - 5:
        os.makedirs(os.path.dirname(dest), exist_ok=True)
        subprocess.run(["omalauncher", "get", rel, os.path.dirname(dest) + "/"], capture_output=True, timeout=120)
    if not os.path.exists(dest):
        sys.exit(f"couldn't copy {rel} from the phone")
    return dest


def look(path, page=1, crop="", strip="", size=0):
    need(path)
    path = original(path)
    os.makedirs(LOOK, exist_ok=True)
    sys.path.insert(0, HERE)
    import ink
    frac = None
    if strip:
        frac = ink.strip_frac(strip)
    elif crop:
        vals = [float(v) for v in crop.split(",")]
        if len(vals) != 4:
            sys.exit("bad --crop (expected fx0,fy0,fx1,fy1 in 0..1)")
        frac = tuple(vals)
    max_dim = size or (1800 if frac else 1400)
    st = os.stat(path)
    key = hashlib.sha1(f"{path}:{st.st_mtime}:{page}:{frac}:{max_dim}".encode()).hexdigest()[:14]
    dest = os.path.join(LOOK, key + ".png")
    if not os.path.exists(dest):
        low = path.lower()
        if low.endswith(".ink.json"):
            doc = ink.read_doc(path)
            if not doc.get("strokes"):
                sys.exit("the drawing is empty")
            info = ink.render_ink_png(doc, dest, frac=frac, max_dim=max_dim,
                                      grid=(frac is None and len(doc["strokes"]) > 30))
            if not info or info.get("empty"):
                sys.exit("empty region (no strokes in that crop)")
        elif low.endswith(".svg"):
            if frac:
                raw = open(path, errors="replace").read()
                m = re.search(r'viewBox="([^"]+)"', raw)
                if m:
                    vb = [float(v) for v in re.split(r"[,\s]+", m[1].strip())[:4]]
                    a, b, c, e = frac
                    nx0, ny0 = vb[0] + a * vb[2], vb[1] + b * vb[3]
                    nw, nh = max((c - a) * vb[2], 1.0), max((e - b) * vb[3], 1.0)
                    cropped = re.sub(r'viewBox="[^"]+"', f'viewBox="{nx0:.1f} {ny0:.1f} {nw:.1f} {nh:.1f}"', raw, count=1)
                    cropped = re.sub(r'\b(width|height)="[^"]*"', "", cropped, count=2)
                    tmp = dest + ".tmp.svg"
                    open(tmp, "w").write(cropped)
                    try:
                        subprocess.run(["rsvg-convert", "-b", "white", "-w", str(max_dim), "-o", dest, tmp], check=True, timeout=60)
                    finally:
                        if os.path.exists(tmp):
                            os.remove(tmp)
                else:
                    subprocess.run(["rsvg-convert", "-b", "white", "-w", str(max_dim), "-o", dest, path], check=True, timeout=60)
            else:
                subprocess.run(["rsvg-convert", "-b", "white", "-w", str(max_dim), "-o", dest, path], check=True, timeout=60)
        elif low.endswith(".pdf"):
            ink.pdf_crop_png(path, dest, page=page, frac=frac, max_dim=max_dim)
        elif low.endswith((".png", ".jpg", ".jpeg", ".webp")):
            print(path)  # inspect directly with read_file
            return
        else:
            sys.exit("look takes .ink.json, .svg, .pdf or an image")
    print(dest)
    print("now inspect that PNG with read_file")


def pdf_pages(path):
    """The PDF's text, one string per page, cached by mtime."""
    if path.lower().endswith(".pdf.txt"):
        return open(path, errors="replace").read().split("\f")
    st = os.stat(path)
    os.makedirs(TEXTS, exist_ok=True)
    c = os.path.join(TEXTS, hashlib.sha1(f"{path}:{st.st_mtime}:{st.st_size}".encode()).hexdigest()[:16] + ".txt")
    if not os.path.exists(c):
        r = subprocess.run(["pdftotext", "-q", "-layout", path, "-"], capture_output=True, text=True, timeout=60)
        with open(c, "w") as f:
            f.write(r.stdout)
    return open(c).read().split("\f")


def text(path, pages=""):
    need(path)
    pp = pdf_pages(path)
    a, b = 1, min(len(pp), 3)
    if pages:
        m = re.match(r"(\d+)(?:-(\d+))?", pages)
        a = int(m[1]); b = int(m[2] or m[1])
    for i in range(a, min(b, len(pp)) + 1):
        print(f"── page {i} of {len(pp)} ──")
        print(pp[i - 1].strip()[:4000])


def pdfs(roots):
    for root in roots:
        for cur, dirs, files in os.walk(root):
            dirs[:] = [d for d in dirs if d not in SKIP_DIRS]
            for f in files:
                if f.lower().endswith((".pdf", ".pdf.txt")):
                    yield os.path.join(cur, f)


def pdfgrep(rx, folder=""):
    roots = [folder] if folder else ALLOWED + ([PHONE] if os.environ.get("INKPAD_PHONE") else [])
    if folder:
        need(folder)
    pat = re.compile(rx, re.I)
    hits = 0
    for p in pdfs([r for r in roots if os.path.isdir(r)]):
        try:
            pages = pdf_pages(p)
        except Exception:
            continue
        shown = 0
        for i, pg in enumerate(pages, 1):
            for line in pg.splitlines():
                if pat.search(line):
                    print(f"{p}:p{i}: {line.strip()[:160]}")
                    hits += 1; shown += 1
                    break  # one line per page is enough
            if shown >= 4:
                print(f"{p}: … more pages match")
                break
        if hits > 80:
            print("… stopping at 80 matches; narrow the search")
            return
    if not hits:
        print("no PDF matches")


def rename(path, new):
    need(path, RENAMABLE)
    folder, base = os.path.split(path)
    ext = next((e for e in (".ink.json", ".excalidraw.md") if base.endswith(e)), os.path.splitext(base)[1])
    new = re.sub(r'[\\/:*?"<>|]+', "", new).strip()
    for e in (ext, ".ink.json", ".pdf", ".md", ".svg"):
        if new.lower().endswith(e.lower()):
            new = new[:-len(e)]
    if not new:
        sys.exit("the new name is empty")
    dest = os.path.join(folder, new + ext)
    if os.path.exists(dest):
        sys.exit(f"refused: {dest} already exists")
    os.rename(path, dest)
    if ext == ".ink.json":
        sv = path[:-len(ext)] + ".svg"
        if os.path.exists(sv):
            os.rename(sv, dest[:-len(ext)] + ".svg")
        # inkpad leaves untitled drawings for jev to name: a name given here counts as named
        try:
            d = json.load(open(dest)); d["named"] = True
            json.dump(d, open(dest, "w"), separators=(",", ":"))
        except Exception:
            pass
    log = os.path.join(CACHE, "renamed.jsonl")
    with open(log, "a") as f:
        f.write(json.dumps({"old": path, "new": dest, "at": int(time.time())}) + "\n")
    print(f"renamed: {path} -> {dest}")


# ---------- the phone mirror ----------

def phone_ls(rel):
    r = subprocess.run(["omalauncher", "ls", rel], capture_output=True, text=True, timeout=30)
    try:
        return json.loads(r.stdout or "[]")
    except ValueError:
        return []


def index(progress=None):
    """Mirror the shared phone folders into PHONE: notes and pictures as they are, PDFs as their text
    (pages split by form feeds). Only what changed (size or time) is copied again; what's gone is removed."""
    r = subprocess.run(["omalauncher", "folders"], capture_output=True, text=True, timeout=30)
    try:
        folders = [f["name"] for f in json.loads(r.stdout or "[]")]
    except ValueError:
        folders = []
    man_p = os.path.join(PHONE, ".manifest.json")
    try:
        man = json.load(open(man_p))
    except (OSError, ValueError):
        man = {}
    seen, todo = set(), []

    def walk(rel, depth=0):
        for e in phone_ls(rel):
            n = e.get("name", "")
            q = rel + "/" + n
            if e.get("dir"):
                if n in SKIP_DIRS or n.startswith(".") or depth > 8:
                    continue
                walk(q, depth + 1)
            else:
                low = n.lower()
                if low.endswith(".pdf") and e.get("size", 0) < 80_000_000 or low.endswith(MIRROR_EXTS) and e.get("size", 0) < 20_000_000:
                    seen.add(q)
                    sig = f'{e.get("size")}:{e.get("modified")}'
                    if man.get(q) != sig:
                        todo.append((q, sig))
    for f in folders:
        walk(f)
    tmp = os.path.join(CACHE, "phone-tmp")
    for i, (q, sig) in enumerate(todo):
        if progress:
            progress(f"reading phone files {i + 1}/{len(todo)}")
        os.makedirs(tmp, exist_ok=True)
        r = subprocess.run(["omalauncher", "get", q, tmp + "/"], capture_output=True, text=True, timeout=180)
        got = os.path.join(tmp, os.path.basename(q))
        if not os.path.exists(got):
            continue
        dest = os.path.join(PHONE, q)
        os.makedirs(os.path.dirname(dest), exist_ok=True)
        if q.lower().endswith(".pdf"):
            t = subprocess.run(["pdftotext", "-q", "-layout", got, "-"], capture_output=True, text=True, timeout=120)
            with open(dest + ".txt", "w") as f:
                f.write(t.stdout)
            pdf_copy = os.path.join(PHONE_PDF, q)  # keep the original too: look needs it, and it's already here
            os.makedirs(os.path.dirname(pdf_copy), exist_ok=True)
            shutil.move(got, pdf_copy)
        else:
            shutil.move(got, dest)
        man[q] = sig
        if i % 10 == 9:
            json.dump(man, open(man_p, "w"))
    for q in [q for q in man if q not in seen]:
        for f in (os.path.join(PHONE, q), os.path.join(PHONE, q) + ".txt", os.path.join(PHONE_PDF, q)):
            if os.path.exists(f):
                os.remove(f)
        del man[q]
    os.makedirs(PHONE, exist_ok=True)
    json.dump(man, open(man_p, "w"))
    return len(todo), len(seen)


# ---------- the agent ----------

def system_prompt(phone, may_rename):
    py = f"python3 {ME}"
    s = f"""You find notes for the user of inkpad, a handwriting and PDF app on their phone. Answer in English, briefly.

Allowed folders (the only places you may look; never read or list anything else):
{chr(10).join('- ' + a for a in ALLOWED + ([PHONE + " (the phone mirror, below)"] if phone else []))}
/sdcard/Documents/Obsidian holds Obsidian vaults (Base, Shared): course folders such as "Partial Differential Equations/Chapter 4" with .md notes, PDFs and textbooks. Skip .obsidian and .trash folders.

Kinds of notes:
- .md: Obsidian notes. Use Grep and Glob, and Read them.
- .pdf: lecture notes, textbooks, homework. Grep can't see inside them. To search their text run `{py} pdfgrep '<regex>' [folder]`; to read one run `{py} text '<file.pdf>' --pages 1-3`.
- .ink.json (+ an .svg twin): inkpad handwriting. It holds strokes, no text, so its name and folder are the only text clues. To see a drawing, or a PDF page, run `{py} look '<file>' [--page N]`. It prints a PNG path; inspect that PNG with read_file. Long drawings include a 0.0–1.0 x/y coordinate grid on the overview: if handwriting is small or dense, zoom into any region with `{py} look '<file>' --crop fx0,fy0,fx1,fy1` (e.g. `--crop 0,0.6,0.7,0.9`) or slice a tall note with `--strip K/N` (e.g. `--strip 3/5`), and `--page N --crop fx0,fy0,fx1,fy1` works on PDFs too. Look at a few likely drawings (at most 6), chosen by name, folder and date. Don't look at every one.
- .excalidraw.md: Excalidraw drawings in Obsidian.

Use Glob first (e.g. `/sdcard/Documents/Obsidian/**/*.pdf`) to see what exists. Quote paths with spaces. Run each command on its own (no pipes, no &&): only the commands above are allowed.
"""
    if may_rename:
        s += f"""
Renaming: the user asked you to rename. Rename only what they asked for, with `{py} rename '<path>' '<new name>'` (no extension; it keeps it). Pick short, descriptive names in the style of the files next to it (inkpad drawings: lowercase words joined by '-', ending in the date the file already has, e.g. heat-equation-separation-2026-12-09). Look at a drawing before naming it. Renaming works only in {' and '.join(RENAMABLE)}. List each rename in "renamed".
"""
    else:
        s += "\nDon't rename or change any file.\n"
    if phone:
        s += f"""
Phone files: the user lets you search the phone's own files too. Linux can't see most files in /sdcard (only those it wrote itself): the Obsidian vault's .md notes and PDFs are mirrored for you in {PHONE}/<phone folder>/… (for example {PHONE}/Documents/Obsidian/Base/…), so search there first. In the mirror .md files are copies and every PDF is <name>.pdf.txt, its text with pages split by form feeds: Grep and Read those, use pdfgrep and text on them, and look '<the .pdf.txt>' --page N to see a page. Report mirror files by their mirror path (x.pdf.txt for a PDF); they're turned into phone paths for opening. Don't mention the mirror in "why" or "answer": to the user these are simply their files. Mirror files can't be renamed (the phone's copy stays as it is): say so if asked.
"""
    s += """
Finish with ONLY a single raw JSON object (no markdown fences, no extra prose) matching:
{"answer": "<1-2 sentences>", "files": [{"p": "<exact absolute path on disk>", "why": "<short reason, with page for PDFs>"}], "renamed": [{"old": "<old>", "new": "<new>"}]}
List at most 8 best matches in "files" (best first); leave out files you didn't check. Omit or leave "renamed" empty unless you renamed files."""
    return s


SCHEMA = {"type": "object", "properties": {
    "answer": {"type": "string"},
    "files": {"type": "array", "items": {"type": "object", "properties": {
        "p": {"type": "string"}, "why": {"type": "string"}}, "required": ["p", "why"]}},
    "renamed": {"type": "array", "items": {"type": "object", "properties": {
        "old": {"type": "string"}, "new": {"type": "string"}}, "required": ["old", "new"]}}},
    "required": ["answer", "files"]}


def obsidian_url(p):
    """Notes inkpad can't show (.md, pictures) open in Obsidian; PDFs and drawings open in inkpad."""
    if p.lower().endswith((".pdf", ".ink.json")):
        return ""
    rel = p[len("phone:"):] if p.startswith("phone:") else p.replace("/sdcard/", "", 1)
    m = re.match(r"Documents/Obsidian/([^/]+)/(.+)$", rel)
    if not m:
        return ""
    from urllib.parse import quote
    f = re.sub(r"\.md$", "", m[2])
    return f"obsidian://open?vault={quote(m[1])}&file={quote(f)}"


def write(obj):
    obj["t"] = round(time.time(), 3)
    os.makedirs(CACHE, exist_ok=True)
    with open(OUT + ".tmp", "w") as f:
        json.dump(obj, f, ensure_ascii=False)
    os.replace(OUT + ".tmp", OUT)


AGY_MODEL = "gemini-4-neon-medium"


def agy_bin():
    for p in (shutil.which("agy"),
              os.path.join(HOME, ".local/share/mise/shims/agy"),
              os.path.join(HOME, ".local/share/mise/installs/antigravity-cli/latest/agy")):
        if p and os.path.exists(p):
            return p
    return "agy"


def ask(query, phone=False, context=""):
    may_rename = bool(re.search(r"\b(re)?nam(e|es|ing)\b|\brename", query, re.I))
    write({"state": "busy", "q": query, "files": [], "answer": ""})
    roots = ALLOWED + [LOOK] + ([PHONE] if phone else [])
    env = dict(os.environ)
    env.pop("INKPAD_PHONE", None)
    if phone:
        env["INKPAD_PHONE"] = "1"
        try:
            index(lambda m: write({"state": "busy", "q": query, "files": [], "answer": m}))
        except Exception as e:
            write({"state": "busy", "q": query, "files": [], "answer": f"phone files: {e}"[:200]})
        write({"state": "busy", "q": query, "files": [], "answer": ""})
    prompt = system_prompt(phone, may_rename) + "\n\nUser request: " + query
    if context:
        prompt += f"\n\n(Open beside it right now: {context})"
    os.makedirs(LOOK, exist_ok=True)
    cmd = [agy_bin(), "-p", prompt,
           "--model", AGY_MODEL,
           "--dangerously-skip-permissions",
           "--disable-slash-commands",
           "--output-format", "json"]
    for d_dir in roots:
        if os.path.isdir(d_dir):
            cmd += ["--add-dir", d_dir]
    t0 = time.time()
    try:
        r = subprocess.run(cmd, capture_output=True, text=True, timeout=240, cwd=ALLOWED[0], env=env)
        d = json.loads(r.stdout)
        txt = d.get("response") or d.get("result") or ""
        cleaned = re.sub(r"^```(?:json)?\s*|\s*```$", "", txt.strip(), flags=re.S)
        m = re.search(r"\{.*\}", cleaned, re.S)
        res = json.loads(m.group(0)) if m else {"answer": txt[:400], "files": []}
        files, have = [], set()
        for f in res.get("files", []):
            p = f.get("p", "")
            if not os.path.exists(p) or not inside(p, roots):
                continue
            ph = phone_of(p)
            if ph:  # a file Linux can see itself opens from there, the rest is copied from the phone
                real = "/sdcard/" + ph[len("phone:"):]
                p = real if readable(real) else ph
            if p in have:
                continue
            have.add(p)
            name = p.split("/")[-1]
            shown = "/".join(p.split("/")[:-1]).replace("/sdcard/Documents/", "").replace("phone:", "📱 ")
            local = os.path.join(PHONE_PDF, p[len("phone:"):]) if p.startswith("phone:") else ""
            if p.startswith("phone:") and p.lower().endswith(".pdf") and os.path.exists(local):
                p = local  # the index already copied it: open that
            files.append({"url": obsidian_url(p), "p": p, "why": f.get("why", "")[:120], "n": name, "phone": p.startswith("phone:"),
                          "dir": shown})
        write({"state": "done", "q": query, "answer": res.get("answer", ""), "files": files,
               "renamed": res.get("renamed", []), "secs": round(time.time() - t0),
               "cost": round(d.get("total_cost_usd", 0), 4)})
    except subprocess.TimeoutExpired:
        write({"state": "error", "q": query, "answer": "Neon took too long (4 min)", "files": []})
    except Exception as e:
        err = (locals().get("r") and (r.stderr or r.stdout)[-300:]) or str(e)
        write({"state": "error", "q": query, "answer": f"couldn't ask Neon: {err}", "files": []})


def main():
    a = sys.argv[1:]
    if not a:
        print(__doc__); sys.exit(2)

    def opt(name, default=""):
        if name in a:
            i = a.index(name); v = a[i + 1] if i + 1 < len(a) else default; del a[i:i + 2]; return v
        return default
    cmd = a[0]
    if cmd == "look":
        look(a[1], int(opt("--page", "1") or 1), opt("--crop"), opt("--strip"), int(opt("--size", "0") or 0))
    elif cmd == "text":
        pages = opt("--pages")
        text(a[1], pages)
    elif cmd == "pdfgrep":
        pdfgrep(a[1], a[2] if len(a) > 2 else "")
    elif cmd == "rename":
        rename(a[1], a[2])
    elif cmd == "index":
        print(index(print))
    else:
        phone = "--phone" in a
        if phone:
            a.remove("--phone")
        ctx = opt("--context")
        ask(" ".join(a), phone, ctx)


if __name__ == "__main__":
    main()
