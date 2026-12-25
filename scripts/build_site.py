#!/usr/bin/env python3
"""Assemble le site : pages, puis firmware à installer depuis le navigateur.

    python3 scripts/build_site.py [dossier]     (par défaut : _site)

Les firmwares viennent de `pio run`. Une carte non compilée est absente du
manifeste ; aucune compilée : le site se construit sans bouton utilisable
(pratique pour relire les textes), sauf avec --strict (publication).
"""
import json
import os
import re
import shutil
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BOARDS = [("esp32dev", "ESP32", 0x1000), ("esp32s3", "ESP32-S3", 0)]
LANGS = ["fr", "en", "nl", "de"]
HEAD = """<!doctype html>
<html lang="{lang}"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>{title}</title><meta name="description" content="{desc}">
{alternates}
<link rel="icon" href="../icon.png"><link rel="stylesheet" href="../style.css"></head><body>
<header class="barre"><div class="large"><a class="marque" href="index.html">Vesper</a><nav aria-label="{pages}">
{nav}</nav><nav class="langues" aria-label="{language}">
{langs}</nav></div></header>
<div class="essai"><div class="large"><p>{trial}</p></div></div>
<main>
"""
FOOT = """</main><footer><div class="large"><p>{free}</p><p><a href="{repo}">{source}</a>, <a href="{repo}/issues">{report}</a>,
<a href="{repo}/blob/main/LICENSE">{licence}</a>. Version {version}.</p><p>{mark}</p>
</div></footer></body></html>
"""
# Page d'entrée : la langue du navigateur, sinon un choix.
ENTRY = """<!doctype html>
<html lang="en"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>Vesper</title><link rel="icon" href="icon.png"><link rel="stylesheet" href="style.css">
<script>
(navigator.languages || [navigator.language]).some(function (l) {{
  l = l.slice(0, 2).toLowerCase();
  if ({codes}.indexOf(l) < 0) return false;
  location.replace(l + '/index.html');
  return true;
}});
</script></head><body><main class="tete entree"><div class="large"><h1>Vesper</h1><ul>
{links}
</ul></div></main></body></html>
"""


def skeleton(html):
    """Les balises d'une page, sans ses textes : identiques dans chaque langue."""
    html = re.sub(r"<!--.*?-->", "<!---->", html, flags=re.S)
    html = re.sub(r'data-(wrong|open|over)="[^"]*"', r"data-\1", html)
    html = re.sub(r'alt="[^"]*"', "alt", html)
    return re.findall(r"<[^>]+>", html)


def git(*args):
    r = subprocess.run(["git", *args], cwd=ROOT, capture_output=True, text=True)
    return r.stdout.strip() if r.returncode == 0 else ""


def main():
    args = [a for a in sys.argv[1:] if a != "--strict"]
    strict = "--strict" in sys.argv
    out = os.path.abspath(args[0] if args else os.path.join(ROOT, "_site"))
    marker = os.path.join(out, ".vesper-site")
    if os.path.exists(out):
        if not os.path.exists(marker):
            sys.exit(f"{out} existe et n'a pas été créé par ce script : je n'y touche pas.")
        shutil.rmtree(out)
    shutil.copytree(os.path.join(ROOT, "site"), out)
    open(marker, "w").close()

    slug = os.environ.get("GITHUB_REPOSITORY")
    repo = f"https://github.com/{slug}" if slug else "#"
    version = git("describe", "--tags", "--always") or "locale"
    with open(os.path.join(ROOT, "site", "texts.json"), encoding="utf-8") as f:
        texts = json.load(f)
    with open(os.path.join(ROOT, "site", "scene.svg"), encoding="utf-8") as f:
        scene = f.read().strip()
    os.remove(os.path.join(out, "texts.json"))
    os.remove(os.path.join(out, "scene.svg"))
    reference = {}
    for lang in LANGS:
        t = texts[lang]
        for name, page in t["pages"].items():
            path = os.path.join(out, lang, name)
            with open(path, encoding="utf-8") as f:
                body = f.read()
            if skeleton(body) != reference.setdefault(name, skeleton(body)):
                sys.exit(f"site/{lang}/{name} n'a pas la même structure que site/{LANGS[0]}/{name} : traduction incomplète ?")
            body = re.sub(r"<!--scene: (.*?)-->", lambda m: scene.replace("@LABEL@", m.group(1)), body)
            nav = "\n".join(f'<a href="{n}"{" aria-current=page" if n == name else ""}>{p["label"]}</a>'
                            for n, p in t["pages"].items())
            langs = "\n".join(f'<a href="../{c}/{name}" lang="{c}" hreflang="{c}" title="{texts[c]["name"]}"'
                              f'{" aria-current=true" if c == lang else ""}>{c.upper()}</a>' for c in LANGS)
            alternates = "\n".join(f'<link rel="alternate" hreflang="{c}" href="../{c}/{name}">' for c in LANGS)
            with open(path, "w", encoding="utf-8") as f:
                f.write(HEAD.format(lang=lang, title=page["title"], desc=page["desc"], nav=nav, langs=langs,
                                    alternates=alternates, **t["common"]) + body
                        + FOOT.format(repo=repo, version=version, **t["common"]))
    links = "\n".join(f'<li><a href="{c}/index.html" lang="{c}">{texts[c]["name"]}</a></li>' for c in LANGS)
    with open(os.path.join(out, "index.html"), "w", encoding="utf-8") as f:
        f.write(ENTRY.format(codes=json.dumps(LANGS), links=links))

    core = os.environ.get("PLATFORMIO_CORE_DIR") or os.path.expanduser("~/.platformio")
    boot_app0 = os.path.join(core, "packages", "framework-arduinoespressif32", "tools", "partitions", "boot_app0.bin")
    builds = []
    for env, chip, boot in BOARDS:
        src = os.path.join(ROOT, ".pio", "build", env)
        files = [("bootloader.bin", boot, src), ("partitions.bin", 0x8000, src),
                 ("boot_app0.bin", 0xE000, os.path.dirname(boot_app0)), ("firmware.bin", 0x10000, src)]
        missing = [n for n, _, d in files if not os.path.exists(os.path.join(d, n))]
        if missing:
            print(f"{chip} : absent ({', '.join(missing)})")
            if strict:
                sys.exit(1)
            continue
        dest = os.path.join(out, "firmware", env)
        os.makedirs(dest)
        for n, _, d in files:
            shutil.copy(os.path.join(d, n), dest)
        builds.append({"chipFamily": chip, "parts": [{"path": f"{env}/{n}", "offset": o} for n, o, _ in files]})
        print(f"{chip} : ajouté")
    os.makedirs(os.path.join(out, "firmware"), exist_ok=True)
    with open(os.path.join(out, "firmware", "manifest.json"), "w") as f:
        # Demander avant d'effacer : une mise à jour garde les réglages.
        json.dump({"name": "Vesper", "version": version, "new_install_prompt_erase": True,
                   "new_install_improv_wait_time": 0, "builds": builds}, f, indent=1)
    print(f"Site : {out}")


main()
