#!/usr/bin/env python3
"""
Converter: turns YOUR OWN, already-extracted Ren'Py game folder into the DS VN Engine format.
Nothing from any game ships with this project; run it on your own copy.

  python3 convert.py <game_folder> <output_folder> [--player-name NAME] [--all-images] [--no-audio]

Prep: extract .rpa archives with unrpa, decompile .rpyc with unrpyc, so <game_folder> has *.rpy,
images/ and audio/. Needs: pip install pillow ; ffmpeg on PATH for music.

Output (copy the whole folder to SD:/vn/):
  script.vns   bg/*.bin   spr/*.bin   mus/*.raw   poem.txt
Best effort: unsupported Ren'Py/Python is skipped and counted. Hand-edit script.vns where needed.
"""
import os, re, struct, subprocess, sys, argparse, shutil
from PIL import Image

W, H = 256, 192
STOP = {"with", "at", "as", "behind", "onlayer", "zorder", "expression", "fadein", "fadeout", "loop", "noloop"}
IMG_EXT = (".png", ".jpg", ".jpeg", ".webp")
AUD_EXT = (".ogg", ".mp3", ".wav", ".opus", ".flac")

def rgb555(r, g, b): return (r >> 3) | ((g >> 3) << 5) | ((b >> 3) << 10)
def san(s): return re.sub(r"[^a-z0-9_]+", "_", s.lower()).strip("_")

def ascii_clean(t):
    for a, b in {"\u2018": "'", "\u2019": "'", "\u201c": '"', "\u201d": '"',
                 "\u2026": "...", "\u2014": "-", "\u2013": "-"}.items():
        t = t.replace(a, b)
    return t.encode("ascii", "ignore").decode()

# ------------------------------------------------------------------ image writers
def write_bg(im, out):
    im = im.convert("RGBA")
    flat = Image.new("RGB", im.size, (0, 0, 0)); flat.paste(im, mask=im.split()[3])
    flat = flat.resize((W, H), Image.LANCZOS)
    data = bytearray()
    for r, g, b in flat.get_flattened_data() if hasattr(flat, "get_flattened_data") else flat.getdata():
        data += struct.pack("<H", rgb555(r, g, b) | 0x8000)
    open(out, "wb").write(data)

def write_spr(im, out):
    """16-bit sprite: u16 w, u16 h, then w*h pixels (bit15 = opaque). Bottom-aligned at runtime."""
    im = im.convert("RGBA")
    f = 256 / 1280.0                                  # same horizontal scale as backgrounds
    if im.height * f > H: f = H / im.height
    im = im.resize((max(1, round(im.width * f)), max(1, round(im.height * f))), Image.LANCZOS)
    alpha = im.split()[3].point(lambda a: 255 if a >= 128 else 0)
    bbox = alpha.getbbox()
    if not bbox:
        open(out, "wb").write(struct.pack("<HH", 1, 1) + struct.pack("<H", 0)); return
    cx = im.width / 2
    half = int(max(cx - bbox[0], bbox[2] - cx)) + 1
    half = min(half, 128)
    box = (int(cx) - half, 0, int(cx) + half, im.height)
    im = im.crop(box); alpha = alpha.crop(box)
    px, ap = im.convert("RGB").getdata(), alpha.getdata()
    data = bytearray()
    for (r, g, b), a in zip(px, ap):
        data += struct.pack("<H", (rgb555(r, g, b) | 0x8000) if a else 0)
    open(out, "wb").write(struct.pack("<HH", im.width, im.height) + data)

