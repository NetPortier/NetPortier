"""Animation de l'accueil : un portier laisse passer internet, ou non.

Sans aucun mot, pour servir dans toutes les langues. Voir rendre.sh.
    blender -b -P scene.py -- DOSSIER POLICE.ttf DEBUT FIN PAS
Tout est calculé image par image, sans clé d'animation ; l'image 288 est
identique à la première, la boucle ne se voit pas.
"""
import math
import random
import sys

import bpy
from mathutils import Vector

OUT, FONT, START, END, STEP = (sys.argv[sys.argv.index("--") + 1:] + [""] * 5)[:5]
FPS, TOTAL = 24, 12.0
T_TICKET, T_IN, T_OPEN, T_CLOSE = 2.0, 3.6, 3.9, 9.3
SPEED, GAP, EVERY = 2.6, 0.42, 0.3
BAR_X = 1.3  # position des barrières

bpy.ops.wm.read_factory_settings(use_empty=True)
scene = bpy.context.scene


def rgb(h):
    c = [int(h[i:i + 2], 16) / 255 for i in (0, 2, 4)]
    return tuple(x / 12.92 if x <= 0.04045 else ((x + 0.055) / 1.055) ** 2.4 for x in c) + (1,)


NIGHT, BLUE, SKY, AMBER, PAPER, RED = map(rgb, ("17305c", "345e9d", "8fb1e0", "ffb03b", "ffe08f", "e2574c"))


def mat(name, color, glow=0.0, rough=0.55):
    m = bpy.data.materials.new(name)
    m.use_nodes = True
    b = m.node_tree.nodes["Principled BSDF"]
    b.inputs["Base Color"].default_value = color
    b.inputs["Roughness"].default_value = rough
    b.inputs["Emission Color"].default_value = color
    b.inputs["Emission Strength"].default_value = glow
    return m


def glow(m, color, strength):
    b = m.node_tree.nodes["Principled BSDF"]
    b.inputs["Base Color"].default_value = color
    b.inputs["Emission Color"].default_value = color
    b.inputs["Emission Strength"].default_value = strength


def mix(a, b, k):
    return tuple(x + (y - x) * k for x, y in zip(a, b))


def finish(o, m, bevel=0.0):
    o.data.materials.append(m)
    if bevel:
        b = o.modifiers.new("b", "BEVEL")
        b.width, b.segments = bevel, 5
    if o.type == "MESH":
        for p in o.data.polygons:
            p.use_smooth = True
        if bevel:
            o.modifiers.new("n", "WEIGHTED_NORMAL")
    return o


def box(size, loc, m, bevel=0.06, parent=None):
    bpy.ops.mesh.primitive_cube_add(size=1, location=loc)
    o = bpy.context.object
    o.scale = size
    bpy.ops.object.transform_apply(location=False, rotation=False, scale=True)
    o.parent = parent
    return finish(o, m, bevel)


def ball(r, loc, m, parent=None):
    bpy.ops.mesh.primitive_uv_sphere_add(radius=r, location=loc, segments=32, ring_count=16)
    o = bpy.context.object
    o.parent = parent
    return finish(o, m)


def text(body, size, loc, rot, m, parent=None, depth=0.01):
    c = bpy.data.curves.new(body, "FONT")
    c.body, c.size, c.extrude = body, size, depth
    c.align_x = c.align_y = "CENTER"
    if FONT:
        c.font = bpy.data.fonts.load(FONT)
    o = bpy.data.objects.new(body, c)
    scene.collection.objects.link(o)
    o.location, o.rotation_euler, o.parent = loc, rot, parent
    c.materials.append(m)
    return o


def empty(loc):
    o = bpy.data.objects.new("e", None)
    scene.collection.objects.link(o)
    o.location = loc
    return o


white, dark, sky = mat("blanc", rgb("f3f6fb")), mat("noir", rgb("0e1c38"), rough=0.35), mat("ciel", SKY)
amber, paper, ink = mat("ambre", AMBER, 0.25), mat("papier", PAPER, 0.15), mat("encre", rgb("14264a"))
floor = mat("sol", NIGHT, 0.55, 0.9)
bpy.ops.mesh.primitive_plane_add(size=80)
finish(bpy.context.object, floor)

# -- Internet : un globe ------------------------------------------------------
globe = empty((-5.3, 0.35, 1.1))
ball(0.95, (0, 0, 0), mat("mer", BLUE, 0.3), globe)
for i in range(4):
    bpy.ops.mesh.primitive_torus_add(major_radius=0.965, minor_radius=0.022, major_segments=72, rotation=(math.pi / 2, 0, i * math.pi / 4))
    bpy.context.object.parent = globe
    finish(bpy.context.object, sky)
