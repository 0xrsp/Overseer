# Overseer logo ("hub", option 7A of assets/logo-options): on a graphite tile, a center disc coordinating three
# satellites on a broken orbit. Graphite gradients only. Writes the app icon (PNG-compressed .ico, 16..256 px), a
# 256 px PNG preview and the SVG. Small sizes get a heavier orbit and bigger satellites (params()) so 16..24 px stay
# crisp. Standard library only:  python -I tools/gen_logo.py <repo dir> [preview.png]
# The title bar draws the same shapes (src/app/shell.cpp app_mark): keep the numbers in sync.
import math, os, struct, sys, zlib

TILE_R = 0.225                                          # tile corner radius (fraction of the side)
TILE = ((0x46, 0x46, 0x46), (0x10, 0x10, 0x10))         # tile gradient, top left -> bottom right
ORBIT = ((0xD4, 0xD4, 0xD4), (0x73, 0x73, 0x73))        # orbit gradient, same direction (from 0.2 to 0.8)
ORBIT_SMALL = ((0xE8, 0xE8, 0xE8), (0xA0, 0xA0, 0xA0))  # ... at 16 px (lighter: thin strokes lose contrast)
SAT = ((0xF5, 0xF5, 0xF5), (0xD4, 0xD4, 0xD4))          # satellites, same direction (from 0.2 to 0.8)
CORE = ((0xFA, 0xFA, 0xFA), (0xE5, 0xE5, 0xE5))         # center disc, over its own box (0.4 .. 0.6)
ORBIT_R = 0.29                                          # orbit radius
SAT_ANGLES = (-45.0, 75.0, 190.0)                       # satellite angles, degrees clockwise from +x (y down)


def small_t(size):
    return min(max((size - 16) / 32.0, 0.0), 1.0)       # 0 at 16 px .. 1 from 48 px up


def params(size):
    """(orbit width, satellite radii, gap around satellites, center radius) for an image of `size` px."""
    t = small_t(size)
    mix = lambda small, large: small + (large - small) * t
    return (mix(0.085, 0.042),
            (mix(0.105, 0.072), mix(0.09, 0.058), mix(0.095, 0.062)),
            mix(0.05, 0.035),
            mix(0.14, 0.115))


def orbit_colors(size):
    t = small_t(size)
    return lerp(ORBIT_SMALL[0], ORBIT[0], t), lerp(ORBIT_SMALL[1], ORBIT[1], t)


def satellites(size):
    _, radii, _, _ = params(size)
    return [(0.5 + ORBIT_R * math.cos(math.radians(a)), 0.5 + ORBIT_R * math.sin(math.radians(a)), r)
            for a, r in zip(SAT_ANGLES, radii)]


# ---- raster: signed distance -> coverage, supersampled ----------------------------------------------------------------

def lerp(c0, c1, t):
    t = min(max(t, 0.0), 1.0)
    return tuple(c0[i] + (c1[i] - c0[i]) * t for i in range(3))


def cov(d, px):
    return min(max(0.5 - d / px, 0.0), 1.0)


def d_tile(x, y):
    qx = abs(x - 0.5) - (0.5 - TILE_R)
    qy = abs(y - 0.5) - (0.5 - TILE_R)
    return math.hypot(max(qx, 0.0), max(qy, 0.0)) + min(max(qx, qy), 0.0) - TILE_R


def sample(x, y, px, size, sats):
    """Premultiplied (r, g, b, a) at (x, y) of the unit square; px = sample spacing."""
    w, _, gap, core = params(size)
    layers = []
    layers.append((cov(d_tile(x, y), px), lerp(*TILE, (x + y) * 0.5)))
    rc = math.hypot(x - 0.5, y - 0.5)
    ring = cov(abs(rc - ORBIT_R) - w * 0.5, px)
    for sx, sy, r in sats:
        ring *= 1.0 - cov(math.hypot(x - sx, y - sy) - r - gap, px)
    layers.append((ring, lerp(*orbit_colors(size), (x + y - 0.4) / 1.2)))
    sat = max(cov(math.hypot(x - sx, y - sy) - r, px) for sx, sy, r in sats)
    layers.append((sat, lerp(*SAT, (x + y - 0.4) / 1.2)))
    layers.append((cov(rc - core, px), lerp(*CORE, (x + y - 0.8) / 0.4)))
    r = g = b = a = 0.0
    for c, col in layers:
        if c <= 0:
            continue
        k = 1.0 - c
        r, g, b, a = col[0] * c + r * k, col[1] * c + g * k, col[2] * c + b * k, c + a * k
    return r, g, b, a


def render(size):
    ss = 4 if size <= 48 else 2
    n = size * ss
    px = 1.0 / n
    sats = satellites(size)
    rows = []
    for py in range(size):
        row = bytearray()
        for qx in range(size):
            acc = [0.0, 0.0, 0.0, 0.0]
            for sy in range(ss):
                for sx in range(ss):
                    s = sample((qx * ss + sx + 0.5) * px, (py * ss + sy + 0.5) * px, px, size, sats)
                    for i in range(4):
                        acc[i] += s[i]
            a = acc[3]
            if a <= 0:
                row += b"\0\0\0\0"
            else:
                row += bytes((min(255, round(acc[0] / a)), min(255, round(acc[1] / a)), min(255, round(acc[2] / a)),
                              min(255, round(a / (ss * ss) * 255))))
        rows.append(bytes(row))
    return rows


