"""One file with every setting by name, and what Blender itself says of it (truth.json): the behaviour that import.blend has to equal."""
import json
import math
import sys
from pathlib import Path

import bpy
from mathutils import Matrix

here = Path(sys.argv[sys.argv.index("--") + 1])
bpy.ops.wm.read_factory_settings(use_empty=True)
scene = bpy.context.scene
truth = {}


def link(obj, coll=None):
    (coll or scene.collection).objects.link(obj)
    return obj


# Visibility
for name in ("plain", "viewport", "render", "select", "eye", "selected"):
    link(bpy.data.objects.new("V_" + name, None))
for name in ("excluded", "viewport", "render", "layer", "nested"):
    c = bpy.data.collections.new("C_" + name)
    scene.collection.children.link(c)
    link(bpy.data.objects.new("V_in_" + name, None), c)
inner = bpy.data.collections.new("C_inner")
bpy.data.collections["C_nested"].children.link(inner)
link(bpy.data.objects.new("V_in_inner", None), inner)
bpy.data.objects.new("V_nowhere", None).use_fake_user = True
bpy.context.view_layer.update()
o = bpy.data.objects
o["V_viewport"].hide_viewport = o["V_render"].hide_render = o["V_select"].hide_select = True
o["V_eye"].hide_set(True)
o["V_selected"].select_set(True)
layers = bpy.context.view_layer.layer_collection.children
layers["C_excluded"].exclude = True
bpy.data.collections["C_viewport"].hide_viewport = True
bpy.data.collections["C_render"].hide_render = True
layers["C_layer"].hide_viewport = True
bpy.data.collections["C_nested"].hide_viewport = True

# Objects: rotation modes, deltas, parents
for mode in ("QUATERNION", "XYZ", "XZY", "YXZ", "YZX", "ZXY", "ZYX", "AXIS_ANGLE"):
    e = link(bpy.data.objects.new("R_" + mode, None))
    e.rotation_mode = mode
    e.location, e.scale, e.delta_location, e.delta_scale = (1, 2, 3), (1.5, 2, 0.5), (0.1, 0.2, 0.3), (1.1, 1.2, 1.3)
    if mode == "QUATERNION":
        e.rotation_quaternion, e.delta_rotation_quaternion = (0.5, 0.6, -0.2, 0.9), (0.9, 0.1, 0.2, 0.3)
    elif mode == "AXIS_ANGLE":
        e.rotation_axis_angle = (0.7, 1, 2, 3)
    else:
        e.rotation_euler, e.delta_rotation_euler = (0.3, -0.8, 1.4), (0.2, 0.1, -0.5)
    child = link(bpy.data.objects.new("P_" + mode, None))
    child.parent, child.matrix_parent_inverse, child.location = e, Matrix.Translation((0, 1, 0)) @ Matrix.Rotation(0.4, 4, "X"), (0.5, 0, 0.25)

# Bones
data = bpy.data.armatures.new("Rig")
rig = link(bpy.data.objects.new("Rig", data))
rig.location, rig.scale, rig.rotation_euler = (0.5, 0, 1), (2, 2, 2), (0, 0, 0.3)
bpy.context.view_layer.objects.active = rig
bpy.ops.object.mode_set(mode="EDIT")
root = data.edit_bones.new("root")
root.head, root.tail, root.roll = (0, 0, 0), (0, 0.3, 0.4), 0.3
MODES = ("FULL", "FIX_SHEAR", "ALIGNED", "AVERAGE", "NONE", "NONE_LEGACY")
for name in MODES + ("no_rotation", "no_local", "relative", "connected", "no_deform", "XYZ", "ZXY", "AXIS_ANGLE", "a\"b\\c"):
    b = data.edit_bones.new(name)
    b.parent = root
    b.head, b.tail, b.roll = (0.1, 0.3, 0.4) if name != "connected" else root.tail, (0.4, 0.5, 0.9), 0.7
    b.use_connect = name == "connected"
bpy.ops.object.mode_set(mode="OBJECT")
for name in MODES:
    data.bones[name].inherit_scale = name