for z in (-0.5, 0, 0.5):
    bpy.ops.mesh.primitive_torus_add(major_radius=math.sqrt(0.965 ** 2 - z * z), minor_radius=0.022, major_segments=72, location=(0, 0, z))
    bpy.context.object.parent = globe
    finish(bpy.context.object, sky)

# -- La box, et le portier posé devant ------------------------------------------
box((1.0, 2.0, 0.42), (-2.7, 0.35, 0.21), white, 0.1)
for y in (-0.35, 0.35, 1.05):
    box((0.09, 0.09, 1.0), (-2.9, y, 0.85), white, 0.04)
for i in range(3):
    box((0.06, 0.16, 0.05), (-2.18, 0.05 + i * 0.3, 0.27), amber, 0.02)
portier = empty((-2.6, -2.35, 0))
box((1.75, 0.95, 0.5), (0, 0, 0.25), dark, 0.1, portier)
box((1.5, 0.7, 0.03), (0, 0, 0.505), mat("vitre", rgb("1f3f78"), 0.2, 0.25), 0.012, portier)
text("NetPortier", 0.3, (0, -0.06, 0.53), (0, 0, 0), white, portier)
led_m = mat("voyant", AMBER, 1)
ball(0.05, (0.62, 0.22, 0.53), led_m, portier)
box((0.07, 1.3, 0.05), (-2.6, -1.25, 0.03), dark, 0.02)  # câble vers la box

# -- Trois voies, de la box aux appareils ---------------------------------------
ROWS = (2.75, 0.0, -2.75)


def path(y):
    pts = []
    for i in range(41):  # virage doux, puis tout droit
        k = i / 40
        pts.append(Vector((-2.2 + 2.0 * k, 0.35 + (y - 0.35) * (3 * k * k - 2 * k ** 3), 0)))
    pts.append(Vector((4.0, y, 0)))
    return pts


PATHS = [path(y) for y in ROWS]


def along(pts, s):
    for a, b in zip(pts, pts[1:]):
        d = (b - a).length
        if s <= d:
            return a + (b - a) * (s / d)
        s -= d
    return pts[-1].copy()


LENGTH = [sum((b - a).length for a, b in zip(p, p[1:])) for p in PATHS]
STOP = [n - (4.0 - BAR_X) - 0.5 for n in LENGTH]  # arrêt devant la barrière
rail = mat("voie", BLUE, 0.12)
for p in PATHS + [[Vector((-5.2, 0.35, 0)), Vector((-3.1, 0.35, 0))]]:
    c = bpy.data.curves.new("voie", "CURVE")
    c.dimensions, c.bevel_depth, c.bevel_resolution = "3D", 0.13, 4
    s = c.splines.new("POLY")
    s.points.add(len(p) - 1)
    for q, v in zip(s.points, p):
        q.co = (*v, 1)
    o = bpy.data.objects.new("voie", c)
    scene.collection.objects.link(o)
    o.scale.z = 0.35
    c.materials.append(rail)

# -- Barrières --------------------------------------------------------------------
arms, lamps = [], []
red = mat("rouge", RED, 0.25)
for y in ROWS:
    box((0.26, 0.26, 0.95), (BAR_X, y + 0.62, 0.475), white, 0.05)
    lamp = mat("feu", RED, 1.5)
    ball(0.11, (BAR_X, y + 0.62, 1.05), lamp)
    lamps.append(lamp)
    pivot = empty((BAR_X - 0.24, y + 0.62, 0.55))
    for i in range(6):
        box((0.2, 0.235, 0.2), (0, -0.12 - i * 0.235, 0), white if i % 2 else red, 0.0, pivot)
    arms.append(pivot)

# -- Appareils ----------------------------------------------------------------------
TILT = (math.radians(-28), 0, math.radians(-16))


def device(y, w, h):
    e = empty((4.75, y, h / 2 + 0.12))
    e.rotation_euler = TILT
    box((w, 0.12, h), (0, 0, 0), white, 0.055, e)
    m = mat("ecran", NIGHT, 0.0, 0.3)
    box((w - 0.18, 0.02, h - 0.22), (0, -0.062, 0), m, 0.008, e)
    return e, m


