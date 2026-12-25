"""Convertit assets/ en src/core/assets_gen.h (tableaux d'octets en flash).

Appelé par PlatformIO avant la compilation (extra_scripts) et par test/run.sh.
"""
import os

try:
    Import("env")  # noqa: F821 - fourni par PlatformIO
    ROOT = env["PROJECT_DIR"]  # noqa: F821
except NameError:
    ROOT = os.path.dirname(os.path.abspath(__file__))

FILES = [
    ("STYLE_CSS", "style.css"),
    ("PORTIER_JS", "portier.js"),
    ("LOGO_JPG", "logo.jpg"),
    ("ICON_PNG", "icon-180.png"),
]


def main():
    out = ["// Généré par gen_assets.py : ne pas modifier.", "#pragma once", "#include <cstddef>"]
    for name, path in FILES:
        with open(os.path.join(ROOT, "assets", path), "rb") as f:
            data = f.read()
        out.append(f"static const unsigned char {name}[] = {{{','.join(map(str, data))}}};")
        out.append(f"static const size_t {name}_LEN = {len(data)};")
    text = "\n".join(out) + "\n"
    dest = os.path.join(ROOT, "src", "core", "assets_gen.h")
    if not os.path.exists(dest) or open(dest, encoding="utf-8").read() != text:
        with open(dest, "w", encoding="utf-8") as f:
            f.write(text)


main()
