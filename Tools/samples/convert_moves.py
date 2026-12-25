# T26.11: makes Content/Valley/People/Walker.gltf: one character of Microsoft Rocketbox (MIT) with 28 of its clips - standing, walking, running, starts, stops
# and turns - that move the character. Only needed to make it again; the result is in the repository. See Docs/Gameplay/Phase26.md.
#   blender -b --factory-startup -P convert_moves.py -- <folder with Male_Adult_04.fbx> <folder with the clips (m_*.max.fbx)> <output folder>
# With "Name,Male_Adult_18,m023" at the end: only that body, with the same bones, for the same clips (T26.12: WalkerElder, WalkerSmith = Gardener_Male_01,m106).
import bpy, math, os, sys
from mathutils import Matrix, Vector

src, moves, out = sys.argv[sys.argv.index('--') + 1:][:3]
args = sys.argv[sys.argv.index('--') + 4:]
NAME, FBX, KEY = args[0].split(',') if args else ('Walker', 'Male_Adult_04', 'm006')
LOOPS = ('idle_neutral_01', 'walk_neutral', 'walk_neutral_01', 'walk_fast_01', 'walk_slow_01', 'run_neutral', 'run_neutral_01', 'run_slow_01')


def material(slot, part):
    mat = bpy.data.materials.new(NAME + '_' + part)
    mat.use_nodes = True
    nodes, links = mat.node_tree.nodes, mat.node_tree.links
    bsdf = next(n for n in nodes if n.type == 'BSDF_PRINCIPLED')
    bsdf.inputs['Roughness'].default_value = {'body': 0.8, 'head': 0.55, 'opacity': 0.6}[part]
    bsdf.inputs['Metallic'].default_value = 0.0
    def load(name, linear=False):  # the pictures convert_people.py made
        img = bpy.data.images.load(os.path.join(out, 'textures', name))
        if linear: img.colorspace_settings.name = 'Non-Color'
        return img
    tex = nodes.new('ShaderNodeTexImage')
    tex.image = load(KEY + '_' + part + '_color' + ('.png' if part == 'opacity' else '.jpg'))
    links.new(tex.outputs['Color'], bsdf.inputs['Base Color'])
    if part == 'opacity':
        links.new(tex.outputs['Alpha'], bsdf.inputs['Alpha'])
    else:
        nrm, tan = nodes.new('ShaderNodeTexImage'), nodes.new('ShaderNodeNormalMap')
        nrm.image = load(KEY + '_' + part + '_normal.jpg', True)
        links.new(nrm.outputs['Color'], tan.inputs['Color'])
        links.new(tan.outputs['Normal'], bsdf.inputs['Normal'])
    slot.material = mat


def smooth(v, wide=3.0):  # goes on at both ends as it went there
    n, r = len(v), int(wide * 3)
    at = lambda i: v[0] + (v[1] - v[0]) * i if i < 0 else v[-1] + (v[-1] - v[-2]) * (i - n + 1) if i >= n else v[i]
    w = [math.exp(-0.5 * (k / wide) ** 2) for k in range(-r, r + 1)]
    return [sum(w[k + r] * at(i + k) for k in range(-r, r + 1)) / sum(w) for i in range(n)]


bpy.ops.wm.read_factory_settings(use_empty=True)
scene = bpy.context.scene
bpy.ops.import_scene.fbx(filepath=os.path.join(src, FBX + '.fbx'))
scene.render.fps, scene.render.fps_base = 30, 1.0
arm = next(o for o in bpy.data.objects if o.type == 'ARMATURE')
body = next(o for o in bpy.data.objects if o.type == 'MESH')
keep = {arm, body}
bpy.ops.object.select_all(action='DESELECT')
for o in (body, arm): o.select_set(True)
arm.animation_data_clear()
world = body.matrix_world.copy()
body.parent = None
body.matrix_world = world
bpy.context.view_layer.objects.active = arm
bpy.ops.object.transform_apply(location=True, rotation=True, scale=True)
body.parent = arm
for slot in body.material_slots: material(slot, slot.material.name.split('_')[1].split('.')[0])

# A bone on the ground that goes and turns with the body: its way is that of the character. It points up, so that in glTF it is not turned at rest.
bpy.ops.object.select_all(action='DESELECT')
arm.select_set(True)
bpy.ops.object.mode_set(mode='EDIT')
root = arm.data.edit_bones.new('Root')
root.head, root.tail, root.roll = (0, 0, 0), (0, 0, 0.2), 0.0
for b in arm.data.edit_bones:
    if b.parent is None and b != root: b.parent = root
