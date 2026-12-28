#!/usr/bin/env python3
# The default avatar: a cozy robot, made here from nothing but numbers (no model of anyone's is in it), as the rest of
# Spatia is free to give away:
#   python3 tools/make_default_avatar.py assets/avatars/default
# writes default.glb and avatar.json there. White shell, dark soft joints; the scarf, cuffs, soles and headphones in
# "Tint" and the face in "Glow", whose hue its menu's Colour slider turns. Metres, Y up, facing +Z, its left at +X, a T-pose.
import json, struct, sys, zlib
from pathlib import Path
import numpy as np

V = lambda *a: np.array(a, float)
TAU = 2 * np.pi

# ---- bones: name -> (parent, where)
B = {"Hips": (None, V(0, .845, 0)), "Spine": ("Hips", V(0, .925, 0)), "Chest": ("Spine", V(0, 1.01, 0)),
     "UpperChest": ("Chest", V(0, 1.10, 0)), "Neck": ("UpperChest", V(0, 1.245, 0)), "Head": ("Neck", V(0, 1.305, 0))}
FINGERS = {"Index": (.0315, .062), "Middle": (.0105, .068), "Ring": (-.0105, .063), "Little": (-.0315, .052)}   # z, length
for side, s in (("Left", 1), ("Right", -1)):
    def b(name, parent, *p):
        B[side + name] = (parent if parent in B else side + parent, V(p[0] * s, p[1], p[2]))
    b("Eye", "Head", .05, 1.462, .13)
    b("Shoulder", "UpperChest", .05, 1.185, 0)
    b("UpperArm", "Shoulder", .175, 1.175, 0)
    b("LowerArm", "UpperArm", .395, 1.175, -.004)
    b("Hand", "LowerArm", .610, 1.175, 0)
    b("UpperLeg", "Hips", .088, .80, 0)
    b("LowerLeg", "UpperLeg", .092, .455, .008)
    b("Foot", "LowerLeg", .094, .105, -.012)
    b("Toes", "Foot", .096, .035, .085)
    for f, (z, n) in FINGERS.items():
        x = .694 - abs(z) * .12
        for k, seg in enumerate(("Proximal", "Intermediate", "Distal")):
            b(f + seg, "Hand" if k == 0 else f + ("Proximal", "Intermediate")[k - 1], x + n * (0, .42, .73)[k], 1.175, z)
    d = V(.62, -.18, .76) / np.linalg.norm(V(.62, -.18, .76))
    for k, seg in enumerate(("Proximal", "Intermediate", "Distal")):
        p = V(.632, 1.168, .030) + d * (0, .030, .054)[k]
        b("Thumb" + seg, "Hand" if k == 0 else "Thumb" + ("Proximal", "Intermediate")[k - 1], *p)
B["Scarf1"] = ("UpperChest", V(.062, 1.205, .118))
B["Scarf2"] = ("Scarf1", V(.070, 1.125, .150))
B["Scarf3"] = ("Scarf2", V(.074, 1.045, .158))
NAMES = list(B)
at = lambda n: B[n][1]

# ---- pieces: a grid of points each (rows x columns, the columns closed round), kept by mesh and material
meshes = {m: {} for m in ("Body", "Scarf", "Headphones", "Face")}

def piece(mesh, mat, P, tris, weights, morphs=None, facing=None):
    P = np.asarray(P, float)
    if facing is not None:   # (flat, all one way: the face's strips, some of no size until a shape opens them)
        meshes[mesh].setdefault(mat, []).append((P, np.tile(facing, (len(P), 1)), np.array(tris), [{weights: 1.0}] * len(P), morphs or {}))
        return
    N = np.zeros_like(P)
    keys = {}   # (points in one place share their normal: seams, poles)
    same = np.array([keys.setdefault(tuple(np.round(p, 6)), i) for i, p in enumerate(P)])
    T = np.array([t for t in tris if len({same[t[0]], same[t[1]], same[t[2]]}) == 3])
    n = np.cross(P[T[:, 1]] - P[T[:, 0]], P[T[:, 2]] - P[T[:, 0]])
    for k in range(3):
        np.add.at(N, same[T[:, k]], n)
    N = N[same]
    N /= np.maximum(np.linalg.norm(N, axis=1, keepdims=True), 1e-12)
    if not isinstance(weights, list):
        weights = [{weights: 1.0}] * len(P)
    meshes[mesh].setdefault(mat, []).append((P, N, T, weights, morphs or {}))

