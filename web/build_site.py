#!/usr/bin/env python3
"""Assembles the web version into one folder that any static web server can serve.

    python3 web/build_site.py <wasm build dir> <output dir>

The wasm build dir is where `emcmake cmake` + `cmake --build` put rtweb.js and
rtweb.wasm. The output holds the page, the renderer, every scene with its
textures and meshes, and scenes/index.json: the list of scenes the page offers,
with a title, a description and render settings that suit the browser.
The Stanford dragon is not included (it is not part of the repository either);
visitors who have it can drop dragon.ply onto the page.
"""

import json
import re
import shutil
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
WEB = ROOT / "web"
SCENES = ROOT / "RayTracer" / "scenes"
PAGE_FILES = ["index.html", "style.css", "app.js", "worker.js", "gpu.js", "trace.wgsl"]
SKIP = re.compile(r"^dragon.*\.ply$", re.IGNORECASE)

# The showcase scenes, in menu order. Settings are a quick first render in a
# browser (samples on the CPU, gpuSamples on the GPU); the visitor can raise them.
SHOWCASE = {
    "Temple.sdl": {
        "description": "8,038 objects: fluted columns carved by CSG, glass lanterns, rippled water, "
                       "amphora meshes and a gold sphereflake of 7,381 spheres.",
        "settings": {"width": 960, "height": 540, "samples": 4, "gpuSamples": 36, "depth": 6, "lightSamples": 1},
    },
    "Gallery.sdl": {
        "description": "8,121 objects: a copper Menger sponge of 8,000 boxes, a mirror wall, "
                       "CSG sculptures in coloured glass and a chrome torus-knot mesh.",
        "settings": {"width": 960, "height": 540, "samples": 4, "gpuSamples": 36, "depth": 8, "lightSamples": 1},
    },
    "Example.sdl": {
        "description": "The small example from the README: a good place to start editing.",
        "settings": {"width": 640, "height": 400, "samples": 16, "gpuSamples": 64, "depth": 4, "lightSamples": 1},
    },
    "Dragon.sdl": {
        "description": "The Stanford dragon three times (2.6 million triangles). The model is not hosted here: "
                       "run RayTracer/tools/fetch_dragon.py and drop dragon.ply onto this page.",
        "settings": {"width": 640, "height": 360, "samples": 4, "gpuSamples": 16, "depth": 10, "lightSamples": 1},
    },
}
CLASSIC_SETTINGS = {"width": 512, "height": 512, "samples": 4, "gpuSamples": 16, "depth": 4, "lightSamples": 1}


def title_of(path: Path) -> str:
    """'// TEMPLE: a sunlit ...' gives 'Temple'; otherwise the file name, with spaces."""
    first = path.read_text(encoding="utf-8", errors="replace").split("\n", 1)[0]
    m = re.match(r"\s*//\s*([A-Z][A-Z0-9 ]*):", first)
    if m:
        return m.group(1).strip().title()
    words = re.sub(r"(?<=[a-z0-9])(?=[A-Z])|(?<=[a-z])(?=[0-9])", " ", path.stem)
    return words.replace("Substracted", "Subtracted").replace("Obj ", "Object ")


def main() -> int:
    if len(sys.argv) != 3:
        print(__doc__.strip(), file=sys.stderr)
        return 2
    build, out = Path(sys.argv[1]), Path(sys.argv[2])
    for name in ("rtweb.js", "rtweb.wasm"):
        if not (build / name).is_file():
            print(f"error: {build / name} not found; build the rtweb target with emcmake first", file=sys.stderr)
            return 1

    if out.exists():
        shutil.rmtree(out)
    (out / "scenes").mkdir(parents=True)
    for name in PAGE_FILES:
        shutil.copy2(WEB / name, out / name)
    for name in ("rtweb.js", "rtweb.wasm"):
        shutil.copy2(build / name, out / name)
    (out / ".nojekyll").touch()  # serve every file as is

    files = []
    for src in sorted(SCENES.rglob("*")):
        if not src.is_file() or SKIP.match(src.name):
            continue
        rel = src.relative_to(SCENES).as_posix()
        dst = out / "scenes" / rel
        dst.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(src, dst)
        if src.suffix.lower() != ".sdl":
            files.append("scenes/" + rel)

    scenes = []
    for name, extra in SHOWCASE.items():
        if (SCENES / name).is_file():
            scenes.append({"path": name, "title": title_of(SCENES / name), "group": "Showcase", **extra})
    for path in sorted((SCENES / "classic").glob("*.sdl"), key=lambda p: p.name.lower()):
        scenes.append({
            "path": "classic/" + path.name, "title": title_of(path), "group": "Scenes from 2017",
            "description": "One of the test scenes from the 2017 thesis.",
            "settings": CLASSIC_SETTINGS,
        })

    index = {"defaultScene": scenes[0]["path"], "scenes": scenes, "files": files}
    (out / "scenes" / "index.json").write_text(json.dumps(index, indent=1) + "\n", encoding="utf-8")
    size = sum(f.stat().st_size for f in out.rglob("*") if f.is_file())
    print(f"{out}: {len(scenes)} scenes, {len(files)} textures and meshes, {size / 1e6:.1f} MB")
    return 0


if __name__ == "__main__":
    sys.exit(main())