# ------------------------------------------------------------------ project scanning
class Project:
    def __init__(self, game):
        self.game = game
        self.rpy = sorted(os.path.join(game, f) for f in os.listdir(game) if f.endswith(".rpy"))
        self.img_index = {}            # sanitized auto-name -> file path
        self.image_defs = {}           # name -> ("file", path) | ("comp", (w,h), [(x,y,path)])
        self.audio_defs = {}           # audio.NAME -> path string
        self.char_names = {}           # speaker var -> display name
        self.defaults = {}             # var -> string
        self.audio_files = {}          # sanitized key -> file path
        self._scan_files(); self._scan_defs()

    def _scan_files(self):
        root = os.path.join(self.game, "images")
        root = root if os.path.isdir(root) else self.game
        for d, _, fs in os.walk(root):
            for f in fs:
                if f.lower().endswith(IMG_EXT):
                    p = os.path.join(d, f)
                    self.img_index[san(os.path.splitext(os.path.relpath(p, root))[0])] = p
        aroot = os.path.join(self.game, "audio")
        aroot = aroot if os.path.isdir(aroot) else self.game
        for d, _, fs in os.walk(aroot):
            for f in fs:
                if f.lower().endswith(AUD_EXT):
                    p = os.path.join(d, f)
                    self.audio_files[san(os.path.splitext(os.path.relpath(p, aroot))[0])] = p

    def find(self, rel):
        rel = rel.lstrip("/")
        for base in (self.game, os.path.join(self.game, "images"), os.path.join(self.game, "audio")):
            p = os.path.join(base, rel)
            if os.path.isfile(p): return p
        return None

    def _scan_defs(self):
        for path in self.rpy:
            raw = open(path, encoding="utf-8", errors="ignore").read().replace("\t", "    ").split("\n")
            i = 0
            while i < len(raw):
                line = raw[i]
                s = line.strip()
                m = re.match(r'^define\s+audio\.(\w+)\s*=\s*["\']([^"\']+)["\']', s)
                if m: self.audio_defs[m.group(1)] = m.group(2)
                m = re.match(r'^define\s+(\w+)\s*=\s*(?:Dynamic)?Character\(\s*["\']([^"\']+)["\']', s)
                if m: self.char_names[m.group(1)] = m.group(2)
                m = re.match(r'^(?:default\s+|\$\s*)(\w+)\s*=\s*"([^"]*)"\s*$', s)
                if m: self.defaults[m.group(1)] = m.group(2)
                if line.startswith("image ") and "=" in line:               # multi-line statement
                    stmt = line
                    while stmt.count("(") > stmt.count(")") and i + 1 < len(raw):
                        i += 1; stmt += " " + raw[i].strip()
                    self._image_stmt(stmt)
                i += 1

    def _image_stmt(self, stmt):
        m = re.match(r'^image\s+([^=]+?)\s*=\s*(.*)$', stmt)
        if not m: return
        name, rhs = san(m.group(1).replace(" ", "_")), m.group(2).strip()
        sm = re.match(r'^["\']([^"\']+)["\']$', rhs)
        if sm: self.image_defs[name] = ("file", sm.group(1)); return
        if re.match(r'^(im\.Composite|LiveComposite|Composite)\(', rhs):
            size = re.search(r'\(\s*(\d+)\s*,\s*(\d+)\s*\)', rhs)
            layers = re.findall(r'\(\s*(-?\d+)\s*,\s*(-?\d+)\s*\)\s*,\s*["\']([^"\']+)["\']', rhs)
            if size and layers:
                self.image_defs[name] = ("comp", (int(size.group(1)), int(size.group(2))),
                                         [(int(x), int(y), p) for x, y, p in layers])

    def render(self, name):
        d = self.image_defs.get(name)
        if d and d[0] == "file":
            p = self.find(d[1]); return Image.open(p).convert("RGBA") if p else None
        if d and d[0] == "comp":
            canvas = Image.new("RGBA", d[1], (0, 0, 0, 0)); got = 0
            for x, y, rel in d[2]:
                p = self.find(rel)
                if not p: continue
                layer = Image.new("RGBA", d[1], (0, 0, 0, 0))
                layer.paste(Image.open(p).convert("RGBA"), (x, y))
                canvas = Image.alpha_composite(canvas, layer); got += 1
            return canvas if got else None
        p = self.img_index.get(name)
        return Image.open(p).convert("RGBA") if p else None

    def audio_for(self, name):
        path = self.audio_defs.get(name, name)
        path = re.sub(r"<[^>]*>", "", path)
        key = san(os.path.splitext(path)[0])
        if key in self.audio_files: return key, self.audio_files[key]
        for k, p in self.audio_files.items():
            if k.endswith(key) or key.endswith(k): return k, p
        return key, None