def grid(rows, cols, flip=False):
    t = []
    for r in range(rows - 1):
        for c in range(cols):
            a, b, d, e = r * cols + c, r * cols + (c + 1) % cols, (r + 1) * cols + c, (r + 1) * cols + (c + 1) % cols
            t += [(a, d, b), (b, d, e)] if not flip else [(a, b, d), (b, e, d)]
    return t

def frame(d):
    d = d / np.linalg.norm(d)
    u = np.cross(V(0, 1, 0) if abs(d[1]) < .9 else V(0, 0, 1), d)
    u /= np.linalg.norm(u)
    return d, u, np.cross(d, u)

def lathe(mesh, mat, p0, p1, prof, w, seg=16, flat=1.0, bump=None):
    """turned about p0 -> p1: prof is (how far along, radius); flat: thinner that much on its second side"""
    d, u, v = frame(p1 - p0)
    L = np.linalg.norm(p1 - p0)
    P = []
    for i, (t, r) in enumerate(prof):
        for c in range(seg):
            a = TAU * c / seg
            k = r * (bump(t, a) if bump else 1)
            P.append(p0 + d * (t * L) + u * (np.cos(a) * k) + v * (np.sin(a) * k * flat))
    P = np.array(P)
    piece(mesh, mat, P, grid(len(prof), seg, True), [w(p) for p in P] if callable(w) else w)

def capsule(mesh, mat, p0, p1, r0, r1, w, seg=14, caps=3, waist=0.0, mids=1, flat=1.0):
    L = np.linalg.norm(p1 - p0)
    prof = [(-np.cos(a) * r0 / L, np.sin(a) * r0) for a in np.linspace(0, np.pi / 2, caps + 1)]
    prof += [(t, r0 + (r1 - r0) * t - waist * np.sin(np.pi * t)) for t in np.linspace(0, 1, mids + 2)[1:-1]]
    prof += [(1 + np.sin(a) * r1 / L, np.cos(a) * r1) for a in np.linspace(0, np.pi / 2, caps + 1)]
    lathe(mesh, mat, p0, p1, prof, w, seg, flat)

def blob(mesh, mat, c, r, w, e=(1, 1), rows=10, seg=16, shape=None):
    """a superellipsoid: e 1 round, smaller boxier; shape: each point changed after"""
    pw = lambda x, k: np.sign(x) * abs(x) ** k
    P = []
    for i in range(rows + 1):
        f = -np.pi / 2 + np.pi * i / rows
        for k in range(seg):
            a = TAU * k / seg
            p = V(pw(np.cos(f), e[0]) * pw(np.cos(a), e[1]), pw(np.sin(f), e[0]), pw(np.cos(f), e[0]) * pw(np.sin(a), e[1]))
            if i in (0, rows):
                p[0] = p[2] = 0
            p = c + p * r
            P.append(shape(p) if shape else p)
    P = np.array(P)
    piece(mesh, mat, P, grid(rows + 1, seg), [w(p) for p in P] if callable(w) else w)

