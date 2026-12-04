# Overseer logo ("hub", option 7A of assets/logo-options): a center disc coordinating three satellites on a broken
# orbit, light graphite / white gradients on transparency (no tile). Writes the app icon (PNG-compressed .ico,
# 16..256 px), a 256 px PNG and the SVG. The mark is fitted to the frame by its own bounding box (it is not
# symmetric), and gets a soft dark shadow / edge so the white shapes stay visible on a white desktop. Small sizes get a
# heavier orbit and bigger satellites (params()) so 16..24 px stay crisp. Standard library only:
#   python -I tools/gen_logo.py <repo dir> [preview.png]
# The title bar draws the same shapes (src/app/shell.cpp app_mark, tinted by theme, no shadow): keep the numbers in
# sync. Shape coordinates are in "mark units": the unit square the shapes were designed in (orbit around 0.5, 0.5).
import math, os, struct, sys, zlib

ORBIT = ((0xD4, 0xD4, 0xD4), (0x73, 0x73, 0x73))        # orbit gradient, top left -> bottom right (from 0.2 to 0.8)
ORBIT_SMALL = ((0xE8, 0xE8, 0xE8), (0xA0, 0xA0, 0xA0))  # ... at 16 px (lighter: thin strokes lose contrast)
SAT = ((0xF5, 0xF5, 0xF5), (0xD4, 0xD4, 0xD4))          # satellites, same direction (from 0.2 to 0.8)
CORE = ((0xFA, 0xFA, 0xFA), (0xE5, 0xE5, 0xE5))         # center disc, over its own box (0.4 .. 0.6)
ORBIT_R = 0.29                                          # orbit radius
SAT_ANGLES = (-45.0, 75.0, 190.0)                       # satellite angles, degrees clockwise from +x (y down)
SHADOW = 0.45                                           # shadow opacity (black) at the shapes' edge


def shadow_blur(size):
    """(sigma, y offset) of the shadow in px: a dark edge at 16 px, a soft drop shadow at 256 px."""
    return 0.3 + size / 90.0, size // 64


def small_t(unit_px):
    return min(max((unit_px - 16) / 32.0, 0.0), 1.0)    # 0 at 16 px .. 1 from 48 px up (size of the mark unit)


def params(unit_px):
    """(orbit width, satellite radii, gap around satellites, center radius) for a mark unit of `unit_px` px."""
    t = small_t(unit_px)
    mix = lambda small, large: small + (large - small) * t
    return (mix(0.085, 0.042),
            (mix(0.105, 0.072), mix(0.09, 0.058), mix(0.095, 0.062)),
            mix(0.05, 0.035),
            mix(0.14, 0.115))


def orbit_colors(unit_px):
    t = small_t(unit_px)
    return lerp(ORBIT_SMALL[0], ORBIT[0], t), lerp(ORBIT_SMALL[1], ORBIT[1], t)


def satellites(unit_px):
    _, radii, _, _ = params(unit_px)
    return [(0.5 + ORBIT_R * math.cos(math.radians(a)), 0.5 + ORBIT_R * math.sin(math.radians(a)), r)
            for a, r in zip(SAT_ANGLES, radii)]


def orbit_arcs(unit_px):
    """Drawn orbit arcs as (from, to) radians: the orbit is broken around each satellite."""
    _, radii, gap, _ = params(unit_px)
    half = [2.0 * math.asin((r + gap) / (2.0 * ORBIT_R)) for r in radii]
    a = [math.radians(v) for v in SAT_ANGLES]
    return [(a[i] + half[i], (a[i + 1] if i < 2 else a[0] + 2 * math.pi) - half[(i + 1) % 3]) for i in range(3)]


