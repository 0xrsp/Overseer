# Overseer logo options: abstract monochrome concepts, each in two treatments (graphite and one hue).
# Every shape is defined once and both written as SVG and rasterized (signed distance -> analytic coverage, plus
# supersampling at small sizes). Writes to assets/logo-options/: <id>-<name>.svg, -256/-32/-16.png and
# contact-sheet.png.   Standard library only:  python -I tools/logo_options.py <repo dir> [id filter [out dir]]
import math, os, struct, sys, zlib

S = 256.0                                   # SVG canvas side
TILE_R = 0.225                              # tile corner radius (fraction of the side)


def num(v):
    s = f"{v * S:.2f}".rstrip("0").rstrip(".")
    return "0" if s in ("-0", "") else s


def hexc(c):
    return "#%02X%02X%02X" % tuple(max(0, min(255, round(v))) for v in c)


def rgb(s):
    return tuple(int(s[i:i + 2], 16) for i in (0, 2, 4))


def clamp01(v):
    return 0.0 if v < 0.0 else 1.0 if v > 1.0 else v


def dirv(deg):
    a = math.radians(deg)
    return math.cos(a), math.sin(a)


# ---- palettes: one hue family each, 50 (lightest) .. 950 (darkest) -------------------------------------------------

_RAMPS = {
    "graphite": "FAFAFA F5F5F5 E5E5E5 D4D4D4 A3A3A3 737373 525252 404040 262626 171717 0A0A0A",
    "indigo":   "EEF2FF E0E7FF C7D2FE A5B4FC 818CF8 6366F1 4F46E5 4338CA 3730A3 312E81 1E1B4B",
    "emerald":  "ECFDF5 D1FAE5 A7F3D0 6EE7B7 34D399 10B981 059669 047857 065F46 064E3B 022C22",
    "violet":   "F5F3FF EDE9FE DDD6FE C4B5FD A78BFA 8B5CF6 7C3AED 6D28D9 5B21B6 4C1D95 2E1065",
    "blue":     "EFF6FF DBEAFE BFDBFE 93C5FD 60A5FA 3B82F6 2563EB 1D4ED8 1E40AF 1E3A8A 172554",
    "amber":    "FFFBEB FEF3C7 FDE68A FCD34D FBBF24 F59E0B D97706 B45309 92400E 78350F 451A03",
    "teal":     "F0FDFA CCFBF1 99F6E4 5EEAD4 2DD4BF 14B8A6 0D9488 0F766E 115E59 134E4A 042F2E",
    "rose":     "FFF1F2 FFE4E6 FECDD3 FDA4AF FB7185 F43F5E E11D48 BE123C 9F1239 881337 4C0519",
    "cyan":     "ECFEFF CFFAFE A5F3FC 67E8F9 22D3EE 06B6D4 0891B2 0E7490 155E75 164E63 083344",
    "sky":      "F0F9FF E0F2FE BAE6FD 7DD3FC 38BDF8 0EA5E9 0284C7 0369A1 075985 0C4A6E 082F49",
}
_KEYS = (50, 100, 200, 300, 400, 500, 600, 700, 800, 900, 950)


def ramp(name):
    cols = [rgb(h) for h in _RAMPS[name].split()]

    def at(k):
        k = max(50, min(950, k))
        for i in range(len(_KEYS) - 1):
            if k <= _KEYS[i + 1]:
                t = (k - _KEYS[i]) / (_KEYS[i + 1] - _KEYS[i])
                return tuple(cols[i][j] + (cols[i + 1][j] - cols[i][j]) * t for j in range(3))
        return cols[-1]
    return at


# ---- paints ----------------------------------------------------------------------------------------------------------

class Defs:
    def __init__(self):
        self.items, self.count = [], 0

    def add(self, prefix, make):
        self.count += 1
        ident = f"{prefix}{self.count}"
        self.items.append(make(ident))
        return ident


def _stops(stops):
    out = []
    for t, c, a in stops:
        op = f' stop-opacity="{a:.3g}"' if a < 1 else ""
        out.append(f'<stop offset="{t:.3g}" stop-color="{hexc(c)}"{op}/>')
    return "".join(out)