def ring(mesh, mat, c, axis, R, r, w, seg=24, tube=8, wide=1.0, bump=None, oval=(1, 1)):
    """a torus; wide: its tube longer along the axis; oval: the ring's two radii"""
    d, u, v = frame(axis)
    P = []
    for i in range(tube):
        b = TAU * i / tube
        for k in range(seg):
            a = TAU * k / seg
            q = r * (bump(a, b) if bump else 1)
            out = u * np.cos(a) * oval[0] + v * np.sin(a) * oval[1]
            P.append(c + out * R + out / np.linalg.norm(out) * np.cos(b) * q + d * (np.sin(b) * q * wide))
    t = []
    for i in range(tube):
        for k in range(seg):
            a, b, e, f = i * seg + k, i * seg + (k + 1) % seg, (i + 1) % tube * seg + k, (i + 1) % tube * seg + (k + 1) % seg
            t += [(a, b, e), (b, f, e)]
    P = np.array(P)
    piece(mesh, mat, P, t, [w(p) for p in P] if callable(w) else w)

def between(*stops):
    """weights by height: (y, bone) from the lowest up"""
    def w(p):
        for (y0, b0), (y1, b1) in zip(stops, stops[1:]):
            if p[1] <= y1:
                k = float(np.clip((p[1] - y0) / (y1 - y0), 0, 1))
                k = k * k * (3 - 2 * k)
                return {b0: 1 - k, b1: k}
        return {stops[-1][1]: 1.0}
    return w

# ---- the body
trunk = between((.86, "Hips"), (.94, "Spine"), (1.02, "Chest"), (1.09, "UpperChest"))
def body(y0, y1, prof, mat, w, seg=24, flat=.78):
    # (turned about y: u is x there, v is -z or z; the belly a little ahead)
    lathe("Body", mat, V(0, y0, 0), V(0, y1, 0), prof, w, seg, flat)
# the chest: an egg, wide at the shoulders; the hips: a bowl
egg = lambda t: (np.sin(np.pi * np.clip(t, 0, 1) ** .86)) ** .42
body(.995, 1.265, [(t, .158 * egg(t)) for t in (1 - np.cos(np.linspace(0, np.pi, 14))) / 2], "Shell", trunk)
body(.745, .925, [(t, .142 * np.sin(np.pi * t) ** .45) for t in (1 - np.cos(np.linspace(0, np.pi, 10))) / 2], "Shell", "Hips")
# the waist: soft, ribbed
body(.885, 1.035, [(t, .108 + .007 * np.cos(t * TAU * 4)) for t in np.linspace(0, 1, 17)], "Joint", trunk, 20, .80)
ring("Body", "Tint", V(0, .905, 0), V(0, 1, 0), .121, .0085, "Hips", 24, 5, 1.5, oval=(1, .79))
capsule("Body", "Joint", V(0, 1.23, 0), V(0, 1.32, 0), .050, .050, between((1.25, "Neck"), (1.31, "Head")), 16, 2)
# ---- arms and legs
for side, s in (("Left", 1), ("Right", -1)):
    j = lambda n: at(side + n)
    X = V(s, 0, 0)
    blob("Body", "Joint", V(.150 * s, 1.177, 0), V(.040, .046, .046), side + "Shoulder", rows=5, seg=10)
    blob("Body", "Shell", j("UpperArm") + X * .012, V(.054, .056, .056), side + "UpperArm", (.9, .9), 7, 14)
    capsule("Body", "Shell", j("UpperArm") + X * .05, j("LowerArm") - X * .05, .040, .036, side + "UpperArm", waist=.002)
    blob("Body", "Joint", j("LowerArm"), V(.036, .034, .034), side + "LowerArm", rows=6, seg=10)
    capsule("Body", "Shell", j("LowerArm") + X * .045, j("Hand") - X * .055, .035, .044, side + "LowerArm", waist=-.002)
    ring("Body", "Tint", j("Hand") - X * .020, X, .033, .0115, side + "LowerArm", 16, 6, 1.35)
    blob("Body", "Joint", j("Hand"), V(.030, .024, .026), side + "Hand", rows=5, seg=10)
    blob("Body", "Shell", j("Hand") + X * .050, V(.044, .021, .044), side + "Hand", (.7, .7), 8, 16)
    for f in (*FINGERS, "Thumb"):
        segs = [side + f + k for k in ("Proximal", "Intermediate", "Distal")]
        r = .0118 if f == "Thumb" else .0098 if f == "Little" else .0108
        d = at(segs[2]) - at(segs[1])
        d /= np.linalg.norm(d)
        ends = [at(segs[1]), at(segs[2]), at(segs[2]) + d * (.019 if f == "Thumb" else .014)]
        for k, seg in enumerate(segs):
            # (a dark joint in each knuckle, a white sleeve over the rest)
            blob("Body", "Joint", at(seg), V(1, 1, 1) * r * .93, seg, rows=4, seg=6)
            a, e = at(seg), ends[k]
            n = np.linalg.norm(e - a)
            capsule("Body", "Shell", a + d * min(.006, n * .3), e - d * (.006 if k < 2 else 0), r, r * .97, seg, 7, 2, mids=0)
    blob("Body", "Joint", j("UpperLeg"), V(.056, .058, .058), side + "UpperLeg", rows=6, seg=12)
    capsule("Body", "Shell", j("UpperLeg") - V(0, .055, 0), j("LowerLeg") + V(0, .066, 0), .064, .050, side + "UpperLeg", 16)
    blob("Body", "Joint", j("LowerLeg"), V(.045, .046, .046), side + "LowerLeg", rows=6, seg=12)
    capsule("Body", "Shell", j("LowerLeg") - V(0, .060, 0), j("Foot") + V(0, .078, 0), .048, .057, side + "LowerLeg", 16, waist=-.004)
    ring("Body", "Tint", j("Foot") + V(0, .040, .002), V(0, 1, 0), .046, .0145, side + "LowerLeg", 18, 6, 1.2)
    blob("Body", "Joint", j("Foot") - V(0, .008, 0), V(.040, .036, .040), side + "Foot", rows=5, seg=10)
    def toes(p, s=side):
        k = float(np.clip((p[2] - .070) / .035, 0, 1))
        return {s + "Foot": 1 - k, s + "Toes": k}
    def boot(p, lo, hi):
        q = p.copy()
        q[1] = np.clip(q[1], lo, hi)
        return q
    c = V(.095 * s, .022, .036)
    blob("Body", "Shell", c, V(.055, .072, .112), toes, (.8, .85), 10, 18, lambda p: boot(p, .016, 1) - V(0, max(0, p[2] - .05) * max(0, p[1] - .02) * 3.2, 0))
    blob("Body", "Tint", c, V(.060, .030, .118), toes, (.45, .85), 6, 18, lambda p: boot(p, 0, .024))

