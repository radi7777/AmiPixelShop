#!/usr/bin/env python3
"""Update-Paket AmiPixelShop.upd fuer den eingebauten Updater (src/update.c) bauen.

Aufruf: tools/mkupd.py <ausgabe.upd>   (im Projektverzeichnis, nach make)
Enthaelt Programm, AmigaGuides (EN/DE) mit Bildern und Icons, LICENSE und Readme - nicht
das Programm-Icon, damit dessen Position und Tooltypes erhalten bleiben (die Guide-Icons
werden bei jedem Update neu gesetzt, so gewuenscht 2026-12-10).

Ab 0.7.1 wird das Paket mit Ed25519 signiert: hinter "END\n" folgt
"SIG <128 Hex-Zeichen>\n" ueber alle Bytes davor. Aeltere Versionen lesen nur
bis END und ignorieren die Signatur. Der geheime Schluessel liegt nur auf dem
Mac in ~/.amipixelshop/upd_sign.key (nie ins Repo, nie in die Dropbox).
"""
import glob, os, sys, zlib

files = [("AmiPixelShop", "build/AmiPixelShop"),
         ("AmiPixelShop.guide", "docs/AmiPixelShop.guide"),
         ("AmiPixelShop_DE.guide", "docs/AmiPixelShop_DE.guide"),
         ("AmiPixelShop.guide.info", "dist/guide.info"),
         ("AmiPixelShop_DE.guide.info", "dist/guide.info"),
         ("LICENSE", "LICENSE"), ("AmiPixelShop.readme", "AmiPixelShop.readme")]
files += [("GuideImages/" + os.path.basename(p), p) for p in sorted(glob.glob("docs/GuideImages/*.iff"))]
files += [("Icons/" + os.path.basename(p), p) for p in
          ["assets/icons/ATTRIBUTION.md"] + sorted(glob.glob("assets/icons/LICENSE-*.txt"))]

out = bytearray(b"APSUPD1\n")
for name, src in files:
    data = open(src, "rb").read()
    comp = zlib.compress(data, 9)
    out += b"F %s %d %d %08x\n" % (name.encode(), len(data), len(comp), zlib.crc32(data) & 0xFFFFFFFF)
    out += comp
out += b"END\n"

keyfile = os.path.expanduser("~/.amipixelshop/upd_sign.key")
try:
    import nacl.signing
    key = nacl.signing.SigningKey(bytes.fromhex(open(keyfile).read().strip()))
except Exception as e:
    sys.exit("Signieren nicht moeglich (%s): %s" % (keyfile, e))
out += b"SIG " + key.sign(bytes(out)).signature.hex().encode() + b"\n"
open(sys.argv[1], "wb").write(out)
print("%s: %d files, %d bytes" % (sys.argv[1], len(files), len(out)))