def _interp(stops, t):
    if t <= stops[0][0]:
        return stops[0][1], stops[0][2]
    for i in range(len(stops) - 1):
        t0, c0, a0 = stops[i]
        t1, c1, a1 = stops[i + 1]
        if t <= t1:
            u = (t - t0) / (t1 - t0) if t1 > t0 else 1.0
            return tuple(c0[j] + (c1[j] - c0[j]) * u for j in range(3)), a0 + (a1 - a0) * u
    return stops[-1][1], stops[-1][2]


def _norm(stops):
    return [(s[0], s[1], s[2] if len(s) > 2 else 1.0) for s in stops]


class Solid:
    def __init__(self, c, a=1.0):
        self.c, self.a = c, a

    def at(self, x, y):
        return self.c, self.a

    def attr(self, kind, defs):
        op = f' {kind}-opacity="{self.a:.3g}"' if self.a < 1 else ""
        return f'{kind}="{hexc(self.c)}"{op}'


class Linear:
    def __init__(self, x1, y1, x2, y2, stops):
        self.p = (x1, y1, x2, y2)
        self.stops = _norm(stops)
        dx, dy = x2 - x1, y2 - y1
        self.k = 1.0 / (dx * dx + dy * dy)

    def at(self, x, y):
        x1, y1, x2, y2 = self.p
        return _interp(self.stops, clamp01(((x - x1) * (x2 - x1) + (y - y1) * (y2 - y1)) * self.k))

    def attr(self, kind, defs):
        x1, y1, x2, y2 = self.p
        ident = defs.add("g", lambda i: f'<linearGradient id="{i}" gradientUnits="userSpaceOnUse" x1="{num(x1)}" '
                         f'y1="{num(y1)}" x2="{num(x2)}" y2="{num(y2)}">{_stops(self.stops)}</linearGradient>')
        return f'{kind}="url(#{ident})"'


class Radial:
    def __init__(self, cx, cy, r, stops):
        self.c, self.r, self.stops = (cx, cy), r, _norm(stops)

    def at(self, x, y):
        return _interp(self.stops, clamp01(math.hypot(x - self.c[0], y - self.c[1]) / self.r))

    def attr(self, kind, defs):
        cx, cy = self.c
        ident = defs.add("g", lambda i: f'<radialGradient id="{i}" gradientUnits="userSpaceOnUse" cx="{num(cx)}" '
                         f'cy="{num(cy)}" r="{num(self.r)}">{_stops(self.stops)}</radialGradient>')
        return f'{kind}="url(#{ident})"'


# ---- shapes: sdf (unit square, y down) + svg element -------------------------------------------------------------------
# el(paint, defs, grow): paint(kind) -> attribute text; grow > 0 offsets the outline outwards (used for gap cutters).

class Prim:
    def cov(self, x, y, px):
        return clamp01(0.5 - self.sdf(x, y) / px)


class Circle(Prim):
    def __init__(self, cx, cy, r):
        self.cx, self.cy, self.r = cx, cy, r

    def sdf(self, x, y):
        return math.hypot(x - self.cx, y - self.cy) - self.r

    def el(self, paint, defs, grow=0.0):
        return f'<circle cx="{num(self.cx)}" cy="{num(self.cy)}" r="{num(self.r + grow)}" {paint("fill")}/>'


class Ring(Prim):
    def __init__(self, cx, cy, r, w):
        self.cx, self.cy, self.r, self.w = cx, cy, r, w

    def sdf(self, x, y):
        return abs(math.hypot(x - self.cx, y - self.cy) - self.r) - self.w * 0.5

    def el(self, paint, defs, grow=0.0):
        return (f'<circle cx="{num(self.cx)}" cy="{num(self.cy)}" r="{num(self.r)}" fill="none" '
                f'stroke-width="{num(self.w + 2 * grow)}" {paint("stroke")}/>')