# ---- the head, and what its face is laid on
HC, HR, HE = V(0, 1.455, 0), V(.170, .150, .148), (.72, .80)
blob("Body", "Shell", HC, HR, "Head", HE, 16, 28)
def skin(x, y):
    """how far ahead the head's surface is at (x, y) from its middle"""
    c = max(0.0, 1 - abs(y / HR[1]) ** (2 / HE[0]))
    return HR[2] * max(0.0, c ** (HE[0] / HE[1]) - abs(x / HR[0]) ** (2 / HE[1])) ** (HE[1] / 2)
def screen(rows=7, seg=40, w=.128, h=.090):
    P = []
    for i in range(rows):
        r = min(1, i / (rows - 2))   # (the last row straight in, under the shell: a clean edge)
        for k in range(seg):
            a = TAU * k / seg
            q = (abs(np.cos(a)) ** 4 + abs(np.sin(a)) ** 4) ** -.25   # (a soft-cornered rectangle)
            x, y = w * q * np.cos(a) * r, h * q * np.sin(a) * r
            P.append(HC + V(x, y, skin(x, y) + (.0055 - .0025 * r ** 6 if i < rows - 1 else -.006)))
    piece("Body", "Screen", P, grid(rows, seg), "Head")
screen()
# a small aerial with a round tip, off centre
capsule("Body", "Joint", HC + V(-.052, .125, -.01), HC + V(-.060, .163, -.012), .0055, .0045, "Head", 8, 2, mids=0)
blob("Body", "Tint", HC + V(-.061, .173, -.012), V(.0135, .0135, .0135), "Head", rows=6, seg=10)
# headphones: a band over the head, a pad at each ear
def band():
    P, n, tube = [], 19, 6
    for i in range(tube):
        b = TAU * i / tube
        for k in range(n):
            a = np.pi * k / (n - 1)
            o = V(np.cos(a), np.sin(a), 0)
            P.append(HC + V(o[0] * .180, o[1] * .158, -.012) + o * np.cos(b) * .007 + V(0, 0, np.sin(b) * .017))
    t = []
    for i in range(tube):
        for k in range(n - 1):
            a, b, e, f = i * n + k, i * n + k + 1, (i + 1) % tube * n + k, (i + 1) % tube * n + k + 1
            t += [(a, b, e), (b, f, e)]
    piece("Headphones", "Joint", P, t, "Head")
