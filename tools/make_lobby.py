#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Spatia - makes the lobby world: a square kilometre of ground (plains in the middle, low hills round them, a forested
# rim, four ponds), its textures and surfaces painted on, its ponds filled with water (func_water volumes). Its materials and
# surfaces are written by name only: Forma makes them the library's and plants the surfaces' trees and rocks:
#
#   tools/make_lobby.py lobby.scena
#   QT_QPA_PLATFORM=offscreen forma --plant-surfaces lobby.scena --from-library
#
# Everything comes from fixed seeds: the same world each time.
import io, json, math, sys, zipfile

SIZE = 1000.0       # metres across
STEP = 4.0          # metres between the ground's corners
HALF = SIZE / 2
N = int(SIZE / STEP) + 1

# ---- smooth noise (value noise, hashed integers: the same everywhere)
def h32(x, y, s):
    n = (x * 374761393 + y * 668265263 + s * 2147483647) & 0xFFFFFFFF
    n = ((n ^ (n >> 13)) * 1274126177) & 0xFFFFFFFF
    return ((n ^ (n >> 16)) & 0xFFFFFF) / float(0xFFFFFF)

def noise(x, y, s):
    xi, yi = math.floor(x), math.floor(y)
    fx, fy = x - xi, y - yi
    ux, uy = fx * fx * (3 - 2 * fx), fy * fy * (3 - 2 * fy)
    a, b = h32(xi, yi, s), h32(xi + 1, yi, s)
    c, d = h32(xi, yi + 1, s), h32(xi + 1, yi + 1, s)
    return (a + (b - a) * ux) + ((c + (d - c) * ux) - (a + (b - a) * ux)) * uy

def fbm(x, y, s, octaves=4):
    v, amp, tot = 0.0, 1.0, 0.0
    for o in range(octaves):
        v += noise(x, y, s + o * 31) * amp
        tot += amp
        x, y, amp = x * 2.03, y * 2.03, amp * 0.5
    return v / tot

def smooth(a, b, x):
    t = min(1.0, max(0.0, (x - a) / (b - a)))
    return t * t * (3 - 2 * t)

# ---- the ponds: centre, radius (metres)
PONDS = [(95, 60, 16), (-150, -40, 24), (40, -170, 13), (-60, 175, 18)]

def ground(x, y):
    r = math.hypot(x, y)
    e = max(abs(x), abs(y))
    h = 0.8 * (fbm(x / 90, y / 90, 1) - 0.5)                                  # the plains: gently rolling
    h += smooth(140, 330, r) * 10 * fbm(x / 120 + 7, y / 120 + 3, 2, 5)      # low hills round them
    h += smooth(360, 500, e) ** 2 * (16 + 12 * fbm(x / 70 + 11, y / 70, 3))   # the rim, rising to the forest
    return h

H0 = ground(0, 0)
POND_LEVEL = []
for (cx, cy, R) in PONDS:
    POND_LEVEL.append(ground(cx, cy))

def height(x, y):
    h = ground(x, y)
    h = H0 + (h - H0) * smooth(22, 50, math.hypot(x, y))                      # where players come in: level
    for (cx, cy, R), bank in zip(PONDS, POND_LEVEL):
        d = math.hypot(x - cx, y - cy)
        k = 1 - smooth(R + 2, R + 12, d)                                       # its banks: level
        h = h + (bank - h) * k
        if d < R:
            h = min(h, bank - 2.4 * (1 - smooth(0.3 * R, R, d)))               # dug: a bowl 2.4 m deep
    return h

def water_level(i):
    return POND_LEVEL[i] - 0.3

# ---- the ground: corners, two triangles a square
verts = []
for j in range(N):
    for i in range(N):
        x, y = -HALF + i * STEP, -HALF + j * STEP
        verts.append((x, y, height(x, y)))
def vid(i, j): return j * N + i

faces, edges = [], {}
def edge(a, b):
    k = (min(a, b), max(a, b))
    if k not in edges: edges[k] = len(edges)
def normal(a, b, c):
    ax, ay, az = verts[a]; bx, by, bz = verts[b]; cx, cy, cz = verts[c]
    ux, uy, uz = bx - ax, by - ay, bz - az
    vx, vy, vz = cx - ax, cy - ay, cz - az
    nx, ny, nz = uy * vz - uz * vy, uz * vx - ux * vz, ux * vy - uy * vx
    l = math.sqrt(nx * nx + ny * ny + nz * nz) or 1
    return [nx / l, ny / l, nz / l]
