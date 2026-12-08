#!/usr/bin/env python3
"""Toolbar icons: assets/icons/*.svg -> src/icon_data.h (alpha maps).

Renders with macOS's own SVG support (tools/svg2a.swift, compiled on first
use). Sizes: 16 px (options bar, history) and 20 px (toolbar).
"""
import os, subprocess, sys, tempfile
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
IC = os.path.join(ROOT, 'assets', 'icons')
SIZES = (16, 20)

def main():
    tmp = tempfile.mkdtemp()
    exe = os.path.join(tmp, 'svg2a')
    subprocess.run(['swiftc', '-O', os.path.join(ROOT, 'tools', 'svg2a.swift'), '-o', exe], check=True)
    tools = [l.split() for l in open(os.path.join(IC, 'map.txt')) if l.strip()]
    paths = []
    for t, f in tools:
        s = open(os.path.join(IC, f)).read()
        if f.startswith('phosphor-'):     # Strichzeichnungen so breit wie Lucide
            s = s.replace('stroke-width="1.5"', 'stroke-width="2"')
        p = os.path.join(tmp, t + '.svg')
        open(p, 'w').write(s)
        paths.append(p)
    out = ['/* erzeugt von tools/mkicons.py aus assets/icons - nicht von Hand aendern */\n']
    for n in SIZES:
        txt = os.path.join(tmp, f'a{n}.txt')
        subprocess.run([exe, str(n), txt] + paths, check=True)
        rows = open(txt).read().split()
        if len(rows) != len(tools) or any(r.startswith('ERR') for r in rows):
            sys.exit('render failed')
        out.append(f'static const UBYTE icon{n}[T_COUNT][{n * n}] = {{\n')
        for (t, f), r in zip(tools, rows):
            b = bytes.fromhex(r)
            out.append(f'    [{t}] = {{ /* {f} */\n')
            for i in range(0, len(b), 20):
                out.append('        ' + ','.join(str(v) for v in b[i:i + 20]) + ',\n')
            out.append('    },\n')
        out.append('};\n\n')
    open(os.path.join(ROOT, 'src', 'icon_data.h'), 'w').write(''.join(out))
    print(len(tools), 'icons')

main()