band()
for s in (1, -1):
    c = HC + V(.166 * s, -.006, -.012)
    lathe("Headphones", "Joint", c, c + V(.022 * s, 0, 0), [(0, 0), (0, .050), (.5, .054), (1, .050), (1, 0)], "Head", 18)
    lathe("Headphones", "Tint", c + V(.018 * s, 0, 0), c + V(.040 * s, 0, 0), [(0, 0), (0, .044), (.45, .046), (.8, .040), (1, .028), (1.02, 0)], "Head", 18)

# ---- the scarf: a thick knitted loop, its end hanging before the chest on three swinging bones
knit = lambda a, b: 1 + .07 * np.cos(a * 15 + b * 2) + .03 * np.cos(b * 4)
ring("Scarf", "Tint", V(0, 1.246, .006), V(.0, 1, .10), .088, .034, "UpperChest", 60, 8, .85, knit, (1, .92))
ring("Scarf", "Tint", V(.004, 1.216, .012), V(.10, 1, .16), .100, .030, "UpperChest", 60, 7, .85, knit, (1, .92))
def tail(x0, y1, n):
    P, W, seg = [], [], 10
    for i in range(n + 1):
        t = i / n
        y = 1.215 - t * (1.215 - y1)
        c = V(x0 + .016 * t, y, .118 + .040 * np.sin(min(1, t * 1.6) * np.pi / 2))
        wide, thick = (.036 + .006 * t, .0125) if 0 < i < n else (.030, .004)
        rib = 1 + .10 * np.cos(i * np.pi)
        f = {"Scarf1": np.clip(1 - (t - .25) / .3, 0, 1)}
        f["Scarf3"] = np.clip((t - .50) / .3, 0, 1)
        f["Scarf2"] = max(0, 1 - f["Scarf1"] - f["Scarf3"])
        for k in range(seg):
            a = TAU * k / seg
            P.append(c + V(np.sign(np.cos(a)) * abs(np.cos(a)) ** .6 * wide, 0, np.sin(a) * thick * rib))
            W.append({b: float(v) for b, v in f.items() if v > 0})
    piece("Scarf", "Tint", P, grid(n + 1, seg), W)
    return P[-seg:]
tail(.060, .985, 20)
for k in range(5):   # (its fringe)
    x = .076 + (k - 2) * .0165
    capsule("Scarf", "Tint", V(x, .986, .158), V(x + (k - 2) * .001, .962, .158), .0058, .0050, "Scarf3", 6, 2, mids=0)

# ---- the face: strips on the screen, each between a line above and one below, so that any shape becomes any other
COLS = 12
def strip(cx, cy, w, up, down, curve=0.0, slant=0.0, power=.6, lift=.0072):
    """2w wide; so far up and down of its line, which bends (curve: its ends that much higher) and slants"""
    top, low = [], []
    for i in range(COLS + 1):
        u = -np.cos(np.pi * i / COLS)
        s = np.sin(np.pi * i / COLS) ** power
        y = cy + curve * u * u + slant * u
        for row, d in ((top, up), (low, -down)):
            x, yy = cx + u * w, y + d * s
            row.append(HC + V(x, yy, skin(x, yy) + lift))
    return np.array(top + low)