for j in range(N - 1):
    for i in range(N - 1):
        a, b, c, d = vid(i, j), vid(i + 1, j), vid(i + 1, j + 1), vid(i, j + 1)
        tris = [(a, b, c), (a, c, d)] if (i + j) % 2 == 0 else [(a, b, d), (b, c, d)]
        for t in tris:
            faces.append({"outer": list(t), "normal": normal(*t), "front": {"material": 0}, "back": {"material": -1}})
            for k in range(3): edge(t[k], t[(k + 1) % 3])

# ---- materials (by name: Forma makes them the library's) and surfaces
MATERIALS = ["Meadow", "Varied Forest Floor", "Rock", "Sand", "Mud", "Water"]
SURFACES = ["Meadow Grass", "Tall Grass", "Reeds", "Pine Forest", "Broadleaf Forest", "Bushes", "Boulders", "Crystals", "Pebbles"]
M = {n: i for i, n in enumerate(MATERIALS + SURFACES)}

# groves of broadleaf trees and patches of tall grass (centre x, y, radius)
GROVES = [(250, 120, 30), (-230, 160, 26), (-260, -210, 32), (190, -250, 28), (-20, 300, 24), (320, -40, 22)]
TALL = [(60, 20, 10), (-45, 70, 12), (-90, -60, 11), (130, -80, 13), (20, -110, 9), (-140, 90, 12), (180, 170, 14), (-200, -130, 13)]
CRYSTALS = [(230, -170, 9), (-300, 40, 7)]

paint = []
for v, (x, y, z) in enumerate(verts):
    r = math.hypot(x, y)
    e = max(abs(x), abs(y))
    i, j = int(round((x + HALF) / STEP)), int(round((y + HALF) / STEP))
    zx = (verts[vid(min(i + 1, N - 1), j)][2] - verts[vid(max(i - 1, 0), j)][2]) / (2 * STEP)
    zy = (verts[vid(i, min(j + 1, N - 1))][2] - verts[vid(i, max(j - 1, 0))][2]) / (2 * STEP)
    slope = math.hypot(zx, zy)
    pond = min((math.hypot(x - cx, y - cy) / R for (cx, cy, R) in PONDS))
    pondR = min(PONDS, key=lambda p: math.hypot(x - p[0], y - p[1]) / p[2])[2]
    pondD = min(math.hypot(x - cx, y - cy) for (cx, cy, R) in PONDS)
    # textures
    tex = {}
    tex["Varied Forest Floor"] = smooth(380, 440, e) * (0.75 + 0.25 * fbm(x / 30, y / 30, 9))
    for (cx, cy, R) in GROVES:
        tex["Varied Forest Floor"] = max(tex["Varied Forest Floor"], 0.45 * (1 - smooth(R * 0.6, R * 1.1, math.hypot(x - cx, y - cy))))
    tex["Rock"] = smooth(0.42, 0.75, slope)
    tex["Sand"] = (1 - smooth(pondR + 1, pondR + 4, pondD)) * smooth(0.55, 0.8, pond)
    tex["Mud"] = 1 - smooth(0.55, 0.8, pond)
    tot = sum(tex.values())
    if tot > 1: tex = {k: w / tot for k, w in tex.items()}
    for k, w in tex.items():
        if w > 0.02: paint.append([v, M[k], round(w, 3)])
    # surfaces: [weight, size]
    dry = pond > 1.0 and e < 495
    srf = {}
    if dry:
        srf["Meadow Grass"] = ((1.0 if r < 28 else 0.17) * (1 - smooth(90, 120, r)), 1.0)   # (thick round spawn, thinner out to 120 m)
        for (cx, cy, R) in TALL:
            d = math.hypot(x - cx, y - cy)
            if d < R * 1.3: srf["Tall Grass"] = (0.6 * (1 - smooth(R * 0.7, R * 1.3, d)), 0.9 + 0.4 * fbm(x / 8, y / 8, 21))
        reed = (1 - smooth(pondR + 1.5, pondR + 4.5, pondD)) if pond > 0.8 else 0
        if reed > 0: srf["Reeds"] = (0.6 * reed, 1.0)
        f = smooth(410, 450, e) * smooth(0.35, 0.6, fbm(x / 60, y / 60, 31))
        if f > 0: srf["Pine Forest"] = (0.22 * f, 0.9 + 0.3 * fbm(x / 40, y / 40, 33))
        for (cx, cy, R) in GROVES:
            d = math.hypot(x - cx, y - cy)
            if d < R: srf["Broadleaf Forest"] = (0.8 * (1 - smooth(R * 0.6, R, d)), 1.0)
        b = smooth(160, 260, r) * (1 - smooth(400, 440, e)) * smooth(0.6, 0.75, fbm(x / 35, y / 35, 41))
        if b > 0: srf["Bushes"] = (0.08 * b, 1.0)
        s = smooth(120, 240, r) * smooth(0.62, 0.8, fbm(x / 45, y / 45, 51))
        if slope > 0.3: s = max(s, 0.5 * smooth(0.3, 0.6, slope))
        if s > 0: srf["Boulders"] = (0.06 * s, 1.0)
        for (cx, cy, R) in CRYSTALS:
            d = math.hypot(x - cx, y - cy)
            if d < R: srf["Crystals"] = (1 - smooth(R * 0.5, R, d), 1.0)
    if 0.8 < pond < 1.6: srf["Pebbles"] = (0.6 * (1 - smooth(1.0, 1.6, pond)), 1.0)
    for k, (w, sc) in srf.items():
        if w > 0.02: paint.append([v, M[k], round(w, 3)] + ([round(sc, 3)] if abs(sc - 1) > 0.01 else []))

