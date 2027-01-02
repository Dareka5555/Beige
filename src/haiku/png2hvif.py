"""Turn pixel art into a Haiku vector icon (HVIF): one shape per colour,
whose paths are the traced outlines of that colour's pixel regions (outer
outlines counter-clockwise, holes clockwise, so any fill rule works).

Below 30 pixels (Deskbar's menus and Tracker's lists are 16) the traced art
only blurs, so SMALL is shown there instead: the same case, B, drive slot and
light drawn on a 16x16 grid. Haiku picks by the shapes' level of detail.

usage: png2hvif.py in.png out.rdef   (src/CMakeLists.txt adds the signature)
       png2hvif.py Beige.rdef Beige.rdef   keep the large icon, draw SMALL anew"""
import re
import sys
from PIL import Image


def box(x0, y0, x1, y1, cut=0):
    """A rectangle with its corners cut off."""
    if not cut:
        return [(x0, y0), (x0, y1), (x1, y1), (x1, y0)]
    c, d = cut, cut * 0.3
    return [(x0, y0 + c), (x0, y1 - c), (x0 + d, y1 - d), (x0 + c, y1), (x1 - c, y1), (x1 - d, y1 - d),
            (x1, y1 - c), (x1, y0 + c), (x1 - d, y0 + d), (x1 - c, y0), (x0 + c, y0), (x0 + d, y0 + d)]


# The small icon, bottom to top: colour, polygons (pixels of 16x16; holes the other way round).
SMALL = [
    ((0x5E, 0x50, 0x36), [box(0, 0, 16, 16, 3)]),                # outline
    ((0xFF, 0xFA, 0xEC), [box(1, 1, 15, 15, 2)]),                # the case's lit edge
    ((0xEF, 0xE4, 0xC8), [[(2, 2), (2, 11), (15, 11), (15, 3), (14, 2)]]),
    ((0xCF, 0xBD, 0x95), [[(1, 11), (1, 13), (3, 15), (13, 15), (15, 13), (15, 11)]]),  # the drive's part
    ((0x3A, 0x30, 0x20), [                                       # B
        [(4, 3), (4, 4), (5, 4), (5, 9), (4, 9), (4, 10), (11, 10), (12, 9), (12, 7.5), (11, 6.5),
         (12, 5.5), (12, 4), (11, 3)],
        [(7, 4), (10, 4), (10, 6), (7, 6)],
        [(7, 7), (10, 7), (10, 9), (7, 9)]]),
    ((0x3A, 0x30, 0x20), [box(7, 12, 13, 13)]),                  # drive slot
    ((0xEF, 0xE4, 0xC8), [box(7, 13, 13, 14)]),
    ((0x1F, 0x7A, 0x36), [box(3, 12, 5, 14)]),                   # light
    ((0x4F, 0xDC, 0x74), [box(3, 12, 4.5, 13.5)]),
]
LOD = 29  # of 63.75 per scale 1 (64 pixels): between 29 and 30 pixels


def outlines(mask, w, h):
    """Closed boundary loops of the set pixels, as lists of corner points,
    with the region on the left of each edge."""
    edges = {}  # start corner -> list of end corners
    def add(a, b):
        edges.setdefault(a, []).append(b)
    for y in range(h):
        for x in range(w):
            if not mask[y][x]:
                continue
            if y == 0 or not mask[y - 1][x]:
                add((x + 1, y), (x, y))          # top edge, right to left
            if y == h - 1 or not mask[y + 1][x]:
                add((x, y + 1), (x + 1, y + 1))  # bottom, left to right
            if x == 0 or not mask[y][x - 1]:
                add((x, y), (x, y + 1))          # left, downwards
            if x == w - 1 or not mask[y][x + 1]:
                add((x + 1, y + 1), (x + 1, y))  # right, upwards
    loops = []
    while edges:
        start = next(iter(edges))
        loop = [start]
        cur = start
        prev_dir = None
        while True:
            outs = edges[cur]
            if len(outs) > 1 and prev_dir is not None:
                # at a pinch corner, turn so the loops stay simple
                def turn(o):
                    d = (o[0] - cur[0], o[1] - cur[1])
                    return prev_dir[0] * d[1] - prev_dir[1] * d[0]
                outs.sort(key=turn)
                nxt = outs.pop(0)
            else:
                nxt = outs.pop(0)
            if not outs:
                del edges[cur]
            prev_dir = (nxt[0] - cur[0], nxt[1] - cur[1])
            cur = nxt
            if cur == start and start not in edges:
                break
            if cur == start:
                break
            loop.append(cur)
        # drop the corners on straight runs
        pts = []
        n = len(loop)
        for i in range(n):
            a, b, c = loop[i - 1], loop[i], loop[(i + 1) % n]
            if (b[0] - a[0]) * (c[1] - b[1]) - (b[1] - a[1]) * (c[0] - b[0]) != 0:
                pts.append(b)
        loops.append(pts)
    return loops