STRIP = [t for i in range(COLS) for t in ((i, i + COLS + 1, i + 1), (i + 1, i + COLS + 1, i + COLS + 2))]
EYE, EY, MY = .050, .010, -.044
def eyes(l, r=None):   # (w, up, down, curve, slant: that of the outer end)
    r = r or l
    f = lambda e, s: strip(EYE * s + (e[5] if len(e) > 5 else 0) * s, EY + (e[6] if len(e) > 6 else 0), e[0], e[1], e[2], e[3], e[4] * s, .25 if e[1] < .006 else .6)   # (a thin line: blunt ends)
    return [f(l, 1), f(r, -1)]
def mouth(w, up, down, curve=0.0, y=0.0):
    return [strip(0, MY + y, w, up, down, curve)]
def cheeks(k):
    return [strip(.088 * s, -.030, .013 * k + 1e-4, .006 * k, .006 * k, lift=.0068) for s in (1, -1)]
E_REST, M_REST = (.0165, .027, .027, 0, 0), (.020, .0032, .0032, .009, -.002)
E_SHUT, E_HAPPY = (.021, .0030, .0030, .004, 0), (.022, .0050, .0050, -.024, 0, 0, .012)
rest = eyes(E_REST) + mouth(*M_REST) + cheeks(0)
def face(e=None, m=None, c=None):
    return [q - p for p, q in zip(rest, (e or rest[:2]) + (m or rest[2:3]) + (c or rest[3:]))]
SHAPES = {"vrc.blink": face(eyes(E_SHUT))}
for v, m in {"sil": M_REST, "PP": (.014, .0028, .0028, .002), "FF": (.017, .0035, .0055, .002), "TH": (.018, .005, .006, .002), "DD": (.019, .006, .007, .002),
             "kk": (.020, .007, .008, .002), "CH": (.013, .008, .009), "SS": (.021, .0045, .0055, .003), "nn": (.018, .0045, .006, .002), "RR": (.014, .007, .008),
             "aa": (.021, .010, .020, .002), "E": (.025, .007, .011, .004), "ih": (.023, .006, .009, .003), "oh": (.015, .013, .015), "ou": (.010, .009, .010)}.items():
    SHAPES["vrc.v_" + v] = face(m=mouth(*m))
SHAPES["Happy"] = face(eyes(E_HAPPY), mouth(.027, .0035, .013, .008))
SHAPES["Sad"] = face(eyes((.0165, .015, .020, 0, -.008, 0, -.006)), mouth(.019, .0032, .0032, -.009, .001))
SHAPES["Angry"] = face(eyes((.021, .011, .017, 0, .009)), mouth(.021, .0032, .0032, -.004))
SHAPES["Surprised"] = face(eyes((.024, .030, .030, 0, 0, 0, .004)), mouth(.012, .012, .014, 0, -.004))
SHAPES["Wink"] = face(eyes(E_REST, E_HAPPY), mouth(.024, .0035, .008, .008))
SHAPES["Sleepy"] = face(eyes((.021, .0032, .0050, .006, 0, 0, -.006)), mouth(.009, .004, .005))
SHAPES["Blush"] = face(c=cheeks(1))
def heart(cx, cy, k):
    top, low = [], []
    for i in range(COLS + 1):
        u = -np.cos(np.pi * i / COLS)
        t = np.sqrt(max(0, 1 - (2 * abs(u) - 1) ** 2)) * .62 + .30 * (1 - abs(u))
        for row, y in ((top, t), (low, -1.15 * (1 - abs(u)) ** .85)):
            x, yy = cx + u * k, cy + y * k
            row.append(HC + V(x, yy, skin(x, yy) + .0072))
    return np.array(top + low)
SHAPES["Love"] = face([heart(EYE, EY + .004, .026), heart(-EYE, EY + .004, .026)], mouth(.024, .0035, .008, .008))
for i, p in enumerate(rest):
    piece("Face", "Glow", p, STRIP, "Head", {n: d[i] for n, d in SHAPES.items()}, V(0, 0, 1))