# ------------------------------------------------------------------ script conversion
class Conv:
    def __init__(self, proj, player):
        self.proj, self.player = proj, player
        self.out, self.uid, self.skipped = [], 0, 0
        self.vars = {"sPoint": "sPoint", "nPoint": "nPoint", "yPoint": "yPoint"}
        self.pvars = {}
        self.used_bg, self.used_spr, self.used_mus = set(), set(), {}
        self.last_speaker = ""

    def v(self, name):
        if name.startswith("persistent."):
            return self.pvars.setdefault(name, "p_%d" % len(self.pvars))
        return self.vars.setdefault(name, "v%d" % len(self.vars))

    def speaker(self, var):
        if var == "mc": return self.player
        n = self.proj.char_names.get(var)
        if n:
            n = self.proj.defaults.get(n, n)
            return self.player if n.lower() in ("player", "[player]") else n
        return var.capitalize()

    def text(self, t):
        t = t.replace('\\"', '"').replace("\\'", "'").replace("\\n", " ")
        t = re.sub(r"\{[^}]*\}", "", t).replace("[player]", self.player)
        return ascii_clean(t).replace("|", "/").strip()

    @staticmethod
    def toks(rest):
        out = []
        for t in rest.split():
            if t in STOP: break
            out.append(t)
        return out

    @staticmethod
    def xpos(rest):
        m = re.search(r"\bat\s+(\w+)", rest)
        if not m: return None
        n = m.group(1)
        k = re.match(r"^[a-z]+(\d)(\d)$", n)
        if k and int(k.group(1)) >= 1 and 1 <= int(k.group(2)) <= int(k.group(1)):
            return int(256 * int(k.group(2)) / (int(k.group(1)) + 1))
        return {"left": 64, "right": 192, "center": 128, "truecenter": 128}.get(n)

    def block(self, L, i, end):
        while i < end:
            ind, t = L[i]
            j = i + 1
            while j < end and L[j][0] > ind: j += 1
            i = self.stmt(L, i, j, end, ind, t)

    def stmt(self, L, i, j, end, ind, t):
        o = self.out
        if t.startswith("scene "):
            nm = san("_".join(self.toks(t[6:]))) or "black"
            if nm != "black": self.used_bg.add(nm)
            o.append("bg " + nm); o.append("hide all")
        elif t.startswith("show ") and not t.startswith("show screen"):
            tk = self.toks(t[5:])
            if tk:
                tag, nm, x = san(tk[0]), san("_".join(tk)), self.xpos(t)
                self.used_spr.add(nm)
                o.append(f"show {tag} {nm}" + (f" {x}" if x is not None else ""))
        elif t.startswith("hide ") and not t.startswith("hide screen"):
            tk = self.toks(t[5:]); o.append("hide " + (san(tk[0]) if tk else "all"))
        elif re.match(r"^call\s+poem\b", t):
            o.append("poem 20")
        elif re.match(r"^(jump|call)\s+\w+\s*$", t):
            o.append("jump " + t.split()[1])
        elif t == "return":
            o.append("end")
        elif t.startswith("stop music"):
            o.append("music stop")
        elif t.startswith("play music"):
            tk = t[10:].strip().split()
            if tk and not tk[0].startswith("["):
                name = tk[0].strip("\"'")
                key, path = self.proj.audio_for(name)
                if path: self.used_mus[key] = path; o.append("music " + key)
                else: self.skipped += 1
        elif t == "menu:" or t.startswith("menu "):
            self.menu(L, i + 1, j, ind)
        elif re.match(r"^if\s", t):
            return self.cond(L, i, end, ind)
        elif re.match(r'^extend\s+"', t):
            m = re.match(r'^extend\s+"((?:[^"\\]|\\.)*)"', t)
            o.append("say %s|%s" % (self.last_speaker, self.text(m.group(1))))
        elif re.match(r'^\w+\s+"((?:[^"\\]|\\.)*)"', t) and t.split()[0] not in (
                "play", "stop", "queue", "image", "define", "show", "scene", "hide", "with",
                "call", "jump", "window", "pause", "renpy", "default", "transform"):
            m = re.match(r'^(\w+)\s+"((?:[^"\\]|\\.)*)"', t)
            self.last_speaker = self.speaker(m.group(1))
            o.append("say %s|%s" % (self.last_speaker, self.text(m.group(2))))
        elif re.match(r'^"((?:[^"\\]|\\.)*)"', t):
            self.last_speaker = ""
            o.append("say |" + self.text(re.match(r'^"((?:[^"\\]|\\.)*)"', t).group(1)))
        elif t.startswith("$"):
            self.assign(t)
        elif re.match(r"^(play|queue|pause|with|window|image|python|init)\b", t):
            pass
        else:
            self.skipped += 1
        return j

    def assign(self, t):
        m = re.match(r"^\$\s*([\w\.]+)\s*=\s*(-?\d+|True|False)\s*$", t)
        if m:
            val = {"True": "1", "False": "0"}.get(m.group(2), m.group(2))
            self.out.append(f"set {self.v(m.group(1))} {val}"); return
        m = re.match(r"^\$\s*([\w\.]+)\s*([+-])=\s*(-?\d+)\s*$", t)
        if m:
            n = m.group(3) if m.group(2) == "+" else str(-int(m.group(3)))
            self.out.append(f"add {self.v(m.group(1))} {n}"); return
        if re.match(r"^\$\s*(renpy|config|style|gtrans|persistent\.\w+\s*=\s*(?!-?\d|True|False))", t) or "(" in t:
            return
        self.skipped += 1

    def menu(self, L, i, j, ind):
        self.uid += 1
        mid = self.uid
        opts, k = [], i
        oi = L[i][0] if i < j else ind + 4
        while k < j:
            kind, t = L[k]
            e = k + 1
            while e < j and L[e][0] > kind: e += 1
            m = re.match(r'^"((?:[^"\\]|\\.)*)"(?:\s+if\s+.*)?:$', t)
            if kind == oi and m: opts.append((self.text(m.group(1)), k + 1, e))
            k = e
        if not opts: return
        o = self.out
        o.append("choice")
        for n, (txt, _, _) in enumerate(opts): o.append(f"opt {txt} | _m{mid}_{n}")
        o.append("endchoice")
        for n, (_, a, b) in enumerate(opts):
            o.append(f"label _m{mid}_{n}")
            self.block(L, a, b)
            o.append(f"jump _m{mid}_end")
        o.append(f"label _m{mid}_end")

    COND = re.compile(r"^(?:if|elif)\s+(not\s+)?([\w\.]+)\s*(?:(==|!=|>=|<=|>|<)\s*(-?\d+|True|False|[\w\.]+))?\s*:$")

    def cond_expr(self, t):
        m = self.COND.match(t)
        if not m: return None
        neg, a, op, b = m.groups()
        if op is None: op, b = ("==" if neg else "!="), "0"
        elif neg: return None
        b = {"True": "1", "False": "0"}.get(b, b)
        if not re.match(r"^-?\d+$", b): b = self.v(b)
        return f"{self.v(a)} {op} {b}"

    def cond(self, L, i, end, ind):
        parts, k = [], i                                   # (cond_text or None, body_start, body_end)
        while k < end and L[k][0] == ind and re.match(r"^(if|elif|else)\b", L[k][1]) and (k == i or not L[k][1].startswith("if")):
            e = k + 1
            while e < end and L[e][0] > ind: e += 1
            parts.append((None if L[k][1].startswith("else") else L[k][1], k + 1, e))
            k = e
        exprs = [self.cond_expr(c) if c else None for c, _, _ in parts]
        if any(c is not None and ex is None for (c, _, _), ex in zip(parts, exprs)):
            self.skipped += 1
            return k
        self.uid += 1; cid = self.uid; o = self.out
        for n, ((c, _, _), ex) in enumerate(zip(parts, exprs)):
            if c: o.append(f"cmp {ex} _i{cid}_{n}")
        for (c, a, b) in parts:
            if c is None: self.block(L, a, b)
        o.append(f"jump _i{cid}_e")
        for n, (c, a, b) in enumerate(parts):
            if c is None: continue
            o.append(f"label _i{cid}_{n}"); self.block(L, a, b); o.append(f"jump _i{cid}_e")
        o.append(f"label _i{cid}_e")
        return k