class Arc(Prim):
    """Stroked circular arc with round caps, from angle a0 clockwise (screen) to a1, degrees."""
    def __init__(self, cx, cy, r, w, a0, a1):
        self.cx, self.cy, self.r, self.w, self.a0, self.a1 = cx, cy, r, w, a0, a1
        self.e0 = (cx + r * dirv(a0)[0], cy + r * dirv(a0)[1])
        self.e1 = (cx + r * dirv(a1)[0], cy + r * dirv(a1)[1])

    def sdf(self, x, y):
        ang = (math.degrees(math.atan2(y - self.cy, x - self.cx)) - self.a0) % 360.0
        if ang <= self.a1 - self.a0:
            return abs(math.hypot(x - self.cx, y - self.cy) - self.r) - self.w * 0.5
        return min(math.hypot(x - self.e0[0], y - self.e0[1]), math.hypot(x - self.e1[0], y - self.e1[1])) - self.w * 0.5

    def el(self, paint, defs, grow=0.0):
        large = 1 if self.a1 - self.a0 > 180 else 0
        return (f'<path d="M {num(self.e0[0])} {num(self.e0[1])} A {num(self.r)} {num(self.r)} 0 {large} 1 '
                f'{num(self.e1[0])} {num(self.e1[1])}" fill="none" stroke-linecap="round" '
                f'stroke-width="{num(self.w + 2 * grow)}" {paint("stroke")}/>')


class RRect(Prim):
    def __init__(self, cx, cy, hw, hh, rr):
        self.cx, self.cy, self.hw, self.hh, self.rr = cx, cy, hw, hh, rr

    def sdf(self, x, y):
        qx = abs(x - self.cx) - (self.hw - self.rr)
        qy = abs(y - self.cy) - (self.hh - self.rr)
        return math.hypot(max(qx, 0.0), max(qy, 0.0)) + min(max(qx, qy), 0.0) - self.rr

    def el(self, paint, defs, grow=0.0):
        g = grow
        return (f'<rect x="{num(self.cx - self.hw - g)}" y="{num(self.cy - self.hh - g)}" '
                f'width="{num(2 * (self.hw + g))}" height="{num(2 * (self.hh + g))}" rx="{num(self.rr + g)}" '
                f'{paint("fill")}/>')


class Diamond(RRect):
    """Rounded square turned 45 degrees; ring if w > 0."""
    def __init__(self, cx, cy, hw, rr, w=0.0):
        RRect.__init__(self, cx, cy, hw, hw, rr)
        self.w = w

    def sdf(self, x, y):
        dx, dy = x - self.cx, y - self.cy
        u, v = (dx + dy) * math.sqrt(0.5), (dy - dx) * math.sqrt(0.5)
        d = RRect.sdf(self, self.cx + u, self.cy + v)
        return abs(d) - self.w * 0.5 if self.w > 0 else d

    def el(self, paint, defs, grow=0.0):
        g = 0.0 if self.w > 0 else grow
        p = (f'fill="none" stroke-width="{num(self.w + 2 * grow)}" {paint("stroke")}' if self.w > 0
             else paint("fill"))
        return (f'<rect x="{num(self.cx - self.hw - g)}" y="{num(self.cy - self.hh - g)}" '
                f'width="{num(2 * (self.hw + g))}" height="{num(2 * (self.hh + g))}" rx="{num(self.rr + g)}" '
                f'transform="rotate(45 {num(self.cx)} {num(self.cy)})" {p}/>')


class Poly(Prim):
    def __init__(self, pts):
        self.pts = pts

    def sdf(self, x, y):
        v = self.pts
        d = (x - v[0][0]) ** 2 + (y - v[0][1]) ** 2
        s = 1.0
        j = len(v) - 1
        for i in range(len(v)):
            ex, ey = v[j][0] - v[i][0], v[j][1] - v[i][1]
            wx, wy = x - v[i][0], y - v[i][1]
            ee = ex * ex + ey * ey
            t = clamp01((wx * ex + wy * ey) / ee) if ee > 0 else 0.0
            bx, by = wx - ex * t, wy - ey * t
            d = min(d, bx * bx + by * by)
            c1, c2, c3 = y >= v[i][1], y < v[j][1], ex * wy > ey * wx
            if (c1 and c2 and c3) or not (c1 or c2 or c3):
                s = -s
            j = i
        return s * math.sqrt(d)

    def el(self, paint, defs, grow=0.0):
        pts = " ".join(f"{num(px)},{num(py)}" for px, py in self.pts)
        extra = f' {paint("stroke")} stroke-width="{num(2 * grow)}" stroke-linejoin="round"' if grow > 0 else ""
        return f'<polygon points="{pts}" {paint("fill")}{extra}/>'


class Union:
    def __init__(self, *shapes):
        self.shapes = shapes

    def cov(self, x, y, px):
        return max(s.cov(x, y, px) for s in self.shapes)

    def el(self, paint, defs, grow=0.0):
        return "".join(s.el(paint, defs, grow) for s in self.shapes)


