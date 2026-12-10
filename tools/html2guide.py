#!/usr/bin/env python3
"""Einmalige Umwandlung docs/Guide.html -> docs/AmiPixelShop.guide (AmigaGuide)
und docs/images/*.jpg -> docs/Guide/*.iff (24-Bit IFF ILBM, ByteRun1).

  tools/html2guide.py

Danach wird die .guide-Datei direkt gepflegt (wie bei AmiWordCraft).
Bilder: AmigaGuide zeigt keine Bilder im Text, sie sind Verweise, die das
Bild in einem eigenen Fenster oeffnen (picture.datatype).
"""
import html, os, re, struct, subprocess, sys, tempfile
from html.parser import HTMLParser

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import fmttest as F

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
WIDTH = 76
IMGDIR = "GuideImages"        # Ordner neben dem Programm


# ---------------------------------------------------------------- Bilder
def byterun1(row):
    out = bytearray()
    i, n = 0, len(row)
    while i < n:
        j = i
        while j + 1 < n and row[j + 1] == row[i] and j - i < 127:
            j += 1
        if j > i:                       # Wiederholung (>= 2)
            out.append((257 - (j - i + 1)) & 0xFF)
            out.append(row[i])
            i = j + 1
            continue
        j = i
        while j < n and j - i < 128 and not (j + 2 < n and row[j] == row[j + 1] == row[j + 2]):
            j += 1
        out.append(j - i - 1)
        out += row[i:j]
        i = j
    return bytes(out)


