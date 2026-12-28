#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Spatia - makes two rooms, all of boxes, lights and spawn points (Forma's axes: Z up, metres):
#   the Classroom   a blackboard to paint on before a class, chalks (pens) on its tray
#   the Theater     a stage, rows of seats going up, an 8 m screen (a browser: a site, or the host's own stream)
#
#   tools/make_rooms.py assets/worlds
#
# writes classroom/ and theater/ there, each with world.json and world.scena; spatia-pack makes them .world.
import json, math, os, sys, zipfile, io

class Room:
    def __init__(self):
        self.verts, self.faces, self.edges, self.mats, self.objects = [], [], [], {}, []

    def material(self, name, rgb, rough=0.85, metal=0.0, glow=0.0):
        self.mats[name] = {"format": "Materia", "version": 1, "name": name, "color": [*rgb, 1], "opacity": 1, "roughness": rough,
                           "metallic": metal, "pbr": True, **({"emission": [*[round(c * glow, 3) for c in rgb], 1]} if glow else {})}

    # a box from corner a to corner b
    def box(self, mat, a, b):
        x0, y0, z0 = (min(p, q) for p, q in zip(a, b))
        x1, y1, z1 = (max(p, q) for p, q in zip(a, b))
        n = len(self.verts)
        self.verts += [[round(v, 4) for v in p] for p in
                       [(x0, y0, z0), (x1, y0, z0), (x1, y1, z0), (x0, y1, z0), (x0, y0, z1), (x1, y0, z1), (x1, y1, z1), (x0, y1, z1)]]
        m = {"material": list(self.mats).index(mat)}
        for loop, normal in [((0, 3, 2, 1), (0, 0, -1)), ((4, 5, 6, 7), (0, 0, 1)), ((0, 1, 5, 4), (0, -1, 0)),
                             ((2, 3, 7, 6), (0, 1, 0)), ((1, 2, 6, 5), (1, 0, 0)), ((3, 0, 4, 7), (-1, 0, 0))]:
            self.faces.append({"outer": [n + k for k in loop], "normal": list(normal), "front": m, "back": m})
        for p, q in [(0, 1), (1, 2), (2, 3), (3, 0), (4, 5), (5, 6), (6, 7), (7, 4), (0, 4), (1, 5), (2, 6), (3, 7)]:
            self.edges.append({"v": [n + p, n + q]})

    # a box by the middle of its floor, its size, and where its floor is
    def at(self, mat, x, y, z, w, d, h):
        self.box(mat, (x - w / 2, y - d / 2, z), (x + w / 2, y + d / 2, z + h))

    # boards side by side along x, their woods in turn (fixed: the same floor each time)
    def planks(self, woods, x0, x1, y0, y1, z0, z1, width):
        k, x = 0, x0
        while x < x1 - 1e-6:
            self.box(woods[(k * 7 + k * k // 3) % len(woods)], (x, y0, z0), (min(x + width, x1), y1, z1))
            x, k = x + width, k + 1

    def light(self, kind, name, pos, target, color, intensity, rng, cone=60, soft=0.6):
        self.objects.append({"kind": kind, "name": name, "pos": pos, "target": target, "color": color, "intensity": intensity,
                             "range": rng, "coneAngle": cone, "softness": soft})

    def spawn(self, x, y, z, tx, ty):
        self.objects.append({"kind": "spawn", "name": "Spawn Point", "pos": [x, y, z], "target": [tx, ty, z]})

    def write(self, folder, world, style, camera):
        os.makedirs(folder, exist_ok=True)
        names = list(self.mats)
        paths = ["materials/%02d-%s.materia" % (i, n) for i, n in enumerate(names)]
        body = {"format": "Forma", "version": 3, "units": "meter", "up": "Z", "nextCurve": 0, "vertices": self.verts, "edges": self.edges,
                "faces": self.faces, "paint": [], "components": [], "instances": []}
        scene = {"format": "Scena", "version": 1, "body": "body.forma", "guides": [], "materials": paths, "objects": self.objects,
                 "view": {"camera": {**camera, "fov": 50, "perspective": True},
                          "style": {"ground": False, "edges": False, "profiles": False, "faceStyle": 3, "antialiasing": True, **style}}}
        def entry(z, name, data):   # (no clock in it: the same file each time)
            i = zipfile.ZipInfo(name, (2026, 1, 1, 0, 0, 0))
            i.compress_type = zipfile.ZIP_DEFLATED
            z.writestr(i, data)
        with zipfile.ZipFile(os.path.join(folder, "world.scena"), "w") as z:
            entry(z, "scene.json", json.dumps(scene))
            entry(z, "body.forma", json.dumps(body, separators=(",", ":")))
            for p, n in zip(paths, names):
                b = io.BytesIO()
                with zipfile.ZipFile(b, "w") as m: entry(m, "material.json", json.dumps(self.mats[n]))
                entry(z, p, b.getvalue())
        with open(os.path.join(folder, "world.json"), "w") as f:
            f.write(json.dumps({**world, "level": "world.scena"}, indent=2) + "\n")
        print("%s: %d boxes, %d lights" % (folder, len(self.faces) // 6, sum(o["kind"] != "spawn" for o in self.objects)))

# ---------------------------------------------------------------- the Classroom
def classroom(folder):
    r = Room()
    W, D, H, T = 10.0, 8.4, 3.2, 0.25            # inside: across, front to back, high; the walls' thickness
    x0, x1, y0, y1 = -W / 2, W / 2, -D / 2, D / 2   # (the board is on the wall at y1)
    for n, c in [("Oak", (0.60, 0.42, 0.25)), ("Oak Pale", (0.66, 0.47, 0.29)), ("Oak Dark", (0.53, 0.36, 0.21))]: r.material(n, c, 0.55)
    r.material("Wall", (0.90, 0.87, 0.78), 0.95)
    r.material("Wainscot", (0.42, 0.55, 0.50), 0.7)
    r.material("Ceiling", (0.94, 0.94, 0.92), 0.95)
    r.material("Trim", (0.95, 0.95, 0.93), 0.6)
    r.material("Blackboard", (0.055, 0.135, 0.10), 0.95)
    r.material("Board Frame", (0.45, 0.29, 0.16), 0.5)
    r.material("Desk Top", (0.78, 0.60, 0.38), 0.45)
    r.material("Steel", (0.32, 0.35, 0.38), 0.4, 0.8)
    r.material("Chair", (0.16, 0.36, 0.58), 0.5)
    r.material("Lamp", (1.0, 0.98, 0.92), 0.6, 0, 2.2)
    r.material("Cork", (0.62, 0.44, 0.27), 0.95)
    r.material("Paper", (0.96, 0.95, 0.90), 0.95)
    r.material("Black", (0.05, 0.05, 0.05), 0.6)
    for n, c in [("Book Red", (0.62, 0.15, 0.13)), ("Book Green", (0.18, 0.42, 0.24)), ("Book Yellow", (0.82, 0.62, 0.18)), ("Book Blue", (0.16, 0.28, 0.52))]:
        r.material(n, c, 0.7)
    r.material("Lawn", (0.30, 0.45, 0.20), 1)
    r.planks(["Oak", "Oak Pale", "Oak Dark"], x0, x1, y0, y1, -0.1, 0, 0.2)
    r.box("Ceiling", (x0 - T, y0 - T, H), (x1 + T, y1 + T, H + 0.2))
    r.box("Lawn", (x0 - 40, y0 - 40, -0.6), (x1 + 40, y1 + 40, -0.4))
    r.box("Wall", (x0 - T, y1, -0.1), (x1 + T, y1 + T, H))
    r.box("Wall", (x0 - T, y0 - T, -0.1), (x1 + T, y0, H))
    # the right wall, a door in it
    dy0, dy1, dh = 2.2, 3.2, 2.1
    r.box("Wall", (x1, y0, -0.1), (x1 + T, dy0, H))
    r.box("Wall", (x1, dy1, -0.1), (x1 + T, y1, H))
    r.box("Wall", (x1, dy0, dh), (x1 + T, dy1, H))
    r.box("Board Frame", (x1 + 0.05, dy0, 0), (x1 + 0.1, dy1, dh))
    r.box("Steel", (x1 + 0.0, dy0 + 0.08, 1.0), (x1 + 0.05, dy0 + 0.2, 1.03))
    for a, b in [((dy0 - 0.08), dy0), (dy1, dy1 + 0.08)]: r.box("Trim", (x1 - 0.02, a, 0), (x1, b, dh + 0.08))
    r.box("Trim", (x1 - 0.02, dy0, dh), (x1, dy1, dh + 0.08))
    # the left wall: four windows, a sill under them
    sill, top, wins, w = 0.95, 2.75, [-2.85, -0.95, 0.95, 2.85], 1.5
    r.box("Wall", (x0 - T, y0, -0.1), (x0, y1, sill))
    r.box("Wall", (x0 - T, y0, top), (x0, y1, H))
    ys = [y0] + [e for c in wins for e in (c - w / 2, c + w / 2)] + [y1]
    for a, b in zip(ys[0::2], ys[1::2]): r.box("Wall", (x0 - T, a, sill), (x0, b, top))
    r.box("Trim", (x0, y0, sill - 0.04), (x0 + 0.16, y1, sill))
    for c in wins:
        for a in (c - w / 2, c - 0.025, c + w / 2 - 0.05): r.box("Trim", (x0 - 0.16, a, sill), (x0 - 0.1, a + 0.05, top))
        for z in (sill, 2.15, top - 0.05): r.box("Trim", (x0 - 0.155, c - w / 2, z), (x0 - 0.105, c + w / 2, z + 0.05))
        for k in range(9): r.box("Trim", (x0 + 0.02, c - 0.5 + k * 0.11, 0.15), (x0 + 0.11, c - 0.43 + k * 0.11, 0.75))   # (a radiator)
    # wainscot and skirting
    for a, b in [((x0, y0, 0.0), (x1, y0 + 0.02, 1.0)), ((x1 - 0.02, y0, 0.0), (x1, dy0 - 0.08, 1.0)), ((x1 - 0.02, dy1 + 0.08, 0.0), (x1, y1, 1.0)),
                 ((x0, y1 - 0.02, 0.0), (x1, y1, 0.78))]: r.box("Wainscot", a, b)
    # the blackboard: 6 m by 1.35, framed, a tray with chalks under it
    bw, b0, b1, f = 3.0, 0.88, 2.23, 0.06
    r.box("Blackboard", (-bw, y1 - 0.03, b0), (bw, y1, b1))
    for a, b in [((-bw - f, b0 - f), (bw + f, b0)), ((-bw - f, b1), (bw + f, b1 + f)), ((-bw - f, b0), (-bw, b1)), ((bw, b0), (bw + f, b1))]:
        r.box("Board Frame", (a[0], y1 - 0.05, a[1]), (b[0], y1, b[1]))
    r.box("Board Frame", (-1.6, y1 - 0.17, b0 - f - 0.02), (1.6, y1 - 0.05, b0 - f))
    r.box("Board Frame", (-1.6, y1 - 0.17, b0 - f), (1.6, y1 - 0.16, b0 - f + 0.015))
    r.box("Black", (1.2, y1 - 0.14, b0 - f), (1.36, y1 - 0.08, b0 - f + 0.05))   # (a duster)
    # a clock over it, a cork board and shelves at the back
    r.box("Black", (-0.19, y1 - 0.04, 2.55), (0.19, y1, 2.93))
    r.box("Paper", (-0.17, y1 - 0.045, 2.57), (0.17, y1 - 0.02, 2.91))
    r.box("Black", (-0.008, y1 - 0.05, 2.735), (0.008, y1 - 0.045, 2.88))
    r.box("Black", (0, y1 - 0.05, 2.732), (0.1, y1 - 0.045, 2.748))
    r.box("Cork", (0.6, y0, 1.2), (3.6, y0 + 0.03, 2.4))
    for k, (x, z, c) in enumerate([(0.8, 1.7, "Paper"), (1.35, 1.35, "Book Yellow"), (1.9, 1.75, "Paper"), (2.5, 1.4, "Paper"), (3.0, 1.8, "Book Blue")]):
        r.box(c, (x, y0 + 0.03, z), (x + 0.42, y0 + 0.034, z + 0.5 - 0.06 * (k % 2)))
    sx0, sx1, sd = -4.2, -0.6, 0.34
    for z in (0, 0.42, 0.84, 1.26, 1.68): r.box("Board Frame", (sx0, y0 + 0.02, z), (sx1, y0 + sd, z + 0.03))
    for x in (sx0, (sx0 + sx1) / 2, sx1 - 0.03): r.box("Board Frame", (x, y0 + 0.02, 0), (x + 0.03, y0 + sd, 1.71))
    books, n = ["Book Red", "Book Blue", "Book Green", "Book Yellow", "Paper"], 0
    for s in range(4):
        x = sx0 + 0.06
        while x < sx1 - 0.15:
            n += 1
            t, h = 0.03 + 0.008 * (n * 5 % 4), 0.24 + 0.02 * (n * 7 % 5)
            if n % 13 not in (0, 1, 2) and abs(x + t / 2 - (sx0 + sx1) / 2) > 0.08: r.box(books[(n * n + s) % 5], (x, y0 + 0.06, 0.03 + 0.42 * s), (x + t, y0 + 0.28, 0.03 + 0.42 * s + h))
            x += t + 0.004
    # the desks: four across, three deep, each with its chair, facing the board
    def desk(x, y, w=1.2, d=0.55, h=0.74):
        r.at("Desk Top", x, y, h - 0.03, w, d, 0.03)
        for sx in (-1, 1):
            r.at("Steel", x + sx * (w / 2 - 0.06), y, 0, 0.04, d - 0.1, 0.03)
            r.at("Steel", x + sx * (w / 2 - 0.06), y, 0.03, 0.04, 0.05, h - 0.06)
    def chair(x, y, back):   # (back: which way its back is, along y)
        r.at("Chair", x, y, 0.43, 0.42, 0.42, 0.03)
        r.at("Chair", x, y + back * 0.21, 0.62, 0.42, 0.03, 0.28)
        for sx in (-1, 1):
            r.at("Steel", x + sx * 0.18, y + back * 0.19, 0, 0.025, 0.025, 0.85)
            r.at("Steel", x + sx * 0.18, y - back * 0.17, 0, 0.025, 0.025, 0.43)
    for j in range(3):
        for i in range(4):
            x, y = -3.0 + i * 1.95, 0.55 - j * 1.4
            desk(x, y), chair(x, y - 0.48, -1)
    desk(-3.6, 2.9, 1.5, 0.7, 0.76), chair(-3.6, 3.5, 1)   # (the teacher's, to one side: the board is clear)
    r.box("Book Green", (-4.1, 2.75, 0.76), (-3.88, 3.05, 0.79)), r.box("Book Red", (-4.09, 2.77, 0.79), (-3.89, 3.03, 0.815))
    # the lamps
    for x in (-2.4, 2.4):
        for y in (-2.2, 1.2):
            r.box("Lamp", (x - 0.75, y - 0.15, H - 0.06), (x + 0.75, y + 0.15, H))
            r.light("point", "Lamp", [x, y, H - 1.1], [x, y, 0], [1, 0.95, 0.86], 1.7, 9)
    r.light("spot", "Board Lamp", [0, y1 - 1.9, H - 0.1], [0, y1, 1.5], [1, 0.97, 0.9], 3, 6, 110, 0.9)
    for k in range(5): r.spawn(-1.6 + k * 0.8, 1.75 + 0.3 * (k % 2), 0, -1.6 + k * 0.8, y1)
    r.write(folder, {"name": "The Classroom", "author": "Dev1lroot",
                     "description": "A blackboard to paint on, before a class. The chalks on its tray are Paint Brushes: pick one up and draw on the board.",
                     "pens": [{"position": [round(-1.0 + 0.4 * k, 2), round(y1 - 0.11, 3), round(b0 - f + 0.0075, 4)], "turn": 90} for k in range(5)],
                     "rules": {"pens": True, "note": "The blackboard is for the class: everyone needs a Paint Brush."}},
            {"sky": True, "sun": True, "shadows": True, "sunAltitude": 38, "sunAzimuth": 262, "sunIntensity": 1, "ambientOcclusion": True},
            {"eye": [3.5, -3.5, 2.2], "target": [0, 3, 1.4]})

# ---------------------------------------------------------------- the Theater
def theater(folder):
    r = Room()
    W, H, T, y0, y1 = 18.0, 8.6, 0.3, -11.0, 9.0   # (the screen is at y1)
    x0, x1 = -W / 2, W / 2
    r.material("Carpet", (0.20, 0.035, 0.05), 1)
    r.material("Carpet Dark", (0.10, 0.022, 0.032), 1)
    r.material("Walls", (0.115, 0.085, 0.10), 0.95)
    r.material("Panel", (0.20, 0.10, 0.085), 0.8)
    r.material("Ceiling", (0.04, 0.038, 0.05), 1)
    r.material("Curtain", (0.42, 0.04, 0.06), 0.9)
    r.material("Curtain Dark", (0.30, 0.025, 0.045), 0.9)
    r.material("Stage", (0.34, 0.20, 0.11), 0.4)
    r.material("Stage Dark", (0.28, 0.16, 0.085), 0.4)
    r.material("Seat", (0.52, 0.05, 0.07), 0.85)
    r.material("Arm", (0.10, 0.06, 0.05), 0.5)
    r.material("Gold", (0.80, 0.58, 0.25), 0.35, 0.7)
    r.material("Backdrop", (0.012, 0.012, 0.015), 1)
    r.material("Glow", (1.0, 0.72, 0.40), 0.6, 0, 2.5)
    r.material("Step Light", (1.0, 0.60, 0.25), 0.6, 0, 1.6)
    r.box("Carpet Dark", (x0, y0, -0.2), (x1, y1, 0))
    r.box("Ceiling", (x0 - T, y0 - T, H), (x1 + T, y1 + T, H + 0.2))
    r.box("Backdrop", (x0 - T, y1, -0.2), (x1 + T, y1 + T, H))
    r.box("Walls", (x0 - T, y0 - T, -0.2), (x1 + T, y0, H))
    r.box("Walls", (x0 - T, y0, -0.2), (x0, y1, H))
    r.box("Walls", (x1, y0, -0.2), (x1 + T, y1, H))
    # the stage, a step up to it at each side, the curtains drawn back
    s0, sh = y1 - 3.0, 0.7
    k, x = 0, x0
    while x < x1 - 1e-6:
        r.box("Stage" if k * 5 % 3 else "Stage Dark", (x, s0, 0), (min(x + 0.3, x1), y1, sh))
        x, k = x + 0.3, k + 1
    r.box("Gold", (x0, s0 - 0.03, sh - 0.06), (x1, s0, sh))
    for sx in (-1, 1):
        for q, h in ((0.8, 0.23), (0.4, 0.47)): r.box("Stage", (sx * 6.4, s0 - q, 0), (sx * 7.8, s0 - q + 0.4, h))
        for i in range(14):   # (folds)
            x = sx * (4.45 + i * 0.32)
            r.box("Curtain" if i % 2 else "Curtain Dark", (x, y1 - 0.35 - 0.12 * (i % 2), sh), (x + sx * 0.32, y1 - 0.15, H - 0.9))
    for i in range(56):
        x = x0 + i * W / 56
        r.box("Curtain" if i % 2 else "Curtain Dark", (x, y1 - 0.55 - 0.1 * (i % 2), H - 1.35), (x + W / 56, y1 - 0.15, H))
    r.box("Gold", (x0, y1 - 0.68, H - 1.42), (x1, y1 - 0.5, H - 1.35))
    # the rows: each a step of 25 cm higher, an aisle up the middle, seats of 60 cm
    rows, deep, rise, front = 8, 1.25, 0.25, 1.6
    def seat(x, y, z):
        r.at("Seat", x, y, z + 0.30, 0.52, 0.50, 0.14)
        r.at("Seat", x, y - 0.27, z + 0.30, 0.52, 0.11, 0.72)
        for sx in (-1, 1): r.at("Arm", x + sx * 0.29, y, z, 0.05, 0.5, 0.60)
    for j in range(rows):
        b, z = front - j * deep, j * rise
        if z > 0: r.box("Carpet", (x0, y0 if j == rows - 1 else b - deep, z - rise), (x1, b, z))
        if j < rows - 1 and z > 0: pass
        for sx in (-1, 1):
            for i in range(11): seat(sx * (1.05 + 0.3 + i * 0.63), b - deep + 0.42, z)
            if z > 0: r.box("Step Light", (sx * 0.86, b, z - 0.09), (sx * 0.98, b + 0.012, z - 0.05))
    # (each step's floor goes on back under the rows behind it: solid all the way)
    for j in range(1, rows - 1): r.box("Carpet", (x0, y0, (j - 1) * rise), (x1, front - (j + 1) * deep, j * rise))
    # panels and lamps along the walls
    for sx in (-1, 1):
        for y in (-7.5, -4.0, -0.5, 3.0):
            base = max(0.0, math.ceil((front - y - 1.3) / deep) * rise)
            r.box("Panel", (sx * (W / 2 - 0.07), y - 1.3, base), (sx * W / 2, y + 1.3, 6.4))
            r.box("Gold", (sx * (W / 2 - 0.16), y - 0.09, 3.5), (sx * (W / 2 - 0.07), y + 0.09, 3.56))
            r.box("Glow", (sx * (W / 2 - 0.17), y - 0.08, 3.56), (sx * (W / 2 - 0.09), y + 0.08, 3.95))
        for y in (-5.5, 1.0): r.light("point", "Wall Lamp", [sx * (W / 2 - 1.8), y, 4.2], [0, y, 0], [1, 0.66, 0.38], 5, 12)
    r.light("spot", "Stage Lamp", [-3.5, 1.5, H - 0.4], [-2, y1 - 1.6, sh], [1, 0.9, 0.75], 2.5, 14, 45, 0.9)
    r.light("spot", "Stage Lamp", [3.5, 1.5, H - 0.4], [2, y1 - 1.6, sh], [1, 0.9, 0.75], 2.5, 14, 45, 0.9)
    for i in range(6): r.spawn(-2.5 + i, 3.2, 0, -2.5 + i, y1)
    r.write(folder, {"name": "The Theater", "author": "Dev1lroot",
                     "description": "A cinema for everyone here: its screen shows a site, a page open on another browser screen, or what runs on the host's own computer (localhost:8080, say).",
                     "screens": [{"position": [0, round(y1 - 0.14, 3), 3.95], "width": 8, "height": 4.5, "url": "https://www.youtube.com"}]},
            {"sky": False, "sun": False, "shadows": True, "skyColor": [0.05, 0.045, 0.06], "groundColor": [0.03, 0.02, 0.02], "ambientOcclusion": True},
            {"eye": [0, -9, 4.5], "target": [0, 9, 3]})

if __name__ == "__main__":
    if len(sys.argv) != 2: sys.exit("usage: tools/make_rooms.py assets/worlds")
    classroom(os.path.join(sys.argv[1], "classroom"))
    theater(os.path.join(sys.argv[1], "theater"))