class Grow:
    """Outline offset outwards by g (a gap around a shape when used as a cutter)."""
    def __init__(self, shape, g):
        self.shape, self.g = shape, g

    def cov(self, x, y, px):
        return clamp01(0.5 - (self.shape.sdf(x, y) - self.g) / px)

    def el(self, paint, defs, grow=0.0):
        return self.shape.el(paint, defs, grow + self.g)


# ---- layers: (shape, paint) or Group(layers, clip=filled shape, cut=shape) -----------------------------------------

class Group:
    def __init__(self, layers, clip=None, cut=None):
        self.layers, self.clip, self.cut = layers, clip, cut


def L(shape, paint):
    return (shape, paint)


def composite(layers, x, y, px):
    """Premultiplied (r, g, b, a) of the layers at (x, y) over transparent."""
    r = g = b = a = 0.0
    for layer in layers:
        if isinstance(layer, Group):
            m = 1.0
            if layer.clip is not None:
                m *= layer.clip.cov(x, y, px)
            if m > 0 and layer.cut is not None:
                m *= 1.0 - layer.cut.cov(x, y, px)
            if m <= 0:
                continue
            sr, sg, sb, sa = composite(layer.layers, x, y, px)
            sr, sg, sb, sa = sr * m, sg * m, sb * m, sa * m
        else:
            shape, paint = layer
            c = shape.cov(x, y, px)
            if c <= 0:
                continue
            col, al = paint.at(x, y)
            sa = al * c
            sr, sg, sb = col[0] * sa, col[1] * sa, col[2] * sa
        k = 1.0 - sa
        r, g, b, a = sr + r * k, sg + g * k, sb + b * k, sa + a * k
    return r, g, b, a


def render(layers, size):
    """size x size premultiplied float RGBA rows."""
    ss = 3 if size <= 32 else 2 if size <= 64 else 1
    n = size * ss
    px = 1.0 / n
    rows = []
    for py in range(size):
        row = []
        for qx in range(size):
            acc = [0.0, 0.0, 0.0, 0.0]
            for sy in range(ss):
                for sx in range(ss):
                    c = composite(layers, (qx * ss + sx + 0.5) * px, (py * ss + sy + 0.5) * px, px)
                    for i in range(4):
                        acc[i] += c[i]
            row.append(tuple(v / (ss * ss) for v in acc))
        rows.append(row)
    return rows


def svg_layers(layers, defs, indent):
    out = []
    for layer in layers:
        if isinstance(layer, Group):
            attrs = ""
            if layer.clip is not None:
                cid = defs.add("c", lambda i: f'<clipPath id="{i}">{layer.clip.el(lambda k: "", defs).replace(" />", "/>")}</clipPath>')
                attrs += f' clip-path="url(#{cid})"'
            if layer.cut is not None:
                body = layer.cut.el(lambda k: f'{k}="#000"', defs)
                mid = defs.add("m", lambda i: f'<mask id="{i}" maskUnits="userSpaceOnUse" x="0" y="0" width="256" '
                               f'height="256"><rect width="256" height="256" fill="#FFF"/>{body}</mask>')
                attrs += f' mask="url(#{mid})"'
            out.append(f"{indent}<g{attrs}>")
            out += svg_layers(layer.layers, defs, indent + "  ")
            out.append(f"{indent}</g>")
        else:
            shape, paint = layer
            out.append(indent + shape.el(lambda k: paint.attr(k, defs), defs))
    return out


def svg(layers, title):
    defs = Defs()
    body = svg_layers(layers, defs, "  ")
    head = [f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 256 256" width="256" height="256">',
            f"  <!-- {title} (tools/logo_options.py) -->"]
    if defs.items:
        head += ["  <defs>"] + ["    " + d for d in defs.items] + ["  </defs>"]
    return "\n".join(head + body + ["</svg>", ""])


# ---- concepts: fn(P) -> layers, P(50..950) -> color of the option's ramp ----------------------------------------------

def tile(P, top=700, bottom=950):
    return L(RRect(0.5, 0.5, 0.5, 0.5, TILE_R), Linear(0, 0, 1, 1, [(0, P(top)), (1, P(bottom))]))


def lin(x1, y1, x2, y2, *stops):
    return Linear(x1, y1, x2, y2, [(i / (len(stops) - 1), c) for i, c in enumerate(stops)])