data.bones["no_rotation"].use_inherit_rotation = False
data.bones["no_local"].use_local_location = False
data.bones["relative"].use_relative_parent = True
data.bones["no_deform"].use_deform = False
socket = link(bpy.data.objects.new("S_bone", None))
socket.parent, socket.parent_type, socket.parent_bone, socket.location = rig, "BONE", "FULL", (0.1, 0.2, 0.3)
socket2 = link(bpy.data.objects.new("S_relative", None))
socket2.parent, socket2.parent_type, socket2.parent_bone, socket2.location = rig, "BONE", "relative", (0.1, 0.2, 0.3)


def curves(action, path, count, keys, **more):
    """keys: per element [(frame, value, interpolation)]"""
    slot = action.slots[0] if action.slots else action.slots.new("OBJECT", "Rig")
    layer = action.layers[0] if action.layers else action.layers.new("L")
    strip = layer.strips[0] if layer.strips else layer.strips.new(type="KEYFRAME")
    bag = strip.channelbag(slot, ensure=True)
    made = []
    for i in range(count):
        f = bag.fcurves.new(path, index=i)
        f.keyframe_points.add(len(keys))
        for k, (frame, value, how) in zip(f.keyframe_points, keys):
            k.co, k.interpolation = (frame, value * (i + 1)), how
            k.handle_left_type = k.handle_right_type = more.get("handles", "AUTO")
        if more.get("handles") == "FREE":
            for k in f.keyframe_points:
                k.handle_left, k.handle_right = (k.co[0] - more["reach"], k.co[1] + 0.3), (k.co[0] + more["reach"], k.co[1] - 0.2)
        else:
            f.update()
        f.extrapolation = more.get("extrapolation", "CONSTANT")
        made.append(f)
    return made


pose = bpy.data.actions.new("Pose")
curves(pose, 'pose.bones["root"].scale', 3, [(0, 0.7, "LINEAR"), (8, 1.3, "LINEAR")])
curves(pose, 'pose.bones["root"].rotation_quaternion', 4, [(0, 0.4, "LINEAR"), (8, -0.6, "LINEAR")])
curves(pose, 'pose.bones["root"].location', 3, [(0, 0.4, "BEZIER"), (8, -0.6, "BEZIER")])
for b in data.bones:
    if b.name != "root":
        at = bpy.utils.escape_identifier(b.name)
        curves(pose, f'pose.bones["{at}"].location', 3, [(0, 0.1, "LINEAR"), (8, 0.3, "LINEAR")])
        curves(pose, f'pose.bones["{at}"].scale', 3, [(0, 0.8, "LINEAR"), (8, 1.2, "LINEAR")])
        kind, n = {"XYZ": ("rotation_euler", 3), "ZXY": ("rotation_euler", 3), "AXIS_ANGLE": ("rotation_axis_angle", 4)}.get(b.name, ("rotation_quaternion", 4))
        curves(pose, f'pose.bones["{at}"].{kind}', n, [(0, 0.3, "LINEAR"), (8, 0.5, "LINEAR")])
for name in ("XYZ", "ZXY", "AXIS_ANGLE"):
    rig.pose.bones[name].rotation_mode = name

# Curves: every interpolation, handles, what runs on outside the keys, silent ones
EASES = [i.identifier for i in bpy.types.Keyframe.bl_rna.properties["interpolation"].enum_items]
for how in EASES:
    a = bpy.data.actions.new("I_" + how)
    curves(a, 'pose.bones["root"].location', 3, [(0, 0.2, how), (3.5, 0.9, how), (8, -0.3, how)])
for reach in (1, 3, 9):
    curves(bpy.data.actions.new(f"H_{reach}"), 'pose.bones["root"].location', 3, [(0, 0.2, "BEZIER"), (3.5, 0.9, "BEZIER"), (8, -0.3, "BEZIER")], handles="FREE", reach=reach)