def read_lines(path):
    L = []
    for raw in open(path, encoding="utf-8", errors="ignore"):
        raw = raw.rstrip("\n").replace("\t", "    ")
        s = raw.strip()
        if not s or s.startswith("#"): continue
        L.append((len(raw) - len(raw.lstrip()), s))
    return L

def convert_script(proj, out, player):
    files = [p for p in proj.rpy if os.path.basename(p).startswith("script")]
    if not files:
        print("no script*.rpy found - decompile .rpyc with unrpyc first"); return None
    c = Conv(proj, player)
    for p in files:
        L = read_lines(p); i = 0
        while i < len(L):
            ind, t = L[i]
            j = i + 1
            while j < len(L) and L[j][0] > ind: j += 1
            m = re.match(r"^label\s+(\w+)\s*(\(.*\))?\s*:$", t)
            if ind == 0 and m and m.group(1) != "poem":
                c.out.append("label " + m.group(1)); c.block(L, i + 1, j)
            i = j
    open(os.path.join(out, "script.vns"), "w").write("\n".join(c.out) + "\n")
    print(f"script: {len(c.out)} lines, {c.skipped} unsupported statements skipped")
    return c

def convert_media(proj, c, out, all_images, no_audio):
    os.makedirs(os.path.join(out, "bg"), exist_ok=True)
    os.makedirs(os.path.join(out, "spr"), exist_ok=True)
    bgs = set(proj.img_index) | set(proj.image_defs) if all_images else c.used_bg
    sprs = set() if all_images else c.used_spr
    nb = ns = miss = 0
    for name in sorted(bgs):
        im = proj.render(name)
        if im is None: miss += 1; print("  missing bg:", name); continue
        write_bg(im, os.path.join(out, "bg", name + ".bin")); nb += 1
    for name in sorted(sprs):
        im = proj.render(name)
        if im is None: miss += 1; print("  missing sprite:", name); continue
        write_spr(im, os.path.join(out, "spr", name + ".bin")); ns += 1
    print(f"images: {nb} backgrounds, {ns} sprites, {miss} missing")
    if no_audio: return
    if not shutil.which("ffmpeg"):
        print("ffmpeg not found - skipping music"); return
    os.makedirs(os.path.join(out, "mus"), exist_ok=True)
    for key, src in c.used_mus.items():
        dst = os.path.join(out, "mus", key + ".raw")
        r = subprocess.run(["ffmpeg", "-y", "-loglevel", "error", "-i", src, "-ac", "1", "-ar", "22050",
                            "-f", "s16le", dst])
        print("  music", key, "ok" if r.returncode == 0 else "FAILED")

def convert_poem(proj, out):
    for name in ("poemwords.txt", "poem_words.txt"):
        p = os.path.join(proj.game, name)
        if os.path.isfile(p):
            rows = []
            for line in open(p, encoding="utf-8", errors="ignore"):
                m = re.match(r"^\s*([^,#]+),\s*(-?\d+)\s*,\s*(-?\d+)\s*,\s*(-?\d+)", line)
                if m: rows.append(f"{ascii_clean(m.group(1)).strip()},{m.group(2)},{m.group(3)},{m.group(4)}")
            if rows:
                open(os.path.join(out, "poem.txt"), "w").write("\n".join(rows) + "\n")
                print(f"poem words: {len(rows)}"); return
    print("no poem word list found (expected poemwords.txt: word,points,points,points)")

if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("game"); ap.add_argument("out")
    ap.add_argument("--player-name", default="Player")
    ap.add_argument("--all-images", action="store_true")
    ap.add_argument("--no-audio", action="store_true")
    a = ap.parse_args()
    os.makedirs(a.out, exist_ok=True)
    proj = Project(a.game)
    conv = convert_script(proj, a.out, a.player_name)
    if conv:
        convert_media(proj, conv, a.out, a.all_images, a.no_audio)
        convert_poem(proj, a.out)