FRONT = (math.pi / 2, 0, 0)
phone, phone_m = device(ROWS[0], 0.95, 1.75)
tablet, tablet_m = device(ROWS[1], 2.1, 1.55)
other, other_m = device(ROWS[2], 1.3, 1.3)
icon_phone, icon_tab, icon_other = (mat(n, NIGHT) for n in ("i1", "i2", "i3"))


def shape(points, loc, m, parent):
    me = bpy.data.meshes.new("forme")
    me.from_pydata([(x, 0, z) for x, z in points], [], [range(len(points))])
    o = bpy.data.objects.new("forme", me)
    scene.collection.objects.link(o)
    o.location, o.parent = loc, parent
    me.materials.append(m)


shape([(-0.27, 0.0), (-0.17, 0.1), (-0.06, -0.02), (0.2, 0.24), (0.29, 0.14), (-0.06, -0.22)], (0, -0.08, 0), icon_phone, phone)  # coche
shape([(-0.2, -0.27), (0.28, 0), (-0.2, 0.27)], (0, -0.08, 0), icon_tab, tablet)  # lecture
text("?", 0.95, (0, -0.075, -0.02), FRONT, icon_other, other)

# -- Temps restant : une couronne qui se vide sur la tablette -----------------
ring_m = mat("temps", NIGHT, 0.0)
RING = 40
ring = []
hub = empty((0, -0.08, 0))
hub.parent = tablet
for i in range(RING):
    a = math.pi / 2 - (i + 0.5) / RING * 2 * math.pi
    s = box((0.082, 0.012, 0.1), (0.5 * math.cos(a), 0, 0.5 * math.sin(a)), ring_m, 0.0, hub)
    s.rotation_euler = (0, math.pi / 2 - a, 0)
    ring.append(s)

# -- Ticket ---------------------------------------------------------------------------
ticket = empty((0, 0, 0))
box((1.25, 0.03, 0.8), (0, 0, 0), paper, 0.012, ticket)
random.seed(4)
for i in range(7):
    for j in range(7):
        corner = (i < 3 or i > 3) and (j < 3 or j > 3) and not (i > 3 and j < 3)
        ii, jj = i % 4, j % 4
        if (corner and not (ii == 1 and jj == 1)) or (not corner and random.random() < 0.5):
            box((0.07, 0.01, 0.07), (-0.5 + i * 0.072, -0.02, -0.22 + j * 0.072), ink, 0, ticket)
text("482", 0.27, (0.3, -0.022, 0.14), FRONT, ink, ticket, 0.002)
text("913", 0.27, (0.3, -0.022, -0.14), FRONT, ink, ticket, 0.002)

# -- Grains d'internet -------------------------------------------------------------------
flow_m = mat("flux", AMBER, 1.6)
grains = [ball(0.105, (0, 0, -5), flow_m) for _ in range(85)]


def smooth(k):
    k = max(0.0, min(1.0, k))
    return k * k * (3 - 2 * k)


def openness(t):
    return smooth((t - T_OPEN) / 0.45) * (1 - smooth((t - T_CLOSE) / 0.35))


def simulate(row):
    """Position des grains à chaque image, de la voie `row`."""
    frames, flying, dt = [], [], 1 / FPS / 4
    wait = 0.0
    for n in range(int(-8 * FPS * 4), int(TOTAL * FPS * 4) + 1):
        t = n * dt
        gate = row == 0 or (row == 1 and openness(t) > 0.55)
        ahead = 1e9
        for i, s in enumerate(flying):  # du plus avancé au plus récent
            goal = s + SPEED * dt
            if not gate and s <= STOP[row]:
                goal = min(goal, STOP[row])
            goal = min(goal, ahead - GAP)
            flying[i] = ahead = max(s, goal)
        flying = [s for s in flying if s < LENGTH[row]]
        wait -= dt
        waiting = sum(s <= STOP[row] for s in flying)
        if wait <= 1e-9 and (gate or waiting < 5) and (not flying or flying[-1] > GAP):
            flying.append(0.0)
            wait = EVERY
        if n >= 0 and n % 4 == 0:
            frames.append(list(flying))
    return frames


SIM = [simulate(r) for r in range(3)]
# La première voie coule sans arrêt : la rendre exactement périodique.
SIM[0] = [[(k * EVERY + f / FPS) % (math.ceil(LENGTH[0] / SPEED / EVERY) * EVERY) * SPEED
           for k in range(math.ceil(LENGTH[0] / SPEED / EVERY))] for f in range(int(TOTAL * FPS) + 1)]