for ends in ("CONSTANT", "LINEAR"):
    a = bpy.data.actions.new("E_" + ends)
    curves(a, 'pose.bones["root"].location', 3, [(3, 0.2, "LINEAR"), (5, 0.9, "LINEAR")], extrapolation=ends)
    curves(a, 'pose.bones["root"].scale', 3, [(0, 1, "LINEAR"), (8, 1, "LINEAR")])
    a = bpy.data.actions.new("EB_" + ends)
    curves(a, 'pose.bones["root"].location', 3, [(3, 0.2, "BEZIER"), (5, 0.9, "BEZIER")], extrapolation=ends)
    curves(a, 'pose.bones["root"].scale', 3, [(0, 1, "LINEAR"), (8, 1, "LINEAR")])
for what in ("mute", "lock", "hide", "group", "off", "cyclic", "cyclic_off"):
    a = bpy.data.actions.new("M_" + what)
    made = curves(a, 'pose.bones["root"].location', 3, [(0, 0.2, "LINEAR"), (8, 0.9, "LINEAR")])
    if what in ("mute", "lock", "hide"):
        setattr(made[0], what, True)
    elif what == "group":
        g = a.layers[0].strips[0].channelbags[0].groups.new("G")
        made[0].group = g
        g.mute = True
    elif what == "off":
        made[0].is_valid
    else:
        m = made[0].modifiers.new("CYCLES")
        m.mute = what == "cyclic_off"
a = bpy.data.actions.new("F_range")
curves(a, 'pose.bones["root"].location', 3, [(0, 0.2, "LINEAR"), (8, 0.9, "LINEAR")])
a.use_frame_range, a.frame_start, a.frame_end = True, 0, 5
a.pose_markers.new("hit").frame = 3
curves(bpy.data.actions.new("F_single"), 'pose.bones["root"].location', 3, [(0, 0.2, "LINEAR")])
curves(bpy.data.actions.new("F_object"), "location", 3, [(0, 0.2, "LINEAR"), (8, 0.9, "LINEAR")])
for a in bpy.data.actions:
    a.use_fake_user = True

# Nodes
m = bpy.data.materials.new("Nodes")
m.use_nodes = True
m.use_backface_culling = True
for item in bpy.types.ShaderNodeMath.bl_rna.properties["operation"].enum_items:
    n = m.node_tree.nodes.new("ShaderNodeMath")
    n.name, n.operation = "N_" + item.identifier, item.identifier
n = m.node_tree.nodes.new("ShaderNodeMath")
n.name, n.mute = "N_muted", True
bpy.data.materials.new("Plain").use_backface_culling = False
for x in bpy.data.materials:
    x.use_fake_user = True

# Meshes: normals, modifiers
PTS = [(0, 0, 0), (1, 0, 0), (1, 1, 0.2), (0, 1, 0), (0.5, 0.5, 0.9), (2, 0, 1), (2.5, 1.2, 0.3), (5, 5, 5)]
FACES = [(0, 1, 2, 3), (0, 1, 4), (1, 2, 4), (2, 3, 4), (1, 5, 6, 2)]


def mesh(name, smooth, sharp=(), custom=None):
    me = bpy.data.meshes.new(name)
    me.from_pydata(PTS, [], FACES)
    for p in me.polygons:
        p.use_smooth = smooth(p.index)
    if sharp:
        at = me.attributes.new("sharp_edge", "BOOLEAN", "EDGE")
        for i in sharp:
            at.data[i].value = True
    if custom == "corner":
        me.normals_split_custom_set([(0.1 * (i % 4), 0.3, 1) for i in range(len(me.loops))])
    elif custom:
        at = me.attributes.new("custom_normal", "FLOAT_VECTOR", custom)
        for i, d in enumerate(at.data):
            d.vector = (0.1 * (i % 4), 0.3, 1)
    if name == "N_smooth":
        for kind, dom in (("BYTE_COLOR", "CORNER"), ("FLOAT_COLOR", "CORNER"), ("BYTE_COLOR", "POINT"), ("FLOAT_COLOR", "POINT")):
            c = me.color_attributes.new(f"{kind}_{dom}", kind, dom)
            for i, d in enumerate(c.data):
                d.color = (0.01 * i, 0.5, 1.2 if kind[0] == "F" else 1, 0.3)
        for kind in ("INT", "INT8", "BOOLEAN", "FLOAT"):
            for dom in ("POINT", "FACE"):
                at = me.attributes.new(f"{kind}_{dom}", kind, dom)
                for i, d in enumerate(at.data):
                    d.value = i % 2
        me.attributes.new("vec", "FLOAT_VECTOR", "POINT")
        one = me.attributes.new("same", "FLOAT", "POINT")
        for d in one.data:
            d.value = 2.5
        me.uv_layers.new(name="UVMap")
        me.uv_layers.new(name="Second")
        me["text"], me["number"] = "in the mesh", 3
    return link(bpy.data.objects.new(name, me))


