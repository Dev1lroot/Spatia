#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Spatia - makes two rooms, all of boxes, lights and spawn points (Forma's axes: Z up, metres):
#   the Classroom   a blackboard to paint on before a class, chalks (pens) on its tray
#   the Theater     a stage, rows of seats going up, an 8 m screen (a browser: a site, or the host's own stream)
#   Home            where each player starts: a room with a mirror, a closet (its doors open the avatars) and a way out
#                   (its door opens Host and Play), a garden behind it
#
#   tools/make_rooms.py assets/worlds
#
# writes classroom/, theater/ and home/ there, each with world.json and world.scena; spatia-pack makes them .world.
import json, math, os, sys, zipfile, io

class Room:
    def __init__(self):
        self.verts, self.faces, self.edges, self.mats, self.objects = [], [], [], {}, []
        self.components, self.instances = [], []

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

    # a part that moves (an entity): boxes (material, corner, corner, leaf), each leaf hinged at (x, y) and turned by its
    # way (1, -1) times the angles, one state each
    def swinging(self, name, boxes, hinges, angles, script, at=(0, 0, 0)):
        p = Room()
        p.mats = self.mats
        leaf = []
        for mat, a, b, k in boxes:
            p.box(mat, a, b)
            leaf += [k] * 8
        states = []
        for deg in angles:
            pos = []
            for (x, y, z), k in zip(p.verts, leaf):
                hx, hy, way = hinges[k]
                t = math.radians(deg * way)
                pos += [round(hx + (x - hx) * math.cos(t) - (y - hy) * math.sin(t), 5), round(hy + (x - hx) * math.sin(t) + (y - hy) * math.cos(t), 5), z]
            states.append({"name": "%d" % deg, "vertices": list(range(len(p.verts))), "positions": pos})
        self.components.append({"name": name, "uid": "room-" + name.lower(), "nextCurve": 0, "vertices": p.verts, "edges": p.edges, "faces": p.faces, "states": states})
        self.instances.append({"component": len(self.components) - 1, "transform": [1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, *at, 1],
                               "entity": {"classname": "func_door", "targetname": name, "startState": "", "script": script}})

    # a box of its own that is something to the game (a func_mirror)
    def entity(self, name, classname, mat, a, b):
        p = Room()
        p.mats = self.mats
        p.box(mat, a, b)
        self.components.append({"name": name, "uid": "room-" + name.lower(), "nextCurve": 0, "vertices": p.verts, "edges": p.edges, "faces": p.faces})
        self.instances.append({"component": len(self.components) - 1, "transform": [1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1],
                               "entity": {"classname": classname, "targetname": name}})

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
                "faces": self.faces, "paint": [], "components": self.components, "instances": self.instances}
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
        if os.path.exists(os.path.join(folder, "preview.jpg")): world = {**world, "preview": "preview.jpg"}   # (taken in the game)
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

# ---------------------------------------------------------------- Home
SWING = """// Swings open when pressed, stays a while, and shuts again.
var there = self.states, back = there.slice().reverse(), busy = false;
on("use", function () {
    if (busy) return;
    busy = true;
    self.play(there, { duration: 0.16, easing: "linear" }, function () {
        after(4, function () { self.play(back, { duration: 0.16, easing: "linear" }, function () { busy = false; }); });
    });
});
"""

