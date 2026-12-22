# The flowers theme's roses, leaves and buds: modelled petal by petal and path traced in Blender (Cycles), then packed
# into one sheet the app draws from (src/ui/themeart.cpp has the same cell numbers).
#   blender -b --factory-startup -P assets/make-roses.py -- render <folder> [only names that start with] [size] [samples]
#   python assets/make-roses.py pack <folder>        -> assets/roses.png
import math, os, random, sys
args = sys.argv[sys.argv.index('--') + 1:] if '--' in sys.argv else sys.argv[1:]
mode, out = args[0], args[1]
CELL, FRAMES = 144, 6
ROSES = [('red', 58, 11), ('red', 30, 5), ('blush', 52, 23)]      # colour, camera height above the horizon, seed; one row each, bud -> full bloom
LEAVES = [(5, 3), (3, 8), (3, 15), (1, 21), (1, 34)]              # leaflets, seed; the last row

def smooth(a, b, x):
    x = min(1, max(0, (x - a) / (b - a))); return x * x * (3 - 2 * x)
def mix(a, b, t): return a + (b - a) * t

if mode == 'render':
    import bpy
    from mathutils import Vector
    only, size, spp = (args[2] if len(args) > 2 else ''), int(args[3]) if len(args) > 3 else CELL, int(args[4]) if len(args) > 4 else 160
    os.makedirs(out, exist_ok=True)

    def mesh(name, grid, uv, mat, thick=0.0):
        """grid[j][i] of points, uv the same shape: a smooth sheet"""
        h, w = len(grid), len(grid[0])
        me = bpy.data.meshes.new(name)
        me.from_pydata([p for row in grid for p in row], [], [(j * w + i, j * w + i + 1, (j + 1) * w + i + 1, (j + 1) * w + i) for j in range(h - 1) for i in range(w - 1)])
        for p in me.polygons: p.use_smooth = True
        lay = me.uv_layers.new(name='UV')
        for l in me.loops: lay.data[l.index].uv = uv[l.vertex_index // w][l.vertex_index % w]
        me.materials.append(mat)
        ob = bpy.data.objects.new(name, me); bpy.context.collection.objects.link(ob)
        if thick:
            m = ob.modifiers.new('t', 'SOLIDIFY'); m.thickness = thick; m.offset = 0
        return ob

    def material(name, ramp_v, ramp_edge, trans, rough=0.55, sheen=0.4, noise=0.12, vein=0.0):
        """colour runs along the petal (v) and is pushed toward ramp_edge at the rim; some light passes through"""
        m = bpy.data.materials.new(name); m.use_nodes = True
        n, l = m.node_tree.nodes, m.node_tree.links; n.clear()
        uv = n.new('ShaderNodeUVMap'); uv.uv_map = 'UV'
        sep = n.new('ShaderNodeSeparateXYZ'); l.new(uv.outputs[0], sep.inputs[0])
        r = n.new('ShaderNodeValToRGB'); l.new(sep.outputs[1], r.inputs[0])
        r.color_ramp.elements.remove(r.color_ramp.elements[1])
        for i, (p, c) in enumerate(ramp_v):
            e = r.color_ramp.elements[0] if i == 0 else r.color_ramp.elements.new(p); e.position = p; e.color = (*c, 1)
        ed = n.new('ShaderNodeMapRange'); ed.inputs[1].default_value = 0.86; ed.inputs[2].default_value = 1.0; l.new(sep.outputs[1], ed.inputs[0])
        mx = n.new('ShaderNodeMixRGB'); l.new(ed.outputs[0], mx.inputs[0]); l.new(r.outputs[0], mx.inputs[1]); mx.inputs[2].default_value = (*ramp_edge, 1)
        # fine streaks along the petal
        mp = n.new('ShaderNodeMapping'); mp.inputs[3].default_value = (26, 1.6, 1); l.new(uv.outputs[0], mp.inputs[0])
        ns = n.new('ShaderNodeTexNoise'); ns.inputs['Scale'].default_value = 1.0; ns.inputs['Detail'].default_value = 3; l.new(mp.outputs[0], ns.inputs['Vector'])
        hsv = n.new('ShaderNodeHueSaturation'); l.new(mx.outputs[0], hsv.inputs['Color'])
        mr = n.new('ShaderNodeMapRange'); l.new(ns.outputs[0], mr.inputs[0]); mr.inputs[1].default_value = 0.3; mr.inputs[2].default_value = 0.7; mr.inputs[3].default_value = 1 - noise; mr.inputs[4].default_value = 1 + noise
        l.new(mr.outputs[0], hsv.inputs['Value'])
        bs = n.new('ShaderNodeBsdfPrincipled'); l.new(hsv.outputs[0], bs.inputs['Base Color']); bs.inputs['Roughness'].default_value = rough
        bs.inputs['Sheen Weight'].default_value = sheen; bs.inputs['Sheen Roughness'].default_value = 0.4
        bs.inputs['Specular IOR Level'].default_value = 0.35
        bp = n.new('ShaderNodeBump'); bp.inputs['Strength'].default_value = 0.12; l.new(ns.outputs[0], bp.inputs['Height']); l.new(bp.outputs[0], bs.inputs['Normal'])
        tr = n.new('ShaderNodeBsdfTranslucent'); l.new(hsv.outputs[0], tr.inputs[0])
        ms = n.new('ShaderNodeMixShader'); ms.inputs[0].default_value = trans; l.new(bs.outputs[0], ms.inputs[1]); l.new(tr.outputs[0], ms.inputs[2])
        o = n.new('ShaderNodeOutputMaterial'); l.new(ms.outputs[0], o.inputs[0])
        return m

    def petal(i, count, bloom, rnd, mat):
        """petal i, 0 = the heart: a cup whose walls lean out further, and whose rim rolls back, the further out it is"""
        t = i / (count - 1)
        o = min(1, max(0, bloom * 1.55 - (1 - t) * 0.55))          # the outer petals open first
        L = mix(0.62, 1.12, t ** 0.7) * rnd.uniform(0.95, 1.05)
        W = mix(1.75, 0.98, t ** 0.6) * rnd.uniform(0.94, 1.06)    # half width as an angle round the axis: the heart wraps itself
        turn = i * 2.39996 + rnd.uniform(-0.18, 0.18)
        r0 = mix(0.015, 0.11, t)
        base = mix(0.32, mix(0.75, 1.42, o), t ** 0.75)            # lean from upright, radians: at the foot, half way, at the rim
        mid = mix(-0.20, mix(-0.10, 0.98, o), t ** 1.15)
        tip = mix(-0.10, mix(-0.32, 1.75, o), t ** 1.1) + rnd.uniform(-0.1, 0.12)
        ph, amp = rnd.uniform(0, 6.28), 0.045 * t * (0.3 + 0.7 * o) + 0.006
        point = rnd.uniform(0.02, 0.07) * t
        nu, nv = 30, 26
        grid, uvs = [], []
        prof = [(r0, 0.0)]
        for j in range(1, nv + 1):
            v = (j - 0.5) / nv
            a = mix(base, mid, smooth(0, 0.42, v)) if v < 0.5 else mix(mid, tip, smooth(0.5, 1.0, v))
            prof.append((prof[-1][0] + math.sin(a) * L / nv, prof[-1][1] + math.cos(a) * L / nv))
        def at(v):
            x = min(nv - 1e-4, max(0, v * nv)); k = int(x); f = x - k
            return mix(prof[k][0], prof[k + 1][0], f), mix(prof[k][1], prof[k + 1][1], f)
        for j in range(nv + 1):
            row, uvr = [], []
            for k in range(nu + 1):
                u = k / nu * 2 - 1
                v = j / nv * (1 - 0.30 * abs(u) ** 3.2 + point * (1 - abs(u)) ** 3)     # rounded top with a soft point
                r, z = at(min(1, v))
                half = W * (0.40 + 0.60 * math.sin(min(1, v * 1.25) * math.pi / 2))      # narrow foot, broad shoulders
                ang = turn + u * half
                wave = amp * smooth(0.45, 1, v) * (math.sin(u * 4.1 + ph) + 0.5 * math.sin(u * 8.3 + ph * 2))
                roll = smooth(0.55, 1, abs(u)) * smooth(0.3, 1, v) * 0.13 * t * o         # the sides roll back a little too
                r += 0.030 * u * (0.5 + t) + wave + roll                                 # one edge tucks under its neighbour
                z += wave * 0.8 - roll * 0.6
                row.append((r * math.cos(ang), r * math.sin(ang), z)); uvr.append((k / nu, j / nv))
            grid.append(row); uvs.append(uvr)
        return mesh('petal', grid, uvs, mat, 0.006)

    def tube(pts, rad, mat):
        cu = bpy.data.curves.new('stem', 'CURVE'); cu.dimensions = '3D'; cu.bevel_depth = 1; cu.bevel_resolution = 4; cu.resolution_u = 8
        sp = cu.splines.new('NURBS'); sp.points.add(len(pts) - 1); sp.use_endpoint_u = True; sp.order_u = 3
        for p, q, r in zip(sp.points, pts, rad if isinstance(rad, list) else [rad] * len(pts)): p.co = (*q, 1); p.radius = r
        cu.materials.append(mat); ob = bpy.data.objects.new('stem', cu); bpy.context.collection.objects.link(ob); return ob

    def rose(bloom, rnd, mat, green):
        count = 34
        for i in range(count): petal(i, count, bloom, rnd, mat)
        # calyx: five pointed sepals under the cup, folded back as it opens, on a round hip
        for s in range(5):
            a, grid, uvs = s * 2 * math.pi / 5 + 0.3, [], []
            lean = mix(0.35, 2.2, smooth(0.1, 0.9, bloom)); r, z = 0.10, -0.02
            for j in range(13):
                v = j / 12; w = 0.17 * math.sin(math.pi * min(1, 0.22 + v * 0.80)) ** 1.2 * (1 - v * 0.55)
                th = mix(1.25 if bloom > 0.3 else 0.8, lean, v)
                grid.append([((r + 0.02) * math.cos(a) - k * w * math.sin(a), (r + 0.02) * math.sin(a) + k * w * math.cos(a), z - 0.03 * (1 - abs(k)) * 0) for k in (-1, -.5, 0, .5, 1)])
                uvs.append([((k + 1) / 2, v) for k in (-1, -.5, 0, .5, 1)])
                r += math.sin(th) * 0.055; z += math.cos(th) * 0.055
            mesh('sepal', grid, uvs, green, 0.008)
        bpy.ops.mesh.primitive_uv_sphere_add(segments=24, ring_count=14, radius=0.135, location=(0, 0, -0.08)); h = bpy.context.object
        h.scale = (1, 1, 1.05); h.data.materials.append(green); bpy.ops.object.shade_smooth()

    def leaflet(origin, ang, length, rnd, mat, tilt):
        """a rose leaflet: oval, pointed, saw-toothed rim, folded along the midrib and arching down"""
        nu, nv = 24, 60
        grid, uvs = [], []
        wide, bend, fold, twist = length * rnd.uniform(0.33, 0.37), rnd.uniform(0.35, 0.65), rnd.uniform(0.22, 0.36), rnd.uniform(-0.25, 0.25)
        ca, sa = math.cos(ang), math.sin(ang)
        for j in range(nv + 1):
            v = j / nv
            half = wide * (math.sin(math.pi * v ** 0.80) ** 0.82) * (1 - 0.22 * v)
            tooth = (v * 15) % 1.0
            row, uvr = [], []
            for k in range(nu + 1):
                u = k / nu * 2 - 1
                e = abs(u)
                w = half * (1 + (0.10 * tooth - 0.04) * smooth(0.75, 1, e) * smooth(0.05, 0.2, v) * smooth(1.0, 0.9, v))
                x, y = v * length + e * half * 0.16, u * w
                vein = math.sin((v * 8.5 - e * 1.5) * 2 * math.pi)                       # the quilting between the side veins
                z = fold * abs(y) - bend * length * v * v * 0.45 + 0.010 * length * vein * smooth(0.05, 0.4, e) * smooth(1, 0.8, e) + twist * y * v + tilt * x
                row.append((origin[0] + ca * x - sa * y, origin[1] + sa * x + ca * y, origin[2] + z)); uvr.append((u * 0.5 + 0.5, v))
            grid.append(row); uvs.append(uvr)
        mesh('leaf', grid, uvs, mat, 0.004)

    def leaf_material():
        m = material('leaf', [(0.0, (0.070, 0.165, 0.036)), (0.5, (0.062, 0.175, 0.040)), (1.0, (0.110, 0.215, 0.050))], (0.16, 0.20, 0.06), 0.24, 0.50, 0.04, 0.16)
        n, l = m.node_tree.nodes, m.node_tree.links                                      # a pale midrib and side veins
        hsv = next(x for x in n if x.type == 'HUE_SAT'); uv = next(x for x in n if x.type == 'UVMAP'); sep = next(x for x in n if x.type == 'SEPXYZ')
        def op(kind, a, b=None, c=None):
            x = n.new('ShaderNodeMath'); x.operation = kind
            for i, v in enumerate((a, b, c)):
                if v is None: continue
                if isinstance(v, (int, float)): x.inputs[i].default_value = v
                else: l.new(v, x.inputs[i])
            return x.outputs[0]
        e = op('ABSOLUTE', op('SUBTRACT', sep.outputs[0], 0.5))                           # 0 at the midrib, .5 at the rim
        rib = op('SUBTRACT', 1, op('MULTIPLY', e, 26)); rib = op('MAXIMUM', rib, 0)
        side = op('ABSOLUTE', op('SUBTRACT', op('FRACT', op('SUBTRACT', op('MULTIPLY', sep.outputs[1], 8.5), op('MULTIPLY', e, 3.0))), 0.5))
        side = op('MAXIMUM', op('MULTIPLY', op('SUBTRACT', 0.07, side), 9), 0)
        k = op('MINIMUM', op('ADD', op('MULTIPLY', rib, 0.7), side), 0.8)
        mx = n.new('ShaderNodeMixRGB'); l.new(k, mx.inputs[0]); mx.inputs[2].default_value = (0.34, 0.48, 0.16, 1)
        outs = [x.to_socket for x in hsv.outputs[0].links]
        l.new(hsv.outputs[0], mx.inputs[1])
        for s in outs: l.new(mx.outputs[0], s)
        return m

    def scene():
        bpy.ops.wm.read_factory_settings(use_empty=True)
        s = bpy.context.scene; s.render.engine = 'CYCLES'; s.cycles.samples = spp; s.cycles.use_denoising = True; s.cycles.device = 'CPU'
        s.cycles.max_bounces = 8; s.cycles.transmission_bounces = 6; s.cycles.transparent_max_bounces = 8
        s.render.film_transparent = True; s.render.resolution_x = s.render.resolution_y = size; s.render.image_settings.color_mode = 'RGBA'
        s.view_settings.view_transform = 'Standard'; s.view_settings.look = 'None'
        w = bpy.data.worlds.new('w'); s.world = w; w.use_nodes = True; w.node_tree.nodes['Background'].inputs[0].default_value = (0.55, 0.62, 0.75, 1); w.node_tree.nodes['Background'].inputs[1].default_value = 0.16
        return s
    def light(loc, power, sz, col, aim=(0, 0, 0.4)):
        d = bpy.data.lights.new('l', 'AREA'); d.energy = power; d.size = sz; d.color = col
        o = bpy.data.objects.new('l', d); o.location = loc; o.rotation_euler = (Vector(aim) - Vector(loc)).to_track_quat('-Z', 'Y').to_euler(); bpy.context.collection.objects.link(o)
    def camera(loc, aim, scale):
        d = bpy.data.cameras.new('c'); d.type = 'ORTHO'; d.ortho_scale = scale
        o = bpy.data.objects.new('c', d); o.location = loc; o.rotation_euler = (Vector(aim) - Vector(loc)).to_track_quat('-Z', 'Y').to_euler()
        bpy.context.collection.objects.link(o); bpy.context.scene.camera = o

    COL = {'red':   ([(0.0, (0.10, 0.002, 0.008)), (0.45, (0.27, 0.003, 0.016)), (0.8, (0.50, 0.007, 0.034)), (1.0, (0.62, 0.012, 0.052))], (0.80, 0.035, 0.110)),
           'blush': ([(0.0, (0.62, 0.36, 0.13)), (0.4, (0.84, 0.50, 0.33)), (0.8, (0.92, 0.71, 0.56)), (1.0, (0.94, 0.78, 0.64))], (0.92, 0.52, 0.44))}
    for row, (col, elev, seed) in enumerate(ROSES):
        for f in range(FRAMES):
            name = f'rose{row}_{f}'
            if not name.startswith(only): continue
            s = scene()
            bloom = f / 7                                             # past 5/7 it is fully open
            petalm = material('petal', *COL[col], 0.30, 0.62, 0.10)
            rose(bloom, random.Random(seed), petalm, material('green', [(0.0, (0.09, 0.19, 0.05)), (1.0, (0.12, 0.22, 0.06))], (0.16, 0.19, 0.06), 0.1, 0.45, 0.1))
            e = math.radians(elev); aim = (0, 0, mix(0.42, 0.36, bloom))
            camera((0, -8 * math.cos(e), aim[2] + 8 * math.sin(e)), aim, 2.62)
            light((-3.4, -1.6, 4.6), 430, 1.2, (1.0, 0.95, 0.88)); light((3.6, -3.0, 1.2), 28, 3.0, (0.95, 0.88, 1.0)); light((2.2, 4.0, 2.6), 300, 1.4, (1.0, 0.88, 0.84))
            s.render.filepath = os.path.join(out, name + '.png'); bpy.ops.render.render(write_still=True)
    for i, (n, seed) in enumerate(LEAVES):
        name = f'leaf{i}'
        if not name.startswith(only): continue
        s = scene(); rnd = random.Random(seed); lm = leaf_material()
        sm = material('rachis', [(0.0, (0.15, 0.22, 0.07)), (1.0, (0.12, 0.21, 0.06))], (0.12, 0.21, 0.06), 0.05, 0.5, 0.1)
        # grows to the right from the left edge of the picture
        if n == 1:
            leaflet((-0.98, 0, 0), 0, 1.95, rnd, lm, 0.12); tube([(-1.24, 0, 0), (-0.95, 0, 0)], 0.026, sm)
        else:
            tube([(-1.24, 0, 0), (-0.6, 0.02, 0.05), (0.32, 0, 0.02)], [0.030, 0.024, 0.016], sm)
            leaflet((0.28, 0, 0.02), rnd.uniform(-0.12, 0.12), 0.95, rnd, lm, 0.05)
            for at, k in ([(-0.62, 0.70), (0.02, 0.88)] if n == 5 else [(-0.28, 0.86)]):
                for sd in (-1, 1): leaflet((at + 0.05 * sd, 0.01 * sd, 0.03), sd * rnd.uniform(0.95, 1.15), 0.95 * k, rnd, lm, 0.05)
        camera((0, -2.2, 8), (0, 0, 0), 2.62)
        light((-3.2, 2.6, 5.0), 260, 1.6, (1.0, 0.95, 0.86), (0, 0, 0)); light((3.6, -3.0, 2.0), 60, 3.0, (0.8, 0.88, 1.0), (0, 0, 0)); light((2.6, 3.6, 1.2), 110, 1.4, (1.0, 0.93, 0.80), (0, 0, 0))
        s.render.filepath = os.path.join(out, name + '.png'); bpy.ops.render.render(write_still=True)
else:
    from PIL import Image
    here = os.path.dirname(os.path.abspath(__file__))
    sheet = Image.new('RGBA', (CELL * FRAMES, CELL * (len(ROSES) + 1)))
    for r in range(len(ROSES)):
        for f in range(FRAMES): sheet.paste(Image.open(os.path.join(out, f'rose{r}_{f}.png')).resize((CELL, CELL), Image.LANCZOS), (f * CELL, r * CELL))
    for i in range(len(LEAVES)): sheet.paste(Image.open(os.path.join(out, f'leaf{i}.png')).resize((CELL, CELL), Image.LANCZOS), (i * CELL, len(ROSES) * CELL))
    p = os.path.join(here, 'roses.png'); sheet.save(p, optimize=True); print('wrote', p, os.path.getsize(p))