def orbit(P, v="A"):
    """An O whose hole and inner disc have drifted to the upper right: a watchful orbit, an O that looks."""
    d = 0.04 / math.sqrt(2)
    return [tile(P),
            Group([L(Circle(0.5, 0.5, 0.33), lin(0.2, 0.8, 0.8, 0.2, P(50), P(500)))],
                  cut=Circle(0.5 + d, 0.5 - d, 0.215)),
            L(Circle(0.5 + 2.1 * d, 0.5 - 2.1 * d, 0.1), lin(0.5, 0.35, 0.65, 0.5, P(50), P(200)))]


def sweep(P, v="A"):
    """Radar: a ring, a quarter sweep fading behind its leading edge, the center."""
    c = 0.5
    a0, a1 = -170.0, -55.0
    wedge = Poly([(c, c)] + [(c + 0.6 * dirv(a)[0], c + 0.6 * dirv(a)[1]) for a in (a0, (a0 + a1) / 2, a1)])
    lead, trail = dirv(a1 + 20), dirv(a0)
    return [tile(P),
            L(Ring(c, c, 0.32, 0.055), lin(0.2, 0.2, 0.8, 0.8, P(100), P(500))),
            Group([L(wedge, Linear(c + 0.2 * trail[0], c + 0.2 * trail[1], c + 0.2 * lead[0], c + 0.2 * lead[1],
                                   [(0, P(200), 0.0), (1, P(50), 1.0)]))],
                  clip=Circle(c, c, 0.24)),
            L(Circle(c, c, 0.065), Solid(P(50)))]


def aperture(P, v="A"):
    """Six pinwheel blades around a hexagonal opening: a lens iris, focus. A on a tile, B bare."""
    tiled = v == "A"
    steps = (50, 100, 200, 300, 400, 300) if tiled else (150, 250, 350, 450, 600, 500)
    c, R, h, rot = 0.5, 0.35 if tiled else 0.45, 0.13 if tiled else 0.165, -90.0
    V = [(c + h * dirv(rot + 60 * k)[0], c + h * dirv(rot + 60 * k)[1]) for k in range(6)]
    D = []
    for k in range(6):
        a, b = V[k], V[(k + 1) % 6]
        ln = math.hypot(b[0] - a[0], b[1] - a[1])
        D.append(((b[0] - a[0]) / ln, (b[1] - a[1]) / ln))
    blades = []
    far = 1.2
    for k in range(6):
        a, b = V[k], V[(k + 1) % 6]
        d0, dm = D[k], D[k - 1]
        poly = Poly([a, (b[0] + far * d0[0], b[1] + far * d0[1]), (a[0] + far * dm[0], a[1] + far * dm[1])])
        mx, my = (a[0] + b[0]) / 2, (a[1] + b[1]) / 2
        nx, ny = mx - c, my - c
        nl = math.hypot(nx, ny)
        tone = steps[k]
        blades.append(L(poly, Linear(mx, my, c + nx / nl * R, c + ny / nl * R, [(0, P(tone)), (1, P(tone + 200))])))
    g = 0.014 if not tiled else 0.012
    cuts = Union(*[Poly(_bar(V[k], D[k - 1], far, g)) for k in range(6)])
    layers = [Group(blades, clip=Circle(c, c, R), cut=cuts)]
    return ([tile(P, 800, 950)] if tiled else []) + layers


def _bar(p, d, length, w):
    nx, ny = -d[1] * w / 2, d[0] * w / 2
    q = (p[0] + d[0] * length, p[1] + d[1] * length)
    return [(p[0] + nx, p[1] + ny), (q[0] + nx, q[1] + ny), (q[0] - nx, q[1] - ny), (p[0] - nx, p[1] - ny)]


def vesica(P, v="A"):
    """An eye reduced to two crossing arcs and a point."""
    A, B, w, over = 0.32, 0.165, 0.068, 7.0
    R = (A * A + B * B) / (2 * B)
    D = R - B
    t = math.degrees(math.atan2(D, A))           # angle of the corners as seen from an arc center
    top = Arc(0.5, 0.5 + D, R, w, -180 + t - over, -t + over)
    bot = Arc(0.5, 0.5 - D, R, w, t - over, 180 - t + over)
    return [tile(P),
            L(top, lin(0.15, 0.3, 0.85, 0.5, P(50), P(300))),
            L(bot, lin(0.15, 0.5, 0.85, 0.7, P(200), P(500))),
            L(Circle(0.5, 0.5, 0.072), Solid(P(50)))]