# ---- the ponds' water: a volume each, a round prism from the surface down under the bowl's bottom (swum in, seen
# under through Spatia's underwater look)
components, instances = [], []
for n, (cx, cy, R) in enumerate(PONDS):
    seg, rr, down = 40, R + 1.5, 2.6
    ring = [[cx + rr * math.cos(2 * math.pi * k / seg), cy + rr * math.sin(2 * math.pi * k / seg)] for k in range(seg)]
    vs = [[x, y, 0] for (x, y) in ring] + [[x, y, -down] for (x, y) in ring]
    es = [{"v": [k, (k + 1) % seg]} for k in range(seg)] + [{"v": [seg + k, seg + (k + 1) % seg]} for k in range(seg)] + \
         [{"v": [k, seg + k]} for k in range(seg)]
    W = {"material": M["Water"]}
    fs = [{"outer": list(range(seg)), "normal": [0, 0, 1], "front": W, "back": W},
          {"outer": [seg + k for k in reversed(range(seg))], "normal": [0, 0, -1], "front": W, "back": W}]
    for k in range(seg):
        a2 = 2 * math.pi * (k + 0.5) / seg
        fs.append({"outer": [k, seg + k, seg + (k + 1) % seg, (k + 1) % seg], "normal": [round(math.cos(a2), 4), round(math.sin(a2), 4), 0], "front": W, "back": W})
    components.append({"name": "Pond %d" % (n + 1), "uid": "lobby-pond-%d" % (n + 1), "vertices": vs, "edges": es,
                       "faces": fs, "nextCurve": 0, "baked": None})
    instances.append({"component": n, "transform": [1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, water_level(n), 1], "collision": False,
                      "entity": {"classname": "func_water", "targetname": "pond%d" % (n + 1), "startState": "", "script": ""}})

body = {"format": "Forma", "version": 3, "units": "meter", "up": "Z", "nextCurve": 0,
        "vertices": [[round(x, 3), round(y, 3), round(z, 3)] for (x, y, z) in verts],
        "edges": [{"v": list(k), "soft": True, "smooth": True} for k in sorted(edges, key=edges.get)],
        "faces": faces, "paint": paint, "components": components, "instances": instances}

def materia(name, surface):
    j = {"format": "Materia", "version": 1, "name": name, "color": [0.5, 0.6, 0.4, 1], "opacity": 1}
    if surface: j["surfaceOnly"] = True
    if name == "Water": j.update({"color": [0.16, 0.36, 0.42, 1], "opacity": 0.65, "blend": True})
    b = io.BytesIO()
    with zipfile.ZipFile(b, "w", zipfile.ZIP_DEFLATED) as z: z.writestr("material.json", json.dumps(j))
    return b.getvalue()

names = MATERIALS + SURFACES
mats = ["materials/%02d-%s.materia" % (i, n) for i, n in enumerate(names)]
spawn_z = height(0, -6)
scene = {"format": "Scena", "version": 1, "body": "body.forma", "guides": [], "materials": mats,
         "objects": [{"kind": "spawn", "name": "Spawn Point", "pos": [0, -6, round(spawn_z, 3)], "target": [0, 40, round(spawn_z, 3)]}],
         "view": {"camera": {"eye": [-160, -260, 120], "target": [0, 0, 0], "fov": 35, "perspective": True},
                  "style": {"sky": True, "sun": True, "shadows": True, "ground": False, "edges": False, "profiles": False, "faceStyle": 3,
                            "sunAltitude": 42, "sunAzimuth": 210, "sunIntensity": 1, "ambientOcclusion": False, "antialiasing": True}}}
with zipfile.ZipFile(sys.argv[1], "w", zipfile.ZIP_DEFLATED) as z:
    z.writestr("scene.json", json.dumps(scene))
    z.writestr("body.forma", json.dumps(body, separators=(",", ":")))
    for path, n in zip(mats, names): z.writestr(path, materia(n, n in SURFACES))
print("%d corners, %d triangles, %d painted weights, %d ponds" % (len(verts), len(faces), len(paint), len(PONDS)))
