#!/usr/bin/env python3
"""Migrates a scene written for the 2017 ray tracer to the current version.

The 2017 renderer rotated objects *before* scaling them, so DIMENSIONS were
measured along the world axes after rotation. The current renderer scales
along the object's own axes first (the usual convention, which keeps rotated
boxes rectangular). For objects rotated by multiples of 90 degrees this
script swaps the DIMENSIONS values so the object keeps exactly the same
shape. Objects rotated by other angles were skewed in 2017; they keep their
DIMENSIONS and now come out as properly rotated shapes.

It also turns the "disabled by inserting a slash" lines (W/ALL;) into real
comments, drops keys that never had an effect, turns texture=1 into the
checkerboard it was meant to be, and adds missing closing brackets.

Usage: migrate_2017_scene.py old.sdl [new.sdl]   (in-place when no output)
"""
import math
import re
import sys


def rotation_matrix(deg):
    """R = Rz * Ry * Rx (x applied first), as in the renderer."""
    ax, ay, az = (math.radians(d) for d in deg)
    cx, sx, cy, sy, cz, sz = math.cos(ax), math.sin(ax), math.cos(ay), math.sin(ay), math.cos(az), math.sin(az)
    rx = [[1, 0, 0], [0, cx, -sx], [0, sx, cx]]
    ry = [[cy, 0, sy], [0, 1, 0], [-sy, 0, cy]]
    rz = [[cz, -sz, 0], [sz, cz, 0], [0, 0, 1]]
    mul = lambda a, b: [[sum(a[i][k] * b[k][j] for k in range(3)) for j in range(3)] for i in range(3)]
    return mul(rz, mul(ry, rx))


def axis_permutation(r):
    """For a signed permutation matrix, local axis i -> world axis perm[i]; else None."""
    perm = []
    for i in range(3):
        col = [abs(r[j][i]) for j in range(3)]
        j = max(range(3), key=lambda k: col[k])
        if abs(col[j] - 1) > 1e-9 or any(col[k] > 1e-9 for k in range(3) if k != j):
            return None
        perm.append(j)
    return perm


def read_abc(body):
    vals = {'a': 0.0, 'b': 0.0, 'c': 0.0}
    for key, val in re.findall(r'\b([abc])=([^;\n)]*)', body):
        vals[key] = float(val) if val.strip() else 0.0
    return [vals['a'], vals['b'], vals['c']]


def fix_object(match):
    block = match.group(0)
    rot = re.search(r'ROTATION\(([^)]*)\)', block)
    dims = re.search(r'DIMENSIONS\(([^)]*)\)', block)
    if not rot or not dims:
        return block
    angles = read_abc(rot.group(1))
    perm = axis_permutation(rotation_matrix(angles))
    if perm is None or perm == [0, 1, 2]:
        return block
    world = read_abc(dims.group(1))
    local = [world[perm[i]] for i in range(3)]
    if local == world:
        return block
    fmt = lambda v: ('%g' % v)
    new_body = dims.group(1)
    for key, value in zip('abc', local):
        new_body = re.sub(r'\b%s=[^;\n)]*' % key, '%s=%s' % (key, fmt(value)), new_body, count=1)
    note = '\t// DIMENSIONS reordered from (%s) for the scale-then-rotate convention\n' % ', '.join(fmt(v) for v in world)
    # Positions from re.search on `block` are relative to the block itself.
    line_start = block.rfind('\n', 0, dims.start()) + 1
    indent = re.match(r'[ \t]*', block[line_start:]).group(0)
    block = block[:dims.start(1)] + new_body + block[dims.end(1):]
    return block[:line_start] + indent + note.lstrip('\t') + block[line_start:]


def migrate(text):
    # 1. Lines "disabled" in 2017 by inserting a slash become comments.
    text = re.sub(r'^([ \t]*)([A-Za-z]+/[A-Za-z][^\n]*)$',
                  lambda m: '%s// %s  (disabled in the original scene)' % (m.group(1), m.group(2).replace('/', '')),
                  text, flags=re.M)
    # 2. alpha/beta/gamma inside POSITION never did anything.
    text = re.sub(r'^[ \t]*(alpha|beta|gamma)=[^\n]*\n', '', text, flags=re.M)
    # 3. texture=1 was meant to select the checkerboard.
    text = re.sub(r'\btexture=1;', 'checker=1;', text)
    # 4. Keep the geometry identical under the new transform order.
    text = re.sub(r'\b(BAR|SPHERE|CYLINDER|CONE)\{[^{}]*\}', fix_object, text)
    # 5. Close what the old parser silently left open.
    body = text.rstrip()
    closed_list = body.endswith(']')
    if closed_list:
        body = body[:-1].rstrip()
    missing = len(re.findall(r'BOOL<', body)) - len(re.findall(r'^[ \t]*>', body, flags=re.M))
    body += ''.join('\n\t>' for _ in range(max(0, missing)))
    return body + '\n]\n'


def main():
    if len(sys.argv) not in (2, 3):
        print(__doc__)
        return 2
    src = sys.argv[1]
    dst = sys.argv[2] if len(sys.argv) == 3 else src
    with open(src, encoding='utf-8') as f:
        text = f.read()
    with open(dst, 'w', encoding='utf-8', newline='\n') as f:
        f.write(migrate(text))
    return 0


if __name__ == '__main__':
    sys.exit(main())