def beam(P, v="A"):
    """A point of light throwing a widening beam: a lighthouse / searchlight that scans."""
    sx, sy, ang, half = 0.3, 0.7, -45.0, 24.0
    fan = Poly([(sx, sy)] + [(sx + 0.9 * dirv(a)[0], sy + 0.9 * dirv(a)[1]) for a in (ang - half, ang, ang + half)])
    d = dirv(ang)
    return [tile(P),
            Group([L(fan, Linear(sx + 0.17 * d[0], sy + 0.17 * d[1], sx + 0.6 * d[0], sy + 0.6 * d[1],
                                 [(0, P(100), 1.0), (1, P(300), 0.25)]))],
                  clip=Circle(sx, sy, 0.6), cut=Circle(sx, sy, 0.165)),
            L(Circle(sx, sy, 0.095), Solid(P(50)))]


def nest(P, v="A"):
    """A diamond frame around a point, inside the square tile: nested views converging on one focus."""
    return [tile(P),
            L(Diamond(0.5, 0.5, 0.25, 0.06, 0.07), lin(0.2, 0.2, 0.8, 0.8, P(50), P(450))),
            L(Diamond(0.5, 0.5, 0.085, 0.025), lin(0.42, 0.42, 0.58, 0.58, P(50), P(200)))]


def hub(P, v="A"):
    """One center coordinating satellites on an orbit."""
    c, R = 0.5, 0.29
    sats = [(-45, 0.072), (75, 0.058), (190, 0.062)]
    discs = [Circle(c + R * dirv(a)[0], c + R * dirv(a)[1], r) for a, r in sats]
    return [tile(P),
            Group([L(Ring(c, c, R, 0.042), lin(0.2, 0.2, 0.8, 0.8, P(300), P(500)))],
                  cut=Union(*[Grow(d, 0.035) for d in discs])),
            L(Union(*discs), lin(0.2, 0.2, 0.8, 0.8, P(100), P(300))),
            L(Circle(c, c, 0.115), lin(0.4, 0.4, 0.6, 0.6, P(50), P(200)))]


def facet(P, v="A", lo=100, hi=750):
    """A faceted octagonal O, each facet lit by its angle to a light from the upper left: a cut gem."""
    c, Ro, Ri = 0.5, 0.455, 0.24
    O = [(c + Ro * dirv(22.5 + 45 * k)[0], c + Ro * dirv(22.5 + 45 * k)[1]) for k in range(8)]
    I = [(c + Ri * dirv(22.5 + 45 * k)[0], c + Ri * dirv(22.5 + 45 * k)[1]) for k in range(8)]
    layers = []
    for k in range(8):
        n = 45.0 * (k + 1)
        lit = (math.cos(math.radians(n + 135)) + 1) / 2          # 1 facing the upper left, 0 the lower right
        tone = hi - (hi - lo) * lit
        k1 = (k + 1) % 8
        mx, my = (I[k][0] + I[k1][0]) / 2, (I[k][1] + I[k1][1]) / 2
        ox, oy = (O[k][0] + O[k1][0]) / 2, (O[k][1] + O[k1][1]) / 2
        layers.append(L(Poly([O[k], O[k1], I[k1], I[k]]),
                        Linear(mx, my, ox, oy, [(0, P(tone - 60)), (1, P(tone + 60))])))
    return layers


CONCEPTS = [
    # id, name, fn, hue, what it suggests
    (1, "orbit", orbit, "indigo", "an O whose inner disc has drifted off-center: a watchful orbit"),
    (2, "sweep", sweep, "emerald", "a radar ring with a fading sweep: scanning, monitoring"),
    (3, "aperture", aperture, "violet", "six iris blades around a hexagonal opening: focus, a lens"),
    (4, "vesica", vesica, "blue", "an eye reduced to two crossing arcs and a point"),
    (5, "beam", beam, "amber", "a point of light throwing a widening beam: a lighthouse that scans"),
    (6, "nest", nest, "teal", "a diamond frame around a point inside the square tile: nested views, one focus"),
    (7, "hub", hub, "rose", "one center coordinating satellites on an orbit"),
    (8, "facet", facet, "cyan", "a faceted octagonal O lit from the upper left: a cut gem"),
]