# a little heart of light on its chest
def chest(x, y):
    t = (y - .995) / .270
    r = .158 * egg(t)
    return .78 * np.sqrt(max(0, r * r - x * x))
h = heart(0, 0, 1) - HC
hp = []
for i in range(2 * COLS + 2):
    u = -np.cos(np.pi * (i % (COLS + 1)) / COLS)
    top = i <= COLS
    y = np.sqrt(max(0, 1 - (2 * abs(u) - 1) ** 2)) * .62 + .30 * (1 - abs(u)) if top else -1.15 * (1 - abs(u)) ** .85
    x, y = -.062 + u * .017, 1.118 + y * .017
    hp.append(V(x, y, chest(x, y) + .0022))
piece("Body", "Glow", hp, STRIP, "UpperChest", facing=V(0, 0, 1))

# ---- written as a GLB
def png(rgb):
    raw = b"".join(b"\0" + bytes(rgb) * 4 for _ in range(4))
    ch = lambda t, d: struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d))
    return b"\x89PNG\r\n\x1a\n" + ch(b"IHDR", struct.pack(">IIBBBBB", 4, 4, 8, 2, 0, 0, 0)) + ch(b"IDAT", zlib.compress(raw, 9)) + ch(b"IEND", b"")
MATS = {"Shell": ((243, 242, 239), .42, 0), "Joint": ((58, 60, 68), .75, 0), "Tint": ((232, 116, 74), .85, 0), "Screen": ((16, 18, 26), .12, 0), "Glow": ((255, 158, 92), .5, 1)}
g = {"asset": {"version": "2.0", "generator": "Spatia tools/make_default_avatar.py"}, "scene": 0, "nodes": [], "meshes": [], "skins": [], "accessors": [],
     "bufferViews": [], "buffers": [], "materials": [], "textures": [], "images": []}
blobs = bytearray()
def view(data, **kw):
    while len(blobs) % 4:
        blobs.append(0)
    g["bufferViews"].append({"buffer": 0, "byteOffset": len(blobs), "byteLength": len(data), **kw})
    blobs.extend(data)
    return len(g["bufferViews"]) - 1
def acc(a, ctype, kind, **kw):
    a = np.ascontiguousarray(a)
    box = {"min": a.min(0).tolist(), "max": a.max(0).tolist()} if kind == "VEC3" else {}
    g["accessors"].append({"bufferView": view(a.tobytes(), **kw), "componentType": ctype, "count": len(a), "type": kind, **box})
    return len(g["accessors"]) - 1
for n, (rgb, rough, glow) in MATS.items():
    g["images"].append({"bufferView": view(png(rgb)), "mimeType": "image/png"})
    g["textures"].append({"source": len(g["images"]) - 1})
    t = {"index": len(g["textures"]) - 1}
    m = {"name": n, "pbrMetallicRoughness": {"baseColorTexture": t, "metallicFactor": 0, "roughnessFactor": rough}}
    if glow:
        m["emissiveTexture"], m["emissiveFactor"] = t, [.45, .45, .45]
    g["materials"].append(m)
for n in NAMES:
    p = B[n][0]
    g["nodes"].append({"name": n, "translation": (at(n) - (at(p) if p else 0)).round(6).tolist()})
for n in NAMES:
    kids = [i for i, k in enumerate(NAMES) if B[k][0] == n]
    if kids:
        g["nodes"][NAMES.index(n)]["children"] = kids
