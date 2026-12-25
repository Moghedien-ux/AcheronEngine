# T16.7, T16.8: turns characters of Microsoft Rocketbox (MIT) into the glTF files in Content/Cove/People and, with the word valley at the end, Content/Valley/People.
# Only needed to make them again; the results are in the repository. See Docs/Graphics/Phase16.md.
#   blender -b --factory-startup -P convert_people.py -- <folder with the .fbx/.tga files> <output folder> [valley]
import bpy, os, sys
from mathutils import Matrix

src, out = sys.argv[sys.argv.index('--') + 1:][:2]
PEOPLE = [('Male_Adult_05', 'm009', 'm_crouch_idle', 'Explorer', True),
          ('Wood_Male_01', 'm110', 'm_idle_look_around_03', 'Sailor', False),
          ('Female_Adult_01', 'f001', 'f_gestic_talk_neutral_01', 'Researcher', True)]
if 'valley' in sys.argv:
    PEOPLE = [('Female_Adult_04', 'f004', 'f_walk_neutral_01', 'Scout', True), ('Male_Adult_04', 'm006', 'm_walk_neutral_01', 'Hunter', True),
              ('Female_Adult_11', 'f011', 'f_work_table', 'Cook', True), ('Gardener_Male_01', 'm106', 'm_work_mid', 'Smith', True),
              ('Male_Adult_18', 'm023', 'm_gestic_talk_neutral_01', 'Elder', False), ('Female_Adult_06', 'f202', 'f_idle_neutral_01', 'Weaver', True)]
STEP = 3  # one key every 3 frames of 30 per second


def image(name, alpha=False, linear=False):
    img = bpy.data.images.load(os.path.join(src, name + '.tga'))
    img.colorspace_settings.name = 'Non-Color'  # with the Raw view the values go through unchanged
    if alpha: img.scale(1024, 1024)
    path = os.path.join(out, 'textures', name + ('.png' if alpha else '.jpg'))
    s = bpy.context.scene.render.image_settings
    s.file_format = 'PNG' if alpha else 'JPEG'
    s.color_mode = 'RGBA' if alpha else 'RGB'
    s.quality = 90
    img.save_render(path)
    done = bpy.data.images.load(path)
    if linear: done.colorspace_settings.name = 'Non-Color'
    return done


def material(slot, key, part):
    mat = bpy.data.materials.new(key + '_' + part)
    mat.use_nodes = True
    nodes, links = mat.node_tree.nodes, mat.node_tree.links
    bsdf = next(n for n in nodes if n.type == 'BSDF_PRINCIPLED')
    bsdf.inputs['Roughness'].default_value = {'body': 0.8, 'head': 0.55, 'opacity': 0.6}[part]
    bsdf.inputs['Metallic'].default_value = 0.0
    tex = nodes.new('ShaderNodeTexImage')
    tex.image = image(key + '_' + part + '_color', part == 'opacity')
    links.new(tex.outputs['Color'], bsdf.inputs['Base Color'])
    if part == 'opacity':
        links.new(tex.outputs['Alpha'], bsdf.inputs['Alpha'])
    else:
        nrm, tan = nodes.new('ShaderNodeTexImage'), nodes.new('ShaderNodeNormalMap')
        nrm.image = image(key + '_' + part + '_normal', linear=True)
        links.new(nrm.outputs['Color'], tan.inputs['Color'])
        links.new(tan.outputs['Normal'], bsdf.inputs['Normal'])
    slot.material = mat


os.makedirs(os.path.join(out, 'textures'), exist_ok=True)
for fbx, key, clip, name, hair in PEOPLE:
    bpy.ops.wm.read_factory_settings(use_empty=True)
    scene = bpy.context.scene
    scene.view_settings.view_transform = 'Raw'
    bpy.ops.import_scene.fbx(filepath=os.path.join(src, fbx + '.fbx'))
    arm = next(o for o in bpy.data.objects if o.type == 'ARMATURE')
    body = next(o for o in bpy.data.objects if o.type == 'MESH')
    keep = {arm, body}
    bpy.ops.object.select_all(action='DESELECT')
    for o in (body, arm): o.select_set(True)
    arm.animation_data_clear()  # the file's own take would set the scale of the rig back
    world = body.matrix_world.copy()
    body.parent = None  # or the scale of the rig is applied to it twice
    body.matrix_world = world
    bpy.context.view_layer.objects.active = arm
    bpy.ops.object.transform_apply(location=True, rotation=True, scale=True)
    body.parent = arm
    for slot in body.material_slots: material(slot, key, slot.material.name.split('_')[1].split('.')[0])
    old = set(bpy.data.actions)
    bpy.ops.import_scene.fbx(filepath=os.path.join(src, clip + '.max.fbx'))
    other = next(o for o in bpy.data.objects if o.type == 'ARMATURE' and o not in keep)
    last = int(max(a.frame_range[1] for a in bpy.data.actions if a not in old))

    # The clip was made on another rest pose: take each bone's direction in the world, keep the lengths of this body.
    order = []
    def walk(b):
        order.append(b)
        for c in b.children: walk(c)
    for b in arm.data.bones:
        if b.parent is None: walk(b)
    poses = []
    for f in range(1, last + 1, STEP):
        scene.frame_set(f)
        world, frame = {}, {}
        for b in order:
            theirs = other.matrix_world @ other.pose.bones[b.name].matrix
            loc, rot, _ = theirs.decompose()
            rest = b.parent.matrix_local.inverted() @ b.matrix_local if b.parent else b.matrix_local
            base = world[b.parent.name] @ rest if b.parent else rest
            pos = loc if b.name in ('Bip01', 'Bip01 Pelvis') else base.to_translation()
            world[b.name] = Matrix.Translation(pos) @ rot.to_matrix().to_4x4()
            frame[b.name] = (base.inverted() @ world[b.name]).decompose()[:2]
        poses.append((f, frame))
    for o in list(bpy.data.objects):
        if o not in keep: bpy.data.objects.remove(o)
    for a in list(bpy.data.actions): bpy.data.actions.remove(a)
    arm.animation_data_create()
    arm.animation_data.action = bpy.data.actions.new(clip)
    last_q = {}
    for f, frame in poses:
        for b in order:
            pb = arm.pose.bones[b.name]
            pb.rotation_mode = 'QUATERNION'
            loc, q = frame[b.name]
            if b.name in last_q and last_q[b.name].dot(q) < 0: q.negate()
            last_q[b.name] = q
            pb.rotation_quaternion = q
            pb.keyframe_insert('rotation_quaternion', frame=f)
            if b.name in ('Bip01', 'Bip01 Pelvis'):
                pb.location = loc
                pb.keyframe_insert('location', frame=f)
    arm.name, body.name, body.data.name = name, name + ' Body', name + ' Body'
    scene.frame_end = last
    bpy.ops.export_scene.gltf(filepath=os.path.join(out, name + '.gltf'), export_format='GLTF_SEPARATE', export_keep_originals=True,
                              export_tangents=False, export_force_sampling=False, export_yup=True)
    print('MADE', name, len(body.data.polygons), 'faces', len(poses), 'keys')