def options():
    for ident, name, fn, hue, blurb in CONCEPTS:
        yield f"{ident}A", name, "graphite", fn, blurb
        yield f"{ident}B", name, hue, fn, blurb


# ---- png + contact sheet ---------------------------------------------------------------------------------------------

def png_bytes(w, h, rows_rgba):
    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data) & 0xFFFFFFFF)
    raw = b"".join(b"\0" + bytes(r) for r in rows_rgba)
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0)) +
            chunk(b"IDAT", zlib.compress(raw, 9)) + chunk(b"IEND", b""))


def to_rgba(img):
    rows = []
    for row in img:
        out = bytearray()
        for r, g, b, a in row:
            if a <= 0:
                out += b"\0\0\0\0"
            else:
                out += bytes((min(255, round(r / a)), min(255, round(g / a)), min(255, round(b / a)),
                              min(255, round(a * 255))))
        rows.append(out)
    return rows


class Canvas:
    def __init__(self, w, h, bg):
        self.w, self.h = w, h
        self.px = [list(bg) for _ in range(w * h)]

    def fill(self, x, y, w, h, c):
        for yy in range(max(0, y), min(self.h, y + h)):
            for xx in range(max(0, x), min(self.w, x + w)):
                self.px[yy * self.w + xx] = list(c)

    def blit(self, img, x, y, scale=1):
        for iy, row in enumerate(img):
            for ix, (r, g, b, a) in enumerate(row):
                if a <= 0:
                    continue
                for dy in range(scale):
                    for dx in range(scale):
                        p = self.px[(y + iy * scale + dy) * self.w + x + ix * scale + dx]
                        p[0], p[1], p[2] = r + p[0] * (1 - a), g + p[1] * (1 - a), b + p[2] * (1 - a)

    def text(self, s, x, y, c, scale=2):
        for ch in s.upper():
            glyph = FONT.get(ch, FONT[" "])
            for gy, line in enumerate(glyph):
                for gx, bit in enumerate(line):
                    if bit == "#":
                        self.fill(x + gx * scale, y + gy * scale, scale, scale, c)
            x += 6 * scale

    def png(self):
        rows = []
        for y in range(self.h):
            row = bytearray()
            for p in self.px[y * self.w:(y + 1) * self.w]:
                row += bytes((max(0, min(255, round(p[0]))), max(0, min(255, round(p[1]))),
                              max(0, min(255, round(p[2]))), 255))
            rows.append(row)
        return png_bytes(self.w, self.h, rows)


_F = """A .###. #...# #...# ##### #...# #...# #...#|B ####. #...# #...# ####. #...# #...# ####.
C .###. #...# #.... #.... #.... #...# .###.|D ####. #...# #...# #...# #...# #...# ####.
E ##### #.... #.... ####. #.... #.... #####|F ##### #.... #.... ####. #.... #.... #....
G .###. #...# #.... #.### #...# #...# .####|H #...# #...# #...# ##### #...# #...# #...#
I .###. ..#.. ..#.. ..#.. ..#.. ..#.. .###.|J ..### ...#. ...#. ...#. ...#. #..#. .##..
K #...# #..#. #.#.. ##... #.#.. #..#. #...#|L #.... #.... #.... #.... #.... #.... #####
M #...# ##.## #.#.# #.#.# #...# #...# #...#|N #...# #...# ##..# #.#.# #..## #...# #...#
O .###. #...# #...# #...# #...# #...# .###.|P ####. #...# #...# ####. #.... #.... #....
Q .###. #...# #...# #...# #.#.# #..#. .##.#|R ####. #...# #...# ####. #.#.. #..#. #...#
S .#### #.... #.... .###. ....# ....# ####.|T ##### ..#.. ..#.. ..#.. ..#.. ..#.. ..#..
U #...# #...# #...# #...# #...# #...# .###.|V #...# #...# #...# #...# #...# .#.#. ..#..
W #...# #...# #...# #.#.# #.#.# #.#.# .#.#.|X #...# #...# .#.#. ..#.. .#.#. #...# #...#
Y #...# #...# .#.#. ..#.. ..#.. ..#.. ..#..|Z ##### ....# ...#. ..#.. .#... #.... #####
0 .###. #...# #..## #.#.# ##..# #...# .###.|1 ..#.. .##.. ..#.. ..#.. ..#.. ..#.. .###.
2 .###. #...# ....# ...#. ..#.. .#... #####|3 ####. ....# ....# .###. ....# ....# ####.
4 ...#. ..##. .#.#. #..#. ##### ...#. ...#.|5 ##### #.... ####. ....# ....# #...# .###.
6 ..##. .#... #.... ####. #...# #...# .###.|7 ##### ....# ...#. ..#.. .#... .#... .#...
8 .###. #...# #...# .###. #...# #...# .###.|9 .###. #...# #...# .#### ....# ...#. .##..
- ..... ..... ..... .###. ..... ..... .....|/ ....# ....# ...#. ..#.. .#... #.... #....
. ..... ..... ..... ..... ..... .##.. .##..|: ..... .##.. .##.. ..... .##.. .##.. .....
_ ..... ..... ..... ..... ..... ..... .....""".replace("\n", "|")
FONT = {e[0]: e[2:].split() for e in _F.split("|")}
FONT[" "] = FONT.pop("_")