def pose(f):
    t = f / FPS
    globe.rotation_euler = (0.25, 0, t / TOTAL * math.pi / 2)
    k = openness(t)
    for i, o in enumerate((1.0, k, 0.0)):
        arms[i].rotation_euler = (math.radians(-80) * o, 0, 0)
        glow(lamps[i], mix(RED, AMBER, o), 1.6)
    i = 0
    for r in range(3):
        for s in SIM[r][f]:
            if s >= LENGTH[r]:
                continue
            grains[i].location = along(PATHS[r], s) + Vector((0, 0, 0.17))
            i += 1
    for k in range(4):  # du globe à la box
        grains[i].location = (-4.9 + ((k * EVERY + t) % (4 * EVERY)) * 1.6, 0.35, 0.17)
        i += 1
    for g in grains[i:]:
        g.location = (0, 0, -5)
    lit = smooth((t - T_OPEN - 1.3) / 0.4) * (1 - smooth((t - T_CLOSE - 1.0) / 0.4))
    for m, icon, on in ((phone_m, icon_phone, 1.0), (tablet_m, icon_tab, lit), (other_m, icon_other, 0.0)):
        glow(m, mix(rgb("22406f"), PAPER, on), 0.1 + 0.6 * on)
        glow(icon, mix(SKY, NIGHT, on), 0.25 * (1 - on))
    left = 1 - (t - T_OPEN) / (T_CLOSE - T_OPEN)
    grow = smooth((t - T_OPEN) / 0.3) * (1 - smooth((t - T_CLOSE) / 0.3))
    hub.scale = (max(grow, 0.001),) * 3
    for j, s in enumerate(ring):
        s.hide_render = (j + 0.5) / RING < 1 - left or grow < 0.01
    # Du téléphone du parent au portique de la tablette
    k = smooth((t - T_TICKET) / (T_IN - T_TICKET))
    a, b = Vector((4.1, ROWS[0] - 0.4, 1.6)), Vector((BAR_X + 0.05, ROWS[1] + 0.4, 1.15))
    ticket.location = a.lerp(b, k) + Vector((0, -0.6 * math.sin(math.pi * k), 1.3 * math.sin(math.pi * k)))
    ticket.rotation_euler = (math.radians(-22), math.radians(8 * math.sin(2 * math.pi * k)), 0)
    size = smooth((t - T_TICKET + 0.35) / 0.35) * (1 - smooth((t - T_IN - 0.05) / 0.3))
    ticket.scale = (max(size, 0.001),) * 3
    pulse = 1 - smooth(abs(t - T_OPEN) / 0.5) + 1 - smooth(abs(t - T_CLOSE) / 0.5)
    glow(led_m, AMBER, 1 + 5 * max(0, pulse))


# -- Lumières, caméra, rendu ------------------------------------------------------------------
def light(loc, power, size, color=(1, 1, 1)):
    d = bpy.data.lights.new("l", "AREA")
    d.energy, d.size, d.color = power, size, color
    o = bpy.data.objects.new("l", d)
    o.location = loc
    o.rotation_euler = (-Vector(loc)).to_track_quat("-Z", "Y").to_euler()
    scene.collection.objects.link(o)


light((-5, -7, 9), 750, 5)
light((7, -4, 7), 300, 6, (1, 0.9, 0.75))
light((0, 8, 6), 260, 6, (0.7, 0.82, 1))
world = bpy.data.worlds.new("w")
world.use_nodes = True
world.node_tree.nodes["Background"].inputs[0].default_value = NIGHT
world.node_tree.nodes["Background"].inputs[1].default_value = 0.8
scene.world = world
cam = bpy.data.objects.new("c", bpy.data.cameras.new("c"))
scene.collection.objects.link(cam)
scene.camera = cam
target = Vector((-0.15, -0.1, 0.4))
cam.data.lens = 50
cam.location = (-4.2, -14.6, 13.4)
cam.rotation_euler = (target - cam.location).to_track_quat("-Z", "Y").to_euler()

r = scene.render
r.engine = "BLENDER_EEVEE"
scene.eevee.taa_render_samples = 32
r.resolution_x, r.resolution_y = 1280, 720
scene.view_settings.view_transform = "Standard"
r.image_settings.file_format = "PNG"
r.film_transparent = False

for f in range(int(START), int(END), int(STEP or 1)):
    pose(f)
    r.filepath = f"{OUT}/{f:04}.png"
    bpy.ops.render.render(write_still=True)
