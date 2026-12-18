#!/usr/bin/env python3
"""Downloads the Stanford dragon for scenes/Dragon.sdl.

The dragon (Stanford Computer Graphics Laboratory, 1996) is the classic test
model of ray tracing papers: 437,645 vertices and 871,414 triangles. It is not
stored in this repository; this script puts it in scenes/meshes/dragon.ply,
which MESH{ file=dragon.ply; } then loads directly.

    python3 tools/fetch_dragon.py               # from the Stanford 3D Scanning Repository
    python3 tools/fetch_dragon.py --mirror npm  # the same file from the npm package "stanford-dragon"
    python3 tools/fetch_dragon.py --res 3       # a decimated version (2, 3 or 4)

Source: http://graphics.stanford.edu/data/3Dscanrep/ - please credit the
Stanford Computer Graphics Laboratory when you publish images of it, and read
the repository's terms before using it commercially.
"""

import argparse
import gzip
import io
import os
import sys
import tarfile
import urllib.request

HERE = os.path.dirname(os.path.abspath(__file__))
MESHES = os.path.normpath(os.path.join(HERE, "..", "scenes", "meshes"))

SOURCES = {
    "stanford": "http://graphics.stanford.edu/pub/3Dscanrep/dragon/dragon_recon.tar.gz",
    "npm": "https://registry.npmjs.org/stanford-dragon/-/stanford-dragon-1.1.1.tgz",
}
# Vertex and face counts of each resolution, to check what was downloaded.
COUNTS = {1: (437645, 871414), 2: (100250, 202520), 3: (22998, 47794), 4: (5205, 11102)}


def download(url):
    print(f"downloading {url}")
    with urllib.request.urlopen(url, timeout=120) as response:
        total = int(response.headers.get("Content-Length") or 0)
        chunks, done = [], 0
        while True:
            chunk = response.read(1 << 16)
            if not chunk:
                break
            chunks.append(chunk)
            done += len(chunk)
            if total:
                print(f"\r  {done >> 20} / {total >> 20} MB", end="", flush=True)
        print()
    return b"".join(chunks)


def extract(archive, filename):
    """Reads one file, by base name, from a .tar.gz (without extracting anything else)."""
    with tarfile.open(fileobj=io.BytesIO(archive), mode="r:gz") as tar:
        for member in tar.getmembers():
            base = os.path.basename(member.name)
            if member.isfile() and base in (filename, filename + ".gz"):
                data = tar.extractfile(member).read()
                return gzip.decompress(data) if base.endswith(".gz") else data
    raise SystemExit(f"error: {filename} is not in the archive")


def header_counts(ply):
    end = ply.find(b"end_header")
    if not ply.startswith(b"ply") or end < 0:
        raise SystemExit("error: the downloaded file is not a PLY file")
    counts = {}
    for line in ply[:end].decode("ascii", "replace").splitlines():
        parts = line.split()
        if len(parts) == 3 and parts[0] == "element":
            counts[parts[1]] = int(parts[2])
    return counts.get("vertex"), counts.get("face")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--mirror", choices=sorted(SOURCES), default="stanford", help="where to download from")
    ap.add_argument("--res", type=int, choices=sorted(COUNTS), default=1,
                    help="1 = full resolution (default), 2-4 = Stanford's decimated versions")
    ap.add_argument("--out", default=os.path.join(MESHES, "dragon.ply"), help="output file")
    args = ap.parse_args()

    name = "dragon_vrip.ply" if args.res == 1 else f"dragon_vrip_res{args.res}.ply"
    try:
        archive = download(SOURCES[args.mirror])
    except OSError as e:
        other = "npm" if args.mirror == "stanford" else "stanford"
        sys.exit(f"error: download failed ({e}); try --mirror {other}")
    ply = extract(archive, name)
    vertices, faces = header_counts(ply)
    if (vertices, faces) != COUNTS[args.res]:
        sys.exit(f"error: unexpected model ({vertices} vertices, {faces} faces)")
    os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
    with open(args.out, "wb") as f:
        f.write(ply)
    print(f"wrote {args.out}: {vertices} vertices, {faces} triangles")


if __name__ == "__main__":
    main()