def bounds(unit_px):
    """Bounding box (x0, y0, x1, y1) of the shapes in mark units (app_mark computes the same)."""
    w = params(unit_px)[0]
    x0 = y0 = 1e9
    x1 = y1 = -1e9
    for a0, a1 in orbit_arcs(unit_px):
        for i in range(65):
            a = a0 + (a1 - a0) * i / 64.0
            x, y, r = 0.5 + ORBIT_R * math.cos(a), 0.5 + ORBIT_R * math.sin(a), w * 0.5
            x0, y0, x1, y1 = min(x0, x - r), min(y0, y - r), max(x1, x + r), max(y1, y + r)
    for x, y, r in satellites(unit_px):
        x0, y0, x1, y1 = min(x0, x - r), min(y0, y - r), max(x1, x + r), max(y1, y + r)
    return x0, y0, x1, y1


def fit(size):
    """(unit px, mark-unit origin) placing the mark's bounding box centered in a `size` px frame, with a margin
    for the shadow."""
    margin = max(1.0, size * 0.035)
    unit = float(size)
    for _ in range(4):                                  # unit size <-> params (heavier when small): settles fast
        x0, y0, x1, y1 = bounds(unit)
        unit = (size - 2 * margin) / max(x1 - x0, y1 - y0)
    x0, y0, x1, y1 = bounds(unit)
    return unit, ((x0 + x1) * 0.5 - size * 0.5 / unit, (y0 + y1) * 0.5 - size * 0.5 / unit)


# ---- raster: signed distance -> coverage, supersampled ----------------------------------------------------------------

def lerp(c0, c1, t):
    t = min(max(t, 0.0), 1.0)
    return tuple(c0[i] + (c1[i] - c0[i]) * t for i in range(3))


def cov(d, px):
    return min(max(0.5 - d / px, 0.0), 1.0)


def sample(x, y, px, unit, sats):
    """Premultiplied (r, g, b, a) at (x, y) in mark units; px = sample spacing in mark units."""
    w, _, gap, core = params(unit)
    layers = []
    rc = math.hypot(x - 0.5, y - 0.5)
    ring = cov(abs(rc - ORBIT_R) - w * 0.5, px)
    for sx, sy, r in sats:
        ring *= 1.0 - cov(math.hypot(x - sx, y - sy) - r - gap, px)
    layers.append((ring, lerp(*orbit_colors(unit), (x + y - 0.4) / 1.2)))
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


def blur(alpha, size, sigma):
    """Separable gaussian blur of a size x size float list."""
    rad = max(1, int(math.ceil(sigma * 3)))
    k = [math.exp(-(i * i) / (2 * sigma * sigma)) for i in range(-rad, rad + 1)]
    s = sum(k)
    k = [v / s for v in k]
    tmp = [0.0] * (size * size)
    for y in range(size):
        row = y * size
        for x in range(size):
            acc = 0.0
            for i, kv in enumerate(k):
                xx = x + i - rad
                if 0 <= xx < size:
                    acc += alpha[row + xx] * kv
            tmp[row + x] = acc
    out = [0.0] * (size * size)
    for y in range(size):
        for x in range(size):
            acc = 0.0
            for i, kv in enumerate(k):
                yy = y + i - rad
                if 0 <= yy < size:
                    acc += tmp[yy * size + x] * kv
            out[y * size + x] = acc
    return out