def png(w, h, rows):
    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data) & 0xFFFFFFFF)
    raw = b"".join(b"\0" + r for r in rows)
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0)) +
            chunk(b"IDAT", zlib.compress(raw, 9)) + chunk(b"IEND", b""))


def ico(images):
    head = struct.pack("<HHH", 0, 1, len(images))
    offset = 6 + 16 * len(images)
    entries, blobs = b"", b""
    for size, data in images:
        entries += struct.pack("<BBBBHHII", size % 256, size % 256, 0, 0, 1, 32, len(data), offset)
        blobs += data
        offset += len(data)
    return head + entries + blobs


def svg():
    f = lambda v: f"{v * 256:.2f}".rstrip("0").rstrip(".")
    h = lambda c: "#%02X%02X%02X" % c
    w, _, gap, core = params(256)
    sats = satellites(256)
    grad = lambda i, x1, x2, c: (f'<linearGradient id="{i}" gradientUnits="userSpaceOnUse" x1="{f(x1)}" y1="{f(x1)}" '
                                 f'x2="{f(x2)}" y2="{f(x2)}"><stop offset="0" stop-color="{h(c[0])}"/>'
                                 f'<stop offset="1" stop-color="{h(c[1])}"/></linearGradient>')
    cut = "".join(f'<circle cx="{f(x)}" cy="{f(y)}" r="{f(r + gap)}" fill="#000"/>' for x, y, r in sats)
    discs = "\n  ".join(f'<circle cx="{f(x)}" cy="{f(y)}" r="{f(r)}" fill="url(#sat)"/>' for x, y, r in sats)
    return f"""<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 256 256" width="256" height="256">
  <!-- Overseer logo (tools/gen_logo.py) -->
  <defs>
    {grad("tile", 0, 1, TILE)}
    {grad("orbit", 0.2, 0.8, ORBIT)}
    {grad("sat", 0.2, 0.8, SAT)}
    {grad("core", 0.4, 0.6, CORE)}
    <mask id="gaps" maskUnits="userSpaceOnUse" x="0" y="0" width="256" height="256"><rect width="256" height="256" fill="#FFF"/>{cut}</mask>
  </defs>
  <rect width="256" height="256" rx="{f(TILE_R)}" fill="url(#tile)"/>
  <circle cx="128" cy="128" r="{f(ORBIT_R)}" fill="none" stroke="url(#orbit)" stroke-width="{f(w)}" mask="url(#gaps)"/>
  {discs}
  <circle cx="128" cy="128" r="{f(core)}" fill="url(#core)"/>
</svg>
"""


def preview(path, frames):
    """The icon frames side by side, actual size, on a dark and a light strip."""
    pad, sizes = 12, [s for s, _ in frames]
    w = pad + sum(s + pad for s in sizes)
    h = 2 * (max(sizes) + 2 * pad)
    bgs = ((0x1C, 0x1D, 0x21), (0xF4, 0xF4, 0xF6))
    canvas = [[list(bgs[0 if y < h // 2 else 1]) for _ in range(w)] for y in range(h)]
    for band in range(2):
        x = pad
        for size, rows in frames:
            y0 = band * (h // 2) + pad + (max(sizes) - size) // 2
            for iy, row in enumerate(rows):
                for ix in range(size):
                    r, g, b, a = row[ix * 4:ix * 4 + 4]
                    p = canvas[y0 + iy][x + ix]
                    k = a / 255.0
                    for i, c in enumerate((r, g, b)):
                        p[i] = c * k + p[i] * (1 - k)
            x += size + pad
    out = [bytes(v for p in row for v in (round(p[0]), round(p[1]), round(p[2]), 255)) for row in canvas]
    with open(path, "wb") as fh:
        fh.write(png(w, h, out))


def main():
    repo = sys.argv[1] if len(sys.argv) > 1 else "."
    os.makedirs(os.path.join(repo, "assets"), exist_ok=True)
    images, frames = [], []
    for size in (16, 20, 24, 32, 40, 48, 64, 128, 256):
        rows = render(size)
        data = png(size, size, rows)
        images.append((size, data))
        if size in (16, 24, 32, 48, 256):
            frames.append((size, rows))
        if size == 256:
            with open(os.path.join(repo, "assets", "overseer-logo-256.png"), "wb") as f:
                f.write(data)
    with open(os.path.join(repo, "src", "app", "overseer.ico"), "wb") as f:
        f.write(ico(images))
    with open(os.path.join(repo, "assets", "overseer-logo.svg"), "w", newline="\n") as f:
        f.write(svg())
    if len(sys.argv) > 2:
        preview(sys.argv[2], frames)


if __name__ == "__main__":
    main()