def coord(v):
    """HVIF coordinate: one byte for whole numbers in -32..95, else two."""
    if v == int(v) and -32 <= v <= 95:
        return bytes([int(v) + 32])
    raw = int(round((v + 128.0) * 102.0)) | 0x8000
    return bytes([raw >> 8, raw & 0xff])


def trace(src):
    """The large icon from a picture: its styles, paths and shapes (style, paths)."""
    im = Image.open(src).convert('RGBA')
    w, h = im.size
    scale = 64.0 / w
    px = im.load()
    colours = {}
    for y in range(h):
        for x in range(w):
            p = px[x, y]
            if p[3] == 0:
                continue
            colours.setdefault(p, []).append((x, y))

    styles, paths, shapes = [], [], []
    order = sorted(colours.items(), key=lambda kv: -len(kv[1]))
    for index, (colour, pixels) in enumerate(order):
        # The colours drawn later paint over this one: grow its region over
        # them where they touch it, which leaves far fewer outlines.
        later = [[False] * w for _ in range(h)]
        for _, other in order[index + 1:]:
            for x, y in other:
                later[y][x] = True
        mask = [[False] * w for _ in range(h)]
        stack = list(pixels)
        for x, y in pixels:
            mask[y][x] = True
        while stack:
            x, y = stack.pop()
            for nx, ny in ((x + 1, y), (x - 1, y), (x, y + 1), (x, y - 1)):
                if 0 <= nx < w and 0 <= ny < h and later[ny][nx] and not mask[ny][nx]:
                    mask[ny][nx] = True
                    stack.append((nx, ny))
        loops = outlines(mask, w, h)
        style_index = len(styles)
        r, g, b, a = colour
        styles.append(bytes([3, r, g, b]) if a == 255 else bytes([1, r, g, b, a]))  # solid colour (no alpha / RGBA)
        first = len(paths)
        for loop in loops:
            assert len(loop) <= 255, len(loop)
            body = bytes([0x02 | 0x08, len(loop)])  # closed, no curves
            for x, y in loop:
                body += coord(x * scale) + coord(y * scale)
            paths.append(body)
        shapes.append((style_index, list(range(first, len(paths)))))

    return styles, paths, shapes


def read(src):
    """The same from a .rdef this script wrote, without SMALL."""
    with open(src) as f:
        data = bytes.fromhex(''.join(re.findall(r'\$"([0-9A-Fa-f]+)"', f.read())))
    pos = 4

    def take(n):
        nonlocal pos
        pos += n
        return data[pos - n:pos]

    styles = [data[pos:pos + 1] + take({3: 4, 1: 5}[data[pos]])[1:] for _ in range(take(1)[0])]
    paths = []
    for _ in range(take(1)[0]):
        start = pos
        for _ in range(2 * take(2)[1]):
            take(2 if data[pos] & 0x80 else 1)
        paths.append(data[start:pos])
    shapes = []
    for _ in range(take(1)[0]):
        _, style, count = take(3)
        ids = list(take(count))
        lod = take(2) if take(1)[0] & 8 else None
        if lod is None or lod[0]:
            shapes.append((style, ids))
    assert pos == len(data)
    keep_styles = 1 + max(style for style, _ in shapes)
    keep_paths = 1 + max(max(ids) for _, ids in shapes)
    return styles[:keep_styles], paths[:keep_paths], shapes


def main():
    src, out = sys.argv[1], sys.argv[2]
    styles, paths, shapes = read(src) if src.endswith('.rdef') else trace(src)
    large = len(shapes)
    for (r, g, b), polygons in SMALL:
        first = len(paths)
        for polygon in polygons:
            body = bytes([0x02 | 0x08, len(polygon)])
            for x, y in polygon:
                body += coord(x * 4) + coord(y * 4)
            paths.append(body)
        shapes.append((len(styles), list(range(first, len(paths)))))
        styles.append(bytes([3, r, g, b]))

    print(f'{len(styles)} styles, {len(paths)} paths, {len(shapes)} shapes')
    assert len(styles) < 256 and len(paths) < 256 and len(shapes) < 256

    data = b'ncif'
    data += bytes([len(styles)]) + b''.join(styles)
    data += bytes([len(paths)]) + b''.join(paths)
    data += bytes([len(shapes)])
    for index, (style, path_ids) in enumerate(shapes):
        lod = [LOD, 255] if index < large else [0, LOD]
        data += bytes([10, style, len(path_ids)]) + bytes(path_ids) + bytes([8] + lod)  # path source, level of detail
    print(len(data), 'bytes')

    hexs = data.hex()
    lines = [hexs[i:i + 64] for i in range(0, len(hexs), 64)]
    with open(out, 'w', newline='\n') as f:
        f.write('/* The Beige icon as a Haiku vector icon, made by png2hvif.py: one shape per\n'
                '   colour, traced from a 32x32 picture, and below 30 pixels the drawing in\n'
                '   that script (SMALL). */\n\n')
        f.write('resource app_flags B_MULTIPLE_LAUNCH;\n\n')
        f.write('resource vector_icon array {\n')
        for line in lines:
            f.write('\t$"%s"\n' % line.upper())
        f.write('};\n')


if __name__ == '__main__':
    main()