def home(folder):
    r = Room()
    x0, x1, y0, y1, H, T = -3.2, 3.2, -2.7, 2.7, 2.7, 0.22
    for n, c in [("Oak", (0.56, 0.38, 0.23)), ("Oak Pale", (0.61, 0.42, 0.26)), ("Oak Dark", (0.50, 0.33, 0.20))]: r.material(n, c, 0.5)
    r.material("Wall", (0.88, 0.85, 0.79), 0.95)
    r.material("Accent Wall", (0.36, 0.47, 0.50), 0.95)
    r.material("Ceiling", (0.94, 0.93, 0.91), 0.95)
    r.material("Trim", (0.95, 0.94, 0.91), 0.6)
    r.material("Walnut", (0.33, 0.20, 0.12), 0.45)
    r.material("Closet", (0.90, 0.88, 0.84), 0.5)
    r.material("Closet Inside", (0.52, 0.37, 0.24), 0.7)
    r.material("Door", (0.20, 0.34, 0.42), 0.5)
    r.material("Brass", (0.80, 0.60, 0.28), 0.3, 0.8)
    r.material("Glass", (0.86, 0.90, 0.92), 0.05, 1)
    r.material("Steel", (0.32, 0.35, 0.38), 0.4, 0.8)
    r.material("Rug", (0.66, 0.34, 0.25), 1)
    r.material("Rug Border", (0.86, 0.76, 0.60), 1)
    r.material("Linen", (0.90, 0.88, 0.84), 0.95)
    r.material("Blanket", (0.25, 0.38, 0.46), 0.95)
    r.material("Sofa", (0.78, 0.60, 0.34), 0.95)
    r.material("Pot", (0.70, 0.38, 0.25), 0.8)
    r.material("Leaf", (0.22, 0.44, 0.20), 0.8)
    r.material("Black", (0.05, 0.05, 0.05), 0.5)
    r.material("Screen Glow", (0.20, 0.42, 0.75), 0.4, 0, 1.2)
    r.material("Lamp", (1.0, 0.92, 0.78), 0.6, 0, 2.4)
    r.material("Lawn", (0.30, 0.45, 0.20), 1)
    r.material("Path", (0.60, 0.58, 0.54), 0.95)
    r.material("Fence", (0.80, 0.78, 0.73), 0.8)
    for n, c in [("Red", (0.62, 0.17, 0.15)), ("Green", (0.20, 0.42, 0.26)), ("Yellow", (0.84, 0.64, 0.20)), ("Blue", (0.17, 0.30, 0.54)), ("Paper", (0.94, 0.92, 0.86))]:
        r.material(n, c, 0.85)
    r.planks(["Oak", "Oak Pale", "Oak Dark"], x0, x1, y0, y1, -0.1, 0, 0.16)
    r.box("Ceiling", (x0 - T, y0 - T, H), (x1 + T, y1 + T, H + 0.2))
    # outside: the garden, a path from the door, a fence
    r.box("Lawn", (-30, -30, -0.35), (30, 30, -0.12))
    dx0, dx1, dh = -1.75, -0.8, 2.08
    r.box("Path", (dx0 - 0.3, y1 + T, -0.12), (dx1 + 0.3, 12, -0.02))
    for k in range(25):
        for y in (12.0, -9.0): r.box("Fence", (-12 + k, y, -0.12), (-11.88 + k, y + 0.06, 0.95))
        for x in (-12.0, 12.0): r.box("Fence", (x, -9 + k * 0.875, -0.12), (x + 0.06, -8.88 + k * 0.875, 0.95))
    for z in (0.3, 0.75):
        for y in (12.0, -9.0): r.box("Fence", (-12, y - 0.03, z), (12.06, y, z + 0.09))
        for x in (-12.0, 12.0): r.box("Fence", (x - 0.03, -9, z), (x, 12.06, z + 0.09))
    # the walls: west (closet and mirror), south, north with the door, east with a wide window
    r.box("Accent Wall", (x0 - T, y0 - T, -0.1), (x0, y1 + T, H))
    r.box("Wall", (x0, y0 - T, -0.1), (x1 + T, y0, H))
    r.box("Wall", (x0, y1, -0.1), (dx0, y1 + T, H))
    r.box("Wall", (dx1, y1, -0.1), (x1 + T, y1 + T, H))
    r.box("Wall", (dx0, y1, dh), (dx1, y1 + T, H))
    r.box("Path", (dx0, y1, -0.1), (dx1, y1 + T, 0))
    wy0, wy1, sill, top = -1.5, 1.7, 0.85, 2.35
    r.box("Wall", (x1, y0, -0.1), (x1 + T, wy0, H))
    r.box("Wall", (x1, wy1, -0.1), (x1 + T, y1, H))
    r.box("Wall", (x1, wy0, -0.1), (x1 + T, wy1, sill))
    r.box("Wall", (x1, wy0, top), (x1 + T, wy1, H))
    r.box("Trim", (x1 - 0.12, wy0 - 0.05, sill - 0.04), (x1 + 0.1, wy1 + 0.05, sill))
    for y in (wy0, (wy0 + wy1) / 2 - 0.03, wy1 - 0.06): r.box("Trim", (x1 + 0.08, y, sill), (x1 + 0.14, y + 0.06, top))
    for z in (sill, top - 0.06): r.box("Trim", (x1 + 0.081, wy0, z), (x1 + 0.139, wy1, z + 0.06))
    for y, k in ((wy0 - 0.42, 0), (wy1 + 0.02, 1)):   # (curtains, in folds)
        for i in range(5): r.box("Linen" if i % 2 else "Paper", (x1 - 0.12 - 0.03 * (i % 2), y + i * 0.08, 0.05), (x1 - 0.05, y + i * 0.08 + 0.08, top + 0.14))
    r.box("Brass", (x1 - 0.1, wy0 - 0.5, top + 0.14), (x1 - 0.07, wy1 + 0.5, top + 0.17))
    # skirting
    for a, b in [((x0, y0), (x1, y0 + 0.02)), ((x1 - 0.02, y0), (x1, y1)), ((x0, y1 - 0.02), (dx0 - 0.08, y1)), ((dx1 + 0.08, y1 - 0.02), (x1, y1)), ((x0, y0), (x0 + 0.02, y1))]:
        r.box("Trim", (*a, 0), (*b, 0.1))
    # the door out: its frame, and the leaf (an entity: pressed, it swings out and opens Host and Play)
    for a, b in [(dx0 - 0.08, dx0), (dx1, dx1 + 0.08)]: r.box("Trim", (a, y1 - 0.025, 0), (b, y1, dh + 0.08))
    r.box("Trim", (dx0, y1 - 0.025, dh), (dx1, y1, dh + 0.08))
    dy, t = y1 + 0.06, 0.045
    leaf = [("Door", (dx0 + 0.005, dy, 0.01), (dx1 - 0.005, dy + t, dh - 0.005), 0)]
    for z0, z1 in ((0.2, 0.95), (1.12, 1.9)): leaf.append(("Walnut", (dx0 + 0.14, dy - 0.012, z0), (dx1 - 0.14, dy + t + 0.012, z1), 0))
    leaf += [("Brass", (dx1 - 0.10, dy - 0.05, 1.0), (dx1 - 0.06, dy, 1.04), 0), ("Brass", (dx1 - 0.19, dy - 0.065, 1.0), (dx1 - 0.06, dy - 0.045, 1.03), 0)]
    r.swinging("Door", leaf, [(dx0 + 0.005, dy + t, 1)], [0, 22, 44, 66, 88], SWING)
    r.box("Rug Border", (dx0 + 0.1, y1 - 0.62, 0), (dx1 - 0.1, y1 - 0.12, 0.015))   # (a mat)
    # the closet: clothes in it, two doors (an entity: pressed, they open, and the avatars)
    cy0, cy1, cd, ch = 0.1, 2.1, 0.62, 2.25
    cx = x0 + cd
    for a, b in [((x0, cy0, 0), (cx, cy0 + 0.03, ch)), ((x0, cy1 - 0.03, 0), (cx, cy1, ch)), ((x0, cy0, ch), (cx + 0.02, cy1, ch + 0.05)), ((x0, cy0, 0), (cx - 0.03, cy1, 0.08))]:
        r.box("Closet", a, b)
    r.box("Closet Inside", (x0, cy0 + 0.03, 0.08), (x0 + 0.02, cy1 - 0.03, ch))
    r.box("Closet Inside", (x0 + 0.02, cy0 + 0.03, 1.88), (cx - 0.08, cy1 - 0.03, 1.9))
    r.box("Steel", (x0 + 0.28, cy0 + 0.03, 1.76), (x0 + 0.305, cy1 - 0.03, 1.785))
    clothes = ["Blue", "Paper", "Red", "Sofa", "Green", "Blanket", "Yellow", "Linen", "Black", "Pot", "Blue", "Paper", "Green"]
    for k, c in enumerate(clothes):
        y = cy0 + 0.14 + k * 0.135
        r.box(c, (x0 + 0.08, y, 1.68 - (0.75 + 0.13 * (k * 5 % 4))), (x0 + 0.50, y + 0.06, 1.68))
        r.box("Steel", (x0 + 0.28, y + 0.025, 1.68), (x0 + 0.30, y + 0.035, 1.76))
    for k, c in enumerate(["Red", "Black", "Paper", "Blue"]):   # (shoes)
        for q in (0, 0.11): r.box(c, (x0 + 0.12, cy0 + 0.2 + k * 0.42 + q, 0.08), (x0 + 0.40, cy0 + 0.28 + k * 0.42 + q, 0.17))
    for k, c in enumerate(["Sofa", "Closet Inside", "Blanket"]): r.box("Pot" if k == 1 else c, (x0 + 0.06, cy0 + 0.15 + k * 0.6, 1.9), (x0 + 0.48, cy0 + 0.6 + k * 0.6, 2.12 - 0.03 * k))
    mid, g = (cy0 + cy1) / 2, 0.004
    doors = []
    for k, (a, b) in enumerate([(cy0 + g, mid - g), (mid + g, cy1 - g)]):
        doors.append(("Closet", (cx, a, 0.02), (cx + 0.025, b, ch - 0.01), k))
        doors.append(("Trim", (cx + 0.025, a + 0.09, 0.14), (cx + 0.033, b - 0.09, ch - 0.13), k))
        doors.append(("Brass", (cx + 0.025, (mid - 0.075) if k == 0 else (mid + 0.05), 0.95), (cx + 0.06, (mid - 0.05) if k == 0 else (mid + 0.075), 1.25), k))
    r.swinging("Closet", doors, [(cx, cy0 + g, -1), (cx, cy1 - g, 1)], [0, 26, 52, 78, 104], SWING)
    # the mirror's frame, on the wall beside the closet
    my, mw, mz0, mz1, f = -0.95, 1.15, 0.12, 2.12, 0.05
    for a, b in [((my - mw / 2 - f, mz0 - f), (my + mw / 2 + f, mz0)), ((my - mw / 2 - f, mz1), (my + mw / 2 + f, mz1 + f)),
                 ((my - mw / 2 - f, mz0), (my - mw / 2, mz1)), ((my + mw / 2, mz0), (my + mw / 2 + f, mz1))]:
        r.box("Brass", (x0, a[0], a[1]), (x0 + 0.045, b[0], b[1]))
    r.entity("Mirror", "func_mirror", "Glass", (x0, my - mw / 2, mz0), (x0 + 0.03, my + mw / 2, mz1))
    # the bed, in the south east corner, a table and a lamp by it
    bx0, by1 = 0.95, y0 + 1.5
    r.box("Walnut", (bx0, y0 + 0.05, 0.12), (x1 - 0.05, by1, 0.32))
    r.box("Walnut", (x1 - 0.1, y0 + 0.03, 0), (x1 - 0.04, by1 + 0.02, 0.95))
    for x in (bx0 + 0.05, x1 - 0.2):
        for y in (y0 + 0.1, by1 - 0.12): r.box("Walnut", (x, y, 0), (x + 0.07, y + 0.07, 0.12))
    r.box("Linen", (bx0 + 0.04, y0 + 0.08, 0.32), (x1 - 0.1, by1 - 0.03, 0.52))
    r.box("Blanket", (bx0 + 0.02, y0 + 0.06, 0.34), (x1 - 0.75, by1 - 0.01, 0.555))
    for y in (y0 + 0.17, y0 + 0.82): r.box("Paper", (x1 - 0.6, y, 0.52), (x1 - 0.18, y + 0.5, 0.63))
    r.at("Walnut", x1 - 0.32, by1 + 0.3, 0, 0.42, 0.4, 0.5)
    r.at("Brass", x1 - 0.32, by1 + 0.3, 0.5, 0.05, 0.05, 0.2)
    r.at("Lamp", x1 - 0.32, by1 + 0.3, 0.7, 0.2, 0.2, 0.2)
    # the desk under the window: a computer, a chair
    r.box("Oak Pale", (x1 - 0.72, -0.1, 0.71), (x1 - 0.14, 1.5, 0.745))
    for y in (-0.05, 1.41): r.box("Steel", (x1 - 0.68, y, 0), (x1 - 0.18, y + 0.04, 0.71))
    r.box("Black", (x1 - 0.34, 0.42, 0.88), (x1 - 0.31, 1.06, 1.25))
    r.box("Screen Glow", (x1 - 0.344, 0.44, 0.90), (x1 - 0.34, 1.04, 1.23))
    r.box("Black", (x1 - 0.31, 0.71, 0.745), (x1 - 0.28, 0.77, 1.0)), r.box("Black", (x1 - 0.4, 0.6, 0.745), (x1 - 0.2, 0.88, 0.757))
    r.box("Black", (x1 - 0.64, 0.5, 0.745), (x1 - 0.5, 0.92, 0.765))
    r.at("Sofa", x1 - 1.05, 0.72, 0.43, 0.44, 0.44, 0.05), r.at("Sofa", x1 - 1.27, 0.72, 0.6, 0.05, 0.42, 0.35)
    for sx in (-0.17, 0.17):
        for sy in (-0.17, 0.17): r.at("Walnut", x1 - 1.05 + sx, 0.72 + sy, 0, 0.035, 0.035, 0.43)
    # the south west corner: shelves with books, a plant
    sx0, sx1 = x0 + 0.05, x0 + 1.75
    for z in (0, 0.4, 0.8, 1.2, 1.6): r.box("Walnut", (sx0, y0 + 0.02, z), (sx1, y0 + 0.3, z + 0.025))
    for x in (sx0, sx1 - 0.025): r.box("Walnut", (x, y0 + 0.02, 0), (x + 0.025, y0 + 0.3, 1.625))
    n = 0
    for s in range(4):
        x = sx0 + 0.04
        while x < sx1 - 0.1:
            n += 1
            w, h = 0.028 + 0.008 * (n * 5 % 4), 0.22 + 0.02 * (n * 7 % 5)
            if n % 17 not in (0, 1, 2, 3, 4): r.box(["Red", "Blue", "Green", "Yellow", "Paper"][(n * n + s) % 5], (x, y0 + 0.05, 0.025 + 0.4 * s), (x + w, y0 + 0.25, 0.025 + 0.4 * s + h))
            x += w + 0.004
    def plant(x, y, z, k):
        r.at("Pot", x, y, z, 0.22 * k, 0.22 * k, 0.2 * k)
        for i in range(9):
            a = i * 2.4
            r.at("Leaf", x + math.cos(a) * 0.09 * k, y + math.sin(a) * 0.09 * k, z + (0.2 + 0.035 * i) * k, 0.12 * k, 0.12 * k, 0.09 * k)
    plant(sx0 + 0.3, y0 + 0.16, 1.625, 0.9), plant(x1 - 0.4, y1 - 0.4, 0, 1.9), plant(0.35, y0 + 0.35, 0, 1.6)
    # a rug, a low table on it, pictures on the walls, the lamp
    r.box("Rug Border", (-1.55, -1.25, 0), (0.85, 0.95, 0.012))
    r.box("Rug", (-1.43, -1.13, 0.012), (0.73, 0.83, 0.016))
    for (x, z, w, h, c) in [(0.3, 1.35, 0.62, 0.8, "Blue"), (1.15, 1.5, 0.5, 0.5, "Yellow"), (1.85, 1.35, 0.62, 0.8, "Green")]:
        r.box("Walnut", (x - 0.03, y1 - 0.03, z - 0.03), (x + w + 0.03, y1, z + h + 0.03))
        r.box("Paper", (x, y1 - 0.035, z), (x + w, y1 - 0.029, z + h))
        r.box(c, (x + 0.1, y1 - 0.038, z + 0.1), (x + w - 0.1, y1 - 0.034, z + h * 0.55))
    r.box("Brass", (-0.36, -0.16, H - 0.4), (-0.34, -0.14, H))
    r.at("Lamp", -0.35, -0.15, H - 0.62, 0.36, 0.36, 0.22)
    r.light("point", "Lamp", [-0.35, -0.15, H - 0.95], [-0.35, -0.15, 0], [1, 0.90, 0.74], 1.9, 8)
    r.light("point", "Bedside Lamp", [x1 - 0.62, by1 + 0.3, 1.15], [1, 0, 0], [1, 0.78, 0.5], 0.7, 3.5)
    r.spawn(1.0, -0.55, 0, x0, 0.75)
    r.write(folder, {"name": "Home", "author": "Dev1lroot",
                     "description": "Your own room. The closet has your avatars, the door leads out to the worlds. What you put in it stays.",
                     "menus": {"Closet": "avatars", "Door": "play"}},
            {"sky": True, "sun": True, "shadows": True, "sunAltitude": 34, "sunAzimuth": 105, "sunIntensity": 1, "ambientOcclusion": True},
            {"eye": [2.4, -2.2, 1.7], "target": [-2, 1, 1]})

if __name__ == "__main__":
    if len(sys.argv) != 2: sys.exit("usage: tools/make_rooms.py assets/worlds")
    classroom(os.path.join(sys.argv[1], "classroom"))
    theater(os.path.join(sys.argv[1], "theater"))
    home(os.path.join(sys.argv[1], "home"))
