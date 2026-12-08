#!/usr/bin/env python3
"""Icons: assets/icons/*.svg -> src/icon_data.h (alpha maps) and src/icon_ids.h.

Renders with macOS's own SVG support (tools/svg2a.swift, compiled on each
run). Tool icons (map.txt): 16 px (options bar, history) and 20 px (toolbar).
Interface icons (ui_map.txt: ID FILE SIZE): one size each.
"""
import os, subprocess, sys, tempfile
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
IC = os.path.join(ROOT, 'assets', 'icons')
SIZES = (16, 20)

def prep(tmp, name, f):
    s = open(os.path.join(IC, f)).read()
    if f.startswith('phosphor-'):         # Strichzeichnungen so breit wie Lucide
        s = s.replace('stroke-width="1.5"', 'stroke-width="2"')
    p = os.path.join(tmp, name + '.svg')
    open(p, 'w').write(s)
    return p

def render(exe, tmp, n, paths):
    txt = os.path.join(tmp, f'r{n}.txt')
    subprocess.run([exe, str(n), txt] + paths, check=True)
    rows = open(txt).read().split()
    if len(rows) != len(paths) or any(r.startswith('ERR') for r in rows):
        sys.exit('render failed')
    return [bytes.fromhex(r) for r in rows]

def main():
    tmp = tempfile.mkdtemp()
    exe = os.path.join(tmp, 'svg2a')
    subprocess.run(['swiftc', '-O', os.path.join(ROOT, 'tools', 'svg2a.swift'), '-o', exe], check=True)
    tools = [l.split() for l in open(os.path.join(IC, 'map.txt')) if l.strip()]
    paths = [prep(tmp, t, f) for t, f in tools]
    out = ['/* erzeugt von tools/mkicons.py aus assets/icons - nicht von Hand aendern */\n']
    for n in SIZES:
        rows = render(exe, tmp, n, paths)
        out.append(f'static const UBYTE icon{n}[T_COUNT][{n * n}] = {{\n')
        for (t, f), r in zip(tools, rows):
            b = r
            out.append(f'    [{t}] = {{ /* {f} */\n')
            for i in range(0, len(b), 20):
                out.append('        ' + ','.join(str(v) for v in b[i:i + 20]) + ',\n')
            out.append('    },\n')
        out.append('};\n\n')
    # Oberflaechen-Icons: alle in einem Feld, je Icon Groesse und Anfang
    ui = [l.split() for l in open(os.path.join(IC, 'ui_map.txt')) if l.strip()]
    data = {}
    for n in sorted({int(z) for _, _, z in ui}):
        sel = [(i, f) for i, f, z in ui if int(z) == n]
        for (i, f), r in zip(sel, render(exe, tmp, n, [prep(tmp, i, f) for i, f in sel])):
            data[i] = r
    off = 0
    out.append('static const UBYTE ui_size[UI_COUNT] = { ' + ', '.join(z for _, _, z in ui) + ' };\n')
    offs = []
    for i, f, z in ui:
        offs.append(str(off))
        off += len(data[i])
    out.append('static const UWORD ui_off[UI_COUNT] = { ' + ', '.join(offs) + ' };\n')
    out.append(f'static const UBYTE ui_alpha[{off}] = {{\n')
    for i, f, z in ui:
        out.append(f'    /* {i}: {f}, {z} px */\n')
        b = data[i]
        for k in range(0, len(b), 20):
            out.append('    ' + ','.join(str(v) for v in b[k:k + 20]) + ',\n')
    out.append('};\n')
    open(os.path.join(ROOT, 'src', 'icon_data.h'), 'w').write(''.join(out))
    ids = ['/* erzeugt von tools/mkicons.py - nicht von Hand aendern */\n', 'enum {\n']
    ids += [f'    {i},    /* {f}, {z} px */\n' for i, f, z in ui]
    ids.append('    UI_COUNT\n};\n')
    open(os.path.join(ROOT, 'src', 'icon_ids.h'), 'w').write(''.join(ids))
    print(len(tools), 'tool icons,', len(ui), 'interface icons')

main()