mesh("N_smooth", lambda i: True)
mesh("N_flat", lambda i: False)
mesh("N_mixed", lambda i: i % 2 == 0)
mesh("N_edges", lambda i: True, (0, 3, 5))
mesh("N_all_edges", lambda i: True, range(20)[:len(bpy.data.meshes["N_edges"].edges)])
mesh("N_packed", lambda i: True, (), "corner")
mesh("N_packed_flat", lambda i: i != 1, (2,), "corner")
for dom in ("POINT", "FACE", "CORNER"):
    mesh("N_free_" + dom, lambda i: True, (), dom)
obj = bpy.data.objects["N_smooth"]
obj["text of the object"] = "ü"
for kind, view, render in (("SUBSURF", False, True), ("SOLIDIFY", True, False), ("ARMATURE", True, True)):
    x = obj.modifiers.new(kind, kind)
    x.show_viewport, x.show_render = view, render
x.object = rig
obj.parent = rig
for name in ("root", "FULL", "cloth"):
    obj.vertex_groups.new(name=name)
obj.vertex_groups["FULL"].add([1, 2, 3], 0.25, "REPLACE")
obj.vertex_groups["root"].add([0, 1, 2, 4], 0.75, "REPLACE")
obj.vertex_groups["cloth"].add([0, 6], 0, "REPLACE")

scene.frame_set(0)
file = here / "experiment.blend"
bpy.ops.wm.save_as_mainfile(filepath=str(file), compress=True)
bpy.ops.wm.save_as_mainfile(filepath=str(here / "experiment-plain.blend"), compress=False)
bpy.ops.wm.open_mainfile(filepath=str(file), load_ui=False)
bpy.context.view_layer.update()

truth["visible"] = {x.name: [x.visible_get(), x.hide_viewport, x.hide_render] for x in bpy.data.objects if x.name.startswith("V_")}
truth["places"] = {x.name: [list(r) for r in x.matrix_world] for x in bpy.data.objects}
rig = bpy.data.objects["Rig"]
truth["bones"] = {b.name: [list(r) for r in b.matrix_local] for b in rig.data.bones}
truth["poses"], truth["ranges"], truth["curves"] = {}, {}, {}
rig.animation_data_create()
for a in bpy.data.actions:
    truth["ranges"][a.name] = list(a.frame_range)
    for b in rig.pose.bones:
        b.matrix_basis.identity()
        b.location, b.scale, b.rotation_quaternion, b.rotation_euler, b.rotation_axis_angle = (0, 0, 0), (1, 1, 1), (1, 0, 0, 0), (0, 0, 0), (0, 0, 1, 0)
    rig.animation_data.action, rig.animation_data.action_slot = a, a.slots[0]
    out, line = [], []
    for frame in range(int(a.frame_range[1]) + 1):
        bpy.context.scene.frame_set(frame)
        out.append({b.name: [list(r) for r in b.matrix] for b in rig.pose.bones} if a.name == "Pose" else None)
        line.append([rig.pose.bones["root"].location[0], rig.pose.bones["root"].location[2], rig.matrix_world[0][3]])
    truth["poses"][a.name], truth["curves"][a.name] = out, line
truth["poses"] = {"Pose": truth["poses"]["Pose"]}
truth["normals"] = {x.name: x.data.normals_domain for x in bpy.data.objects if x.type == "MESH"}
truth["attributes"] = {x.name: [a.name for a in x.data.attributes] for x in bpy.data.objects if x.type == "MESH"}
(here / "truth.json").write_text(json.dumps(truth, indent=0), encoding="utf-8")
print("experiment written", bpy.app.version_string)