bpy.ops.object.mode_set(mode='OBJECT')
root_rest = arm.data.bones['Root'].matrix_local.copy()

order = []
def walk(b):
    order.append(b)
    for c in b.children: walk(c)
walk(arm.data.bones['Root'])
MOVED = ('Root', 'Bip01', 'Bip01 Pelvis')

for a in list(bpy.data.actions): bpy.data.actions.remove(a)
made = []
for file in [] if args else sorted(os.listdir(moves)):
    clip = file[2:].split('.')[0]
    old = set(bpy.data.actions)
    bpy.ops.import_scene.fbx(filepath=os.path.join(moves, file))
    other = next(o for o in bpy.data.objects if o.type == 'ARMATURE' and o not in keep)
    last = int(max(a.frame_range[1] for a in bpy.data.actions if a not in old))
    frames = list(range(1, last + 1, 2 if clip.startswith('idle') else 1))
    seen, xs, ys, turns = [], [], [], []
    for f in frames:
        scene.frame_set(f)
        now = {b.name: other.matrix_world @ other.pose.bones[b.name].matrix for b in order if b.name in other.pose.bones}
        seen.append(now)
        hips = now['Bip01 Pelvis'].to_translation()
        side = now['Bip01 L Thigh'].to_translation() - now['Bip01 R Thigh'].to_translation()
        turn = math.atan2(side.y, side.x)
        if turns: turn = turns[-1] + math.remainder(turn - turns[-1], math.tau)
        xs.append(hips.x); ys.append(hips.y); turns.append(turn)
    n = len(frames) - 1
    if clip in LOOPS:  # evenly straight ahead
        far = 0.0 if clip.startswith('idle') else ys[-1] - ys[0]
        xs, ys, turns = [xs[0]] * (n + 1), [ys[0] + far * i / n for i in range(n + 1)], [0.0] * (n + 1)
    else:
        xs, ys, turns = smooth(xs), smooth(ys), smooth(turns)
    action = bpy.data.actions.new(clip)
    action['looping'], action['rootMotion'], action['rootBone'] = clip in LOOPS, True, 'Root'
    action.use_fake_user = True
    arm.animation_data_create()
    arm.animation_data.action = action
    last_q = {}
    for i, now in enumerate(seen):
        done = {'Root': Matrix.Translation((xs[i], ys[i], 0)) @ Matrix.Rotation(turns[i], 4, 'Z') @ root_rest}
        for b in order:
            pb = arm.pose.bones[b.name]
            pb.rotation_mode = 'QUATERNION'
            rest = b.parent.matrix_local.inverted() @ b.matrix_local if b.parent else b.matrix_local
            base = done[b.parent.name] @ rest if b.parent else rest
            if b.name in now:
                loc, rot, _ = now[b.name].decompose()
                done[b.name] = Matrix.Translation(loc if b.name in MOVED else base.to_translation()) @ rot.to_matrix().to_4x4()
            elif b.name not in done: done[b.name] = base
            loc, q = (base.inverted() @ done[b.name]).decompose()[:2]
            if b.name in last_q and last_q[b.name].dot(q) < 0: q.negate()
            last_q[b.name] = q
            pb.rotation_quaternion = q
            pb.keyframe_insert('rotation_quaternion', frame=frames[i] - 1)
            if b.name in MOVED:
                pb.location = loc
                pb.keyframe_insert('location', frame=frames[i] - 1)
    made.append(action)
    for o in list(bpy.data.objects):
        if o not in keep: bpy.data.objects.remove(o)
    for a in list(bpy.data.actions):
        if a not in made: bpy.data.actions.remove(a)
    print('MADE', clip, last, 'way %.2f %.2f turn %.0f' % (xs[-1], ys[-1], math.degrees(turns[-1])))
arm.name, body.name, body.data.name = NAME, NAME + ' Body', NAME + ' Body'
scene.frame_start, scene.frame_end = 0, 350
bpy.ops.export_scene.gltf(filepath=os.path.join(out, NAME + '.gltf'), export_format='GLTF_SEPARATE', export_keep_originals=True, export_tangents=False,
                          export_force_sampling=False, export_yup=True, export_extras=True, export_animation_mode='ACTIONS', export_animations=not args)