def render(size, shadow=True):
    """Rows of straight RGBA bytes."""
    ss = 4 if size <= 48 else 2
    unit, (ox, oy) = fit(size)
    px = 1.0 / (unit * ss)
    sats = satellites(unit)
    pix = []                                             # premultiplied floats 0..255 / alpha 0..1
    for py in range(size):
        for qx in range(size):
            acc = [0.0, 0.0, 0.0, 0.0]
            for sy in range(ss):
                for sx in range(ss):
                    s = sample(ox + (qx * ss + sx + 0.5) * px, oy + (py * ss + sy + 0.5) * px, px, unit, sats)
                    for i in range(4):
                        acc[i] += s[i]
            pix.append([v / (ss * ss) for v in acc])
    if shadow:
        # Soft shadow, a little lower: a dark edge at 16 px, a soft drop shadow at 256 px.
        sigma, dy = shadow_blur(size)
        sh = blur([p[3] for p in pix], size, sigma)
        for i, p in enumerate(pix):
            y = i // size
            src = sh[i - dy * size] if y >= dy else 0.0
            sa = min(1.0, src * 1.8) * SHADOW
            k = 1.0 - p[3]
            p[3] = p[3] + sa * k                         # black under the shapes: colors unchanged (premultiplied)
    rows = []
    for py in range(size):
        row = bytearray()
        for qx in range(size):
            r, g, b, a = pix[py * size + qx]
            if a <= 0:
                row += b"\0\0\0\0"
            else:
                row += bytes((min(255, round(r / a)), min(255, round(g / a)), min(255, round(b / a)), min(255, round(a * 255))))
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
    size = 256
    unit, (ox, oy) = fit(size)
    w, _, gap, core = params(unit)
    sats = satellites(unit)
    f = lambda v: f"{v:.2f}".rstrip("0").rstrip(".")
    X = lambda v: f((v - ox) * unit)                    # mark units -> SVG pixels
    Y = lambda v: f((v - oy) * unit)
    L = lambda v: f(v * unit)
    h = lambda c: "#%02X%02X%02X" % c
    grad = lambda i, a, b, c: (f'<linearGradient id="{i}" gradientUnits="userSpaceOnUse" x1="{X(a)}" y1="{Y(a)}" '
                               f'x2="{X(b)}" y2="{Y(b)}"><stop offset="0" stop-color="{h(c[0])}"/>'
                               f'<stop offset="1" stop-color="{h(c[1])}"/></linearGradient>')
    cut = "".join(f'<circle cx="{X(x)}" cy="{Y(y)}" r="{L(r + gap)}" fill="#000"/>' for x, y, r in sats)
    discs = "\n    ".join(f'<circle cx="{X(x)}" cy="{Y(y)}" r="{L(r)}" fill="url(#sat)"/>' for x, y, r in sats)
    sigma, dy = shadow_blur(size)
    return f"""<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 256 256" width="256" height="256">
  <!-- Overseer logo (tools/gen_logo.py) -->
  <defs>
    {grad("orbit", 0.2, 0.8, ORBIT)}
    {grad("sat", 0.2, 0.8, SAT)}
    {grad("core", 0.4, 0.6, CORE)}
    <mask id="gaps" maskUnits="userSpaceOnUse" x="0" y="0" width="256" height="256"><rect width="256" height="256" fill="#FFF"/>{cut}</mask>
    <filter id="shadow" x="-10%" y="-10%" width="120%" height="120%"><feDropShadow dx="0" dy="{dy}" stdDeviation="{f(sigma)}" flood-color="#000" flood-opacity="{SHADOW * 0.9:.2f}"/></filter>
  </defs>
  <g filter="url(#shadow)">
    <circle cx="{X(0.5)}" cy="{Y(0.5)}" r="{L(ORBIT_R)}" fill="none" stroke="url(#orbit)" stroke-width="{L(w)}" mask="url(#gaps)"/>
    {discs}
    <circle cx="{X(0.5)}" cy="{Y(0.5)}" r="{L(core)}" fill="url(#core)"/>
  </g>
</svg>
"""


def preview(path, frames):
    """The icon frames side by side, actual size, on a dark, a white and a light gray strip."""
    pad, sizes = 12, [s for s, _ in frames]
    w = pad + sum(s + pad for s in sizes)
    bh = max(sizes) + 2 * pad
    bgs = ((0x1C, 0x1D, 0x21), (0xFF, 0xFF, 0xFF), (0xE6, 0xE6, 0xE8))
    h = len(bgs) * bh
    canvas = [[list(bgs[min(y // bh, len(bgs) - 1)]) for _ in range(w)] for y in range(h)]
    for band in range(len(bgs)):
        x = pad
        for size, rows in frames:
            y0 = band * bh + pad + (max(sizes) - size) // 2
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