DARK, LIGHT, SHEET = (0x1C, 0x1D, 0x21), (0xF4, 0xF4, 0xF6), (0x2A, 0x2B, 0x30)


def main():
    repo = sys.argv[1] if len(sys.argv) > 1 else "."
    only = sys.argv[2] if len(sys.argv) > 2 else ""
    out = sys.argv[3] if len(sys.argv) > 3 else os.path.join(repo, "assets", "logo-options")
    os.makedirs(out, exist_ok=True)
    opts = [o for o in options() if o[0].startswith(only)]

    PANEL, SMALL, ZOOM, GAP = 152, 88, 80, 8
    cell_w = PANEL * 2 + SMALL + ZOOM + GAP * 3
    cell_h = 22 + PANEL
    M = 24
    rows = (len(opts) + 1) // 2
    sheet = Canvas(M * 3 + cell_w * 2, 64 + rows * (cell_h + 26) + M, SHEET)
    sheet.text("OVERSEER LOGO OPTIONS - 128 PX, 32 PX, 16 PX, 16 PX ZOOMED 4X", M, 22, (0xE6, 0xE6, 0xEA), 2)

    for idx, (oid, name, hue, fn, blurb) in enumerate(opts):
        layers = fn(ramp(hue), oid[-1])
        title = f"Overseer logo option {oid}: {name}, {hue}"
        base = os.path.join(out, f"{oid}-{name}-{hue}")
        with open(base + ".svg", "w", newline="\n") as f:
            f.write(svg(layers, title))
        imgs = {}
        for size in (256, 128, 32, 16):
            imgs[size] = render(layers, size)
            if size != 128:
                with open(f"{base}-{size}.png", "wb") as f:
                    f.write(png_bytes(size, size, to_rgba(imgs[size])))
        # contact sheet cell: premultiplied floats are 0..255 for rgb and 0..1 for alpha
        col, row = idx % 2, idx // 2
        x0, y0 = M + col * (cell_w + M), 64 + row * (cell_h + 26)
        sheet.text(f"{oid}  {name} - {hue}", x0, y0, (0xD0, 0xD0, 0xD6), 2)
        y = y0 + 22
        for i, bg in enumerate((DARK, LIGHT)):
            px_ = x0 + i * (PANEL + GAP)
            sheet.fill(px_, y, PANEL, PANEL, bg)
            sheet.blit(imgs[128], px_ + (PANEL - 128) // 2, y + (PANEL - 128) // 2)
            sx = x0 + 2 * (PANEL + GAP)
            half = PANEL // 2
            sheet.fill(sx, y + i * half, SMALL, half, bg)
            sheet.blit(imgs[32], sx + 10, y + i * half + (half - 32) // 2)
            sheet.blit(imgs[16], sx + 56, y + i * half + (half - 16) // 2)
            zx = sx + SMALL + GAP
            sheet.fill(zx, y + i * half, ZOOM, half, bg)
            sheet.blit(imgs[16], zx + (ZOOM - 64) // 2, y + i * half + (half - 64) // 2, 4)
        print(oid, name, hue, flush=True)

    with open(os.path.join(out, "contact-sheet.png" if not only else f"contact-sheet-{only}.png"), "wb") as f:
        f.write(sheet.png())


if __name__ == "__main__":
    main()