inv = np.tile(np.eye(4, dtype=np.float32), (len(NAMES), 1, 1))
inv[:, 3, :3] = [-at(n) for n in NAMES]   # (column major)
g["skins"].append({"joints": list(range(len(NAMES))), "skeleton": 0, "inverseBindMatrices": acc(inv.reshape(-1, 16), 5126, "MAT4")})
total = 0
roots = [0]
for name, mats in meshes.items():
    mesh = {"name": name, "primitives": []}
    for mat, ps in mats.items():
        off, T = 0, []
        for P, N, t, w, mo in ps:
            T.append(t + off)
            off += len(P)
        P, N, T = np.concatenate([p[0] for p in ps]), np.concatenate([p[1] for p in ps]), np.concatenate(T)
        used = np.unique(T)   # (points no face has: left out)
        new = np.zeros(len(P), int)
        new[used] = np.arange(len(used))
        W = [w for p in ps for w in p[3]]
        J, K = np.zeros((len(P), 4), np.uint8), np.zeros((len(P), 4), np.float32)
        for i, w in enumerate(W):
            top = sorted(((v, NAMES.index(b)) for b, v in w.items() if v > 1e-4), reverse=True)[:4]
            s = sum(v for v, _ in top)
            for k, (v, b) in enumerate(top):
                J[i, k], K[i, k] = b, v / s
        prim = {"attributes": {"POSITION": acc(P[used].astype(np.float32), 5126, "VEC3", target=34962), "NORMAL": acc(N[used].astype(np.float32), 5126, "VEC3", target=34962),
                               "TEXCOORD_0": acc(np.full((len(used), 2), .5, np.float32), 5126, "VEC2", target=34962),
                               "JOINTS_0": acc(J[used], 5121, "VEC4", target=34962), "WEIGHTS_0": acc(K[used], 5126, "VEC4", target=34962)},
                "indices": acc(new[T].astype(np.uint16).reshape(-1), 5123, "SCALAR", target=34963), "material": list(MATS).index(mat)}
        total += len(T)
        if name == "Face":
            prim["targets"] = [{"POSITION": acc(np.concatenate([p[4][s] for p in ps])[used].astype(np.float32), 5126, "VEC3")} for s in SHAPES]
            mesh["extras"] = {"targetNames": list(SHAPES)}
        mesh["primitives"].append(prim)
    g["meshes"].append(mesh)
    g["nodes"].append({"name": name, "mesh": len(g["meshes"]) - 1, "skin": 0})
    roots.append(len(g["nodes"]) - 1)
g["scenes"] = [{"nodes": roots}]
while len(blobs) % 4:
    blobs.append(0)
g["buffers"].append({"byteLength": len(blobs)})
js = json.dumps(g, separators=(",", ":")).encode()
js += b" " * (-len(js) % 4)
out = Path(sys.argv[1] if len(sys.argv) > 1 else "assets/avatars/default")
out.mkdir(parents=True, exist_ok=True)
(out / "default.glb").write_bytes(struct.pack("<III", 0x46546C67, 2, 28 + len(js) + len(blobs)) + struct.pack("<II", len(js), 0x4E4F534A) + js +
                                  struct.pack("<II", len(blobs), 0x004E4942) + blobs)
smile = lambda n: {"name": n, "group": "Face", "shapes": {n: 1}, "expression": True}
(out / "avatar.json").write_text(json.dumps({
    "model": "default.glb", "name": "Cozy robot", "author": "Dev1lroot Software", "description": "Spatia's own: whoever has no avatar yet wears it",
    "blink": "vrc.blink",
    "physics": {"Scarf1": {"stiffness": 0.45, "damping": 0.3, "gravity": 0.3, "chain": True}},
    "sliders": [{"name": "Colour", "hue": ["Tint", "Glow"]}],
    "toggles": [smile(n) for n in ("Happy", "Sad", "Angry", "Surprised", "Wink", "Love", "Sleepy")] +
               [{"name": "Blush", "shapes": {"Blush": 1}, "expression": True},
                {"name": "Scarf", "parts": ["Scarf"], "default": True}, {"name": "Headphones", "parts": ["Headphones"], "default": True}],
}, indent=2) + "\n")
print(f"{total} triangles, {len(NAMES)} bones, {len(SHAPES)} shapes, {(out / 'default.glb').stat().st_size // 1024} KB")
