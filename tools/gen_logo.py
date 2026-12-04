# Overseer logo: a white eye (two-arc almond) with a blue iris, dark pupil and a highlight, on a rounded tile with a
# blue diagonal gradient. Writes the app icon (PNG-compressed .ico, 16..256 px), a 256 px PNG preview and the SVG.
# Standard library only:  python3 -I tools/gen_logo.py <repo dir>
# The title bar draws the same shapes (src/app/shell.cpp app_mark): keep the numbers in sync.
import math, os, struct, sys, zlib

TILE_R = 0.235                              # corner radius (fraction of the side)
TOP, BOTTOM = (0x6A, 0xA6, 0xFF), (0x1B, 0x52, 0xD6)
EYE_A, EYE_B = 0.36, 0.215                  # almond half width / half height
IRIS_R, PUPIL_R, GLINT_R = 0.15, 0.072, 0.034
IRIS, PUPIL, WHITE = (0x2F, 0x6F, 0xED), (0x0A, 0x1F, 0x4D), (0xFF, 0xFF, 0xFF)

R_EYE = (EYE_A * EYE_A + EYE_B * EYE_B) / (2 * EYE_B)      # radius of the two arcs
D_EYE = R_EYE - EYE_B                                       # their centers: 0.5 +- D_EYE


def in_tile(x, y):
    qx = abs(x - 0.5) - (0.5 - TILE_R)
    qy = abs(y - 0.5) - (0.5 - TILE_R)
    return math.hypot(max(qx, 0.0), max(qy, 0.0)) + min(max(qx, qy), 0.0) <= TILE_R


def in_eye(x, y):
    dx = x - 0.5
    return dx * dx + (y - (0.5 + D_EYE)) ** 2 <= R_EYE * R_EYE and dx * dx + (y - (0.5 - D_EYE)) ** 2 <= R_EYE * R_EYE


def in_circle(x, y, cx, cy, r):
    return (x - cx) ** 2 + (y - cy) ** 2 <= r * r


def sample(x, y):
    """Color (r, g, b, a) of the logo at (x, y) in the unit square."""
    if not in_tile(x, y):
        return (0, 0, 0, 0)
    t = (x + y) * 0.5
    c = tuple(TOP[i] + (BOTTOM[i] - TOP[i]) * t for i in range(3))
    if in_eye(x, y):
        c = WHITE
        if in_circle(x, y, 0.5, 0.5, IRIS_R):
            c = IRIS
        if in_circle(x, y, 0.5, 0.5, PUPIL_R):
            c = PUPIL
        if in_circle(x, y, 0.5 + 0.055, 0.5 - 0.055, GLINT_R):
            c = WHITE
    return (c[0], c[1], c[2], 255)


def render(size, ss=4):
    rows = []
    for py in range(size):
        row = bytearray()
        for px_ in range(size):
            acc = [0.0, 0.0, 0.0, 0.0]
            for sy in range(ss):
                for sx in range(ss):
                    r, g, b, a = sample((px_ + (sx + 0.5) / ss) / size, (py + (sy + 0.5) / ss) / size)
                    acc[0] += r * a
                    acc[1] += g * a
                    acc[2] += b * a
                    acc[3] += a
            a = acc[3] / (ss * ss)
            if a <= 0:
                row += b"\0\0\0\0"
            else:
                row += bytes((round(acc[0] / acc[3]), round(acc[1] / acc[3]), round(acc[2] / acc[3]), round(a)))
        rows.append(bytes(row))
    return rows


def png(size, rows):
    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data) & 0xFFFFFFFF)
    raw = b"".join(b"\0" + r for r in rows)
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", size, size, 8, 6, 0, 0, 0)) +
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
    top = "#%02X%02X%02X" % TOP
    bottom = "#%02X%02X%02X" % BOTTOM
    s = 256.0
    ex0, ex1, ey = (0.5 - EYE_A) * s, (0.5 + EYE_A) * s, 0.5 * s
    r = R_EYE * s
    return f"""<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 256 256" width="256" height="256">
  <!-- Overseer logo (tools/gen_logo.py) -->
  <defs><linearGradient id="g" x1="0" y1="0" x2="1" y2="1"><stop offset="0" stop-color="{top}"/><stop offset="1" stop-color="{bottom}"/></linearGradient></defs>
  <rect width="256" height="256" rx="{TILE_R * s:.1f}" fill="url(#g)"/>
  <path d="M {ex0:.1f} {ey:.1f} A {r:.1f} {r:.1f} 0 0 1 {ex1:.1f} {ey:.1f} A {r:.1f} {r:.1f} 0 0 1 {ex0:.1f} {ey:.1f} Z" fill="#FFFFFF"/>
  <circle cx="128" cy="128" r="{IRIS_R * s:.1f}" fill="#%02X%02X%02X"/>
  <circle cx="128" cy="128" r="{PUPIL_R * s:.1f}" fill="#%02X%02X%02X"/>
  <circle cx="{(0.5 + 0.055) * s:.1f}" cy="{(0.5 - 0.055) * s:.1f}" r="{GLINT_R * s:.1f}" fill="#FFFFFF"/>
</svg>
""" % (IRIS + PUPIL)


def main():
    repo = sys.argv[1] if len(sys.argv) > 1 else "."
    os.makedirs(os.path.join(repo, "assets"), exist_ok=True)
    images = []
    for size in (16, 20, 24, 32, 40, 48, 64, 128, 256):
        data = png(size, render(size, 8 if size <= 32 else 4))
        images.append((size, data))
        if size == 256:
            with open(os.path.join(repo, "assets", "overseer-logo-256.png"), "wb") as f:
                f.write(data)
    with open(os.path.join(repo, "src", "app", "overseer.ico"), "wb") as f:
        f.write(ico(images))
    with open(os.path.join(repo, "assets", "overseer-logo.svg"), "w", newline="\n") as f:
        f.write(svg())


if __name__ == "__main__":
    main()