def write_ilbm(path, w, h, px):
    body = bytearray()
    rb = ((w + 15) // 16) * 2
    for y in range(h):
        line = px[y * w:(y + 1) * w]
        for shift in (16, 8, 0):            # R, G, B
            for bit in range(8):
                plane = bytearray(rb)
                for x, p in enumerate(line):
                    if (p >> (shift + bit)) & 1:
                        plane[x >> 3] |= 0x80 >> (x & 7)
                body += byterun1(plane)
    bmhd = struct.pack(">HHhhBBBBHBBhh", w, h, 0, 0, 24, 0, 1, 0, 0, 1, 1, w, h)
    def chunk(t, d):
        return t + struct.pack(">I", len(d)) + d + (b"\0" if len(d) & 1 else b"")
    form = b"ILBM" + chunk(b"BMHD", bmhd) + chunk(b"BODY", bytes(body))
    open(path, "wb").write(b"FORM" + struct.pack(">I", len(form)) + form)


def convert_images():
    src = os.path.join(ROOT, "docs/images")
    dst = os.path.join(ROOT, "docs", IMGDIR)
    os.makedirs(dst, exist_ok=True)
    with tempfile.TemporaryDirectory() as td:
        for f in sorted(os.listdir(src)):
            if not f.endswith(".jpg"):
                continue
            png = os.path.join(td, f[:-4] + ".png")
            subprocess.run(["sips", "-s", "format", "png", os.path.join(src, f), "--out", png],
                           check=True, capture_output=True)
            w, h, px = F.png_read(png)
            px = [((p >> 16) & 0xFF) << 16 | ((p >> 8) & 0xFF) << 8 | (p & 0xFF) if isinstance(p, int)
                  else (p[0] << 16) | (p[1] << 8) | p[2] for p in px]
            write_ilbm(os.path.join(dst, f[:-4] + ".iff"), w, h, px)
            print(f, w, h, os.path.getsize(os.path.join(dst, f[:-4] + ".iff")))


# ---------------------------------------------------------------- Text
def esc(s):
    return s.replace("\\", "\\\\").replace("@", "\\@")


class Conv(HTMLParser):
    """Sammelt Abschnitte: Liste von (anchor, title, [Bloecke]); Block = ('p', runs) usw."""

    def __init__(self):
        super().__init__(convert_charrefs=True)
        self.nodes = []             # [anchor, title, lines]
        self.anchor = None
        self.cur = None             # aktueller Inline-Puffer (Liste von Tokens)
        self.lists = []             # Stapel: ['ul'|'ol', counter]
        self.cells = None           # aktuelle Tabellenzeile: Liste von Puffern
        self.row_is_head = False
        self.intitle = False
        self.title = ""
        self.pre = False
        self.skip = 0
        self.indent = 0
        self.links = {}             # anchor -> node

    # Tokens: ('t', text) Text, ('c', code) Steuerbefehl ohne Breite, ('l', label, target)
    def buf(self):
        if self.cur is None:
            self.cur = []
        return self.cur

    def flush(self, kind="p"):
        if self.cur and any(t[0] != 'c' and (t[0] == 'l' or t[1].strip()) for t in self.cur):
            self.emit(kind, self.cur)
        self.cur = None

    def emit(self, kind, toks):
        if not self.nodes:
            self.nodes.append(["Main", "AmiPixelShop User Guide", []])
        self.nodes[-1][2].append((kind, toks, self.indent, [(t, n) for t, n in self.lists]))

    def handle_starttag(self, tag, attrs):
        a = dict(attrs)
        if tag in ("head", "title"):
            self.skip += 1
            return
        if tag == "a" and "name" in a:
            self.anchor = a["name"]
            return
        if tag == "h2":
            self.flush()
            self.intitle = True
            self.title = ""
            return
        if tag == "h3":
            self.flush()
            self.buf().append(('c', "@{b}"))
            return
        if tag in ("p", "hr"):
            self.flush()
            return
        if tag == "br":
            if self.cells is not None:
                self.buf().append(('t', "\n"))
            else:
                self.flush()
            return
        if tag in ("ul", "ol"):
            self.flush()
            self.lists.append([tag, int(a.get("start", 1)) - 1])
            return
        if tag == "li":
            self.flush()
            self.lists[-1][1] += 1
            return
        if tag == "table":
            self.flush_cell()
            self.flush()
            self.tstack.append(self.cells)
            self.cells = None
            return
        if tag == "tr":
            self.flush()
            self.cells = []
            self.row_is_head = False
            return
        if tag in ("td", "th"):
            if self.cells is None:
                self.cells = []
            self.flush_cell()
            self.cur = []
            self.row_is_head = self.row_is_head or tag == "th"
            return
        if tag == "b":
            self.buf().append(('c', "@{b}"))
        elif tag == "i":
            self.buf().append(('c', "@{i}"))
        elif tag == "a" and "href" in a:
            self.href = a["href"]
            self.linktext = []
            self.inlink = True
        elif tag == "img":
            src = os.path.basename(a["src"])[:-4] + ".iff"
            alt = a.get("alt", "Picture")
            self.imgs.append((src, alt))
        elif tag == "pre":
            self.flush()
            self.pre = True

    imgs = []
    tstack = []
    inlink = False
    href = ""
    linktext = []

    def flush_cell(self):
        if self.cells is not None and self.cur is not None:
            self.cells.append(self.cur)
        self.cur = None

    def handle_endtag(self, tag):
        if tag in ("head", "title"):
            self.skip -= 1
            return
        if tag == "h2":
            self.intitle = False
            t = re.sub(r"\s+", " ", self.title).strip()
            anc = self.anchor or re.sub(r"\W", "", t)
            self.nodes.append([anc, t, []])
            self.anchor = None
            return
        if tag == "h3":
            self.buf().append(('c', "@{ub}"))
            self.flush("h3")
            return
        if tag == "p":
            self.flush()
            self.put_imgs()
            return
        if tag in ("ul", "ol"):
            self.flush()
            self.lists.pop()
            return
        if tag in ("td", "th"):
            self.flush_cell()
            return
        if tag == "tr":
            self.flush_cell()
            cells = [c for c in (self.cells or []) if c is not None]
            self.cells = None
            if cells and not self.row_is_head:
                self.emit("row", cells)
            self.put_imgs()
            return
        if tag == "table":
            self.flush()
            self.cells = self.tstack.pop() if self.tstack else None
            if self.cells is not None:
                self.cells = None   # aeussere Layout-Zeile: Rest als normaler Text
            self.put_imgs()
            return
        if tag == "b":
            self.buf().append(('c', "@{ub}"))
        elif tag == "i":
            self.buf().append(('c', "@{ui}"))
        elif tag == "a" and self.inlink:
            self.inlink = False
            txt = re.sub(r"\s+", " ", "".join(self.linktext)).strip()
            if self.href.startswith("#"):
                self.buf().append(('l', txt, self.href[1:]))
            else:
                self.buf().append(('t', txt + " (" + self.href + ")"))
        elif tag == "pre":
            self.emit("pre", [('t', self.pretext)])
            self.pretext = ""
            self.pre = False
        elif tag == "li":
            self.flush()

    pretext = ""

    def put_imgs(self):
        if self.cells is not None:
            return
        for src, alt in self.imgs:
            self.emit("img", [('l', "Picture: " + alt, IMGDIR + "/" + src + "/main")])
        self.imgs = []

    def handle_data(self, d):
        if self.skip:
            return
        if self.intitle:
            self.title += d
            return
        if self.pre:
            self.pretext += d
            return
        if self.inlink:
            self.linktext.append(d)
            return
        self.buf().append(('t', d))


def words(toks, prefix_w):
    """Tokens -> Liste von (wort, sichtbare_breite) mit angehaengten Steuerbefehlen."""
    out = []
    pend = ""
    for t in toks:
        if t[0] == 'c':
            pend += t[1]
        elif t[0] == 'l':
            lab = t[1]
            target = t[2]
            out.append((pend + '@{"' + lab.replace('"', "'") + '" link "' + target + '"}', len(lab) + 2, True))
            pend = ""
        else:
            for i, wd in enumerate(re.split(r"(\s+)", t[1])):
                if not wd:
                    continue
                if wd.isspace():
                    out.append((" ", 0, False))
                    continue
                out.append((pend + esc(wd), len(wd), False))
                pend = ""
    if pend:
        out.append((pend, 0, False))
    # zusammenhaengende Teile (ohne Leerzeichen dazwischen) zu einem Wort
    merged = []
    glue = False
    for w, n, lk in out:
        if w == " ":
            glue = False
            continue
        if glue and merged:
            a, m = merged[-1]
            merged[-1] = (a + w, m + n)
        else:
            merged.append((w, n))
        glue = True
    return merged


def wrap(toks, first, rest, width=WIDTH):
    lines = []
    cur, cw = first, len(first)
    started = False
    for w, n in words(toks, len(first)):
        if started and cw + 1 + n > width:
            lines.append(cur.rstrip())
            cur, cw = rest + w, len(rest) + n
        else:
            if started:
                cur += " "
                cw += 1
            cur += w
            cw += n
        started = True
    if started:
        lines.append(cur.rstrip())
    return lines


def is_banner(kind, toks):
    if kind == "row" and len(toks) == 1:
        toks = toks[0]
    elif kind != "p":
        return False
    txt = "".join(t[1] for t in toks if t[0] == 't').strip()
    return txt.startswith("Part ") and " - " in txt and len(txt) < 40


def render(c):
    out = []
    nodes = c.nodes
    if len(nodes) > 1 and nodes[1][0] == "top":
        main = nodes[0]
        main[2].extend(b for b in nodes[1][2])
        nodes = [main] + nodes[2:]
    for k in range(1, len(nodes)):
        nodes[k][2] = [b for b in nodes[k][2] if not is_banner(b[0], b[1])]
    for anc, title, blocks in nodes:
        out.append('@node %s "%s"' % (anc, title.replace('"', "'")))
        if anc != "Main":
            out.append("@{b}" + esc(title) + "@{ub}")
            out.append("")
        prev = None
        for kind, toks, ind, lists in blocks:
            if prev == "li" and not lists:
                out.append("")
                prev = None
            if kind == "row":
                def plain(c):
                    return "".join(t[1] for t in c if t[0] == 't').strip()
                cells = [c for c in toks]
                if len(cells) == 1:
                    lines = wrap(cells[0], "", "")
                else:
                    lab = [t for t in cells[0] if t[0] != 'c']
                    rest = cells[1:]
                    key = ""
                    if len(rest) >= 2 and len(plain(rest[0])) <= 8:
                        key = plain(rest[0])
                        rest = rest[1:]
                    elif len(rest) >= 2 and not plain(rest[0]):
                        rest = rest[1:]
                    head = wrap([('c', "@{b}")] + lab + [('c', "@{ub}")] + ([('t', "  (" + key + ")")] if key else []), "", "")
                    lines = head + sum((wrap(x, "    ", "    ") for x in rest), [])
                # Zeilenumbrueche (<br>) innerhalb einer Zelle stehen als "\n" im Text: hier normalisiert
                out.extend(lines)
                out.append("")
                prev = kind
                continue
            if kind == "img":
                out.extend(["  " + l for l in wrap(toks, "", "")])
                out.append("")
                continue
            if kind == "pre":
                for l in toks[0][1].strip("\n").split("\n"):
                    out.append("  " + esc(l))
                out.append("")
                continue
            if kind == "h3":
                out.extend(wrap(toks, "", ""))
                out.append("")
                continue
            if lists:
                depth = len(lists)
                typ, n = lists[-1]
                pad = "  " * depth
                mark = ("%d. " % n) if typ == "ol" else "- "
                out.extend(wrap(toks, pad + mark, pad + " " * len(mark)))
                prev = "li"
                continue
            else:
                out.extend(wrap(toks, "", ""))
                out.append("")
            prev = kind
        if out[-1] != "":
            out.append("")
        out.append("@endnode")
        out.append("")
    return out


def main():
    if "--noimg" not in sys.argv:
        convert_images()
    c = Conv()
    c.feed(open(os.path.join(ROOT, "docs/Guide.html"), encoding="latin-1").read())
    c.flush()
    head = ["@database AmiPixelShop.guide",
            "@$VER: AmiPixelShop.guide 0.9 (10.12.2026)",
            "@author radi777",
            "@(c) MIT licence",
            ""]
    body = render(c)
    text = "\n".join(head + body)
    # \n aus Tabellenzellen (br) wieder als echte Zeilen
    open(os.path.join(ROOT, "docs/AmiPixelShop.guide"), "w", encoding="latin-1").write(text)
    print(len(c.nodes), "nodes")


if __name__ == "__main__":
    main()
