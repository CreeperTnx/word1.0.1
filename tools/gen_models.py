# =============================================================
# gen_models.py — 用 Blender 无界面生成 word 的低多边形模型
#
# 运行：
#   /Applications/Blender.app/Contents/MacOS/Blender -b --factory-startup \
#       --python tools/gen_models.py
#
# 输出：assets/models/*.obj（+ .mtl）
# 约定：
#   · Blender 中 Z 轴向上、模型朝向 +Y
#   · 导出时转成 Y 向上、-Z 向前（与游戏相机一致）
#   · 材质名即灰阶槽：dark/mid/body/light/bright/bark/leaf/stone/wood/horn
# =============================================================
import bpy
import math
import os

OUT = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "assets", "models")
os.makedirs(OUT, exist_ok=True)

MATS = {}


def mat(name, gray):
    if name in MATS:
        return MATS[name]
    m = bpy.data.materials.new(name)
    m.diffuse_color = (gray, gray, gray, 1.0)
    m.roughness = 1.0
    MATS[name] = m
    return m


def _finish(obj, material):
    obj.data.materials.append(mat(material, {
        "dark": 0.16, "mid": 0.32, "body": 0.45, "light": 0.65, "bright": 0.88,
        "bark": 0.20, "leaf": 0.27, "stone": 0.55, "wood": 0.42, "horn": 0.60,
    }.get(material, 0.45)))
    for p in obj.data.polygons:
        p.use_smooth = False


def sphere(loc, scale, material, seg=12, ring=6):
    bpy.ops.mesh.primitive_uv_sphere_add(segments=seg, ring_count=ring, radius=1.0, location=loc)
    o = bpy.context.object
    o.scale = scale
    _finish(o, material)
    return o


def cube(loc, scale, material, rot=(0, 0, 0)):
    bpy.ops.mesh.primitive_cube_add(size=1.0, location=loc, rotation=rot)
    o = bpy.context.object
    o.scale = scale
    _finish(o, material)
    return o


def cyl(loc, radius, depth, material, rot=(0, 0, 0), verts=10):
    bpy.ops.mesh.primitive_cylinder_add(vertices=verts, radius=radius, depth=depth,
                                        location=loc, rotation=rot)
    o = bpy.context.object
    _finish(o, material)
    return o


def cone(loc, r1, r2, depth, material, rot=(0, 0, 0), verts=10):
    bpy.ops.mesh.primitive_cone_add(vertices=verts, radius1=r1, radius2=r2, depth=depth,
                                    location=loc, rotation=rot)
    o = bpy.context.object
    _finish(o, material)
    return o


def ico(loc, radius, material, scale=(1, 1, 1)):
    bpy.ops.mesh.primitive_ico_sphere_add(subdivisions=1, radius=radius, location=loc)
    o = bpy.context.object
    o.scale = scale
    _finish(o, material)
    return o


def export(name, parts):
    bpy.ops.object.select_all(action='DESELECT')
    for o in parts:
        o.select_set(True)
    bpy.context.view_layer.objects.active = parts[0]
    bpy.ops.object.join()
    obj = bpy.context.object
    obj.name = name
    obj.rotation_euler = (0, 0, 0)

    path = os.path.join(OUT, name + ".obj")
    bpy.ops.object.select_all(action='DESELECT')
    obj.select_set(True)
    bpy.context.view_layer.objects.active = obj
    try:
        bpy.ops.wm.obj_export(
            filepath=path,
            export_selected_objects=True,
            forward_axis='NEGATIVE_Z',
            up_axis='Y',
            apply_modifiers=True,
            export_materials=True,
            export_triangulated_mesh=True,
            export_normals=True,
            export_uv=False,
        )
    except Exception:
        bpy.ops.export_scene.obj(
            filepath=path,
            use_selection=True,
            axis_forward='-Z',
            axis_up='Y',
            use_materials=True,
            use_triangles=True,
            use_normals=True,
            use_uvs=False,
        )
    bpy.data.objects.remove(obj, do_unlink=True)
    print("exported", path)


# ---------------------------------------------------------------- 狼
def build_wolf():
    p = []
    p.append(sphere((0, 0, 0.62), (0.30, 0.52, 0.30), "mid"))
    p.append(sphere((0, 0.52, 0.80), (0.22, 0.24, 0.22), "mid"))
    p.append(cube((0, 0.74, 0.74), (0.16, 0.22, 0.14), "dark"))
    p.append(cone((-0.12, 0.50, 0.98), 0.07, 0.0, 0.20, "dark", (0.1, 0, 0)))
    p.append(cone((0.12, 0.50, 0.98), 0.07, 0.0, 0.20, "dark", (0.1, 0, 0)))
    for x in (-0.17, 0.17):
        for y in (-0.34, 0.30):
            p.append(cyl((x, y, 0.24), 0.065, 0.48, "dark", verts=8))
    p.append(cone((0, -0.60, 0.72), 0.10, 0.02, 0.52, "dark", (math.radians(-120), 0, 0)))
    p.append(sphere((-0.10, 0.70, 0.86), (0.03, 0.03, 0.03), "bright", 8, 4))
    p.append(sphere((0.10, 0.70, 0.86), (0.03, 0.03, 0.03), "bright", 8, 4))
    export("wolf", p)


# ---------------------------------------------------------------- 鹿
def build_deer():
    p = []
    p.append(sphere((0, 0, 1.00), (0.26, 0.55, 0.30), "light"))
    p.append(cyl((0, 0.40, 1.28), 0.09, 0.55, "light", (math.radians(-22), 0, 0), 8))
    p.append(sphere((0, 0.58, 1.56), (0.14, 0.21, 0.14), "light"))
    p.append(cube((0, 0.74, 1.52), (0.10, 0.16, 0.10), "mid"))
    p.append(cone((-0.10, 0.55, 1.70), 0.05, 0.0, 0.16, "light", (0, math.radians(-25), 0), 8))
    p.append(cone((0.10, 0.55, 1.70), 0.05, 0.0, 0.16, "light", (0, math.radians(25), 0), 8))
    for x in (-0.08, 0.08):
        p.append(cyl((x, 0.56, 1.90), 0.025, 0.40, "horn", (math.radians(-15), 0, 0), 6))
        p.append(cyl((x * 2.2, 0.60, 2.02), 0.020, 0.24, "horn", (math.radians(-45), 0, 0), 6))
    for x in (-0.15, 0.15):
        for y in (-0.36, 0.34):
            p.append(cyl((x, y, 0.55), 0.05, 1.10, "mid", verts=8))
    p.append(cone((0, -0.58, 1.10), 0.06, 0.01, 0.26, "light", (math.radians(-110), 0, 0), 8))
    p.append(sphere((-0.08, 0.73, 1.62), (0.025, 0.025, 0.025), "dark", 8, 4))
    p.append(sphere((0.08, 0.73, 1.62), (0.025, 0.025, 0.025), "dark", 8, 4))
    export("deer", p)


# ---------------------------------------------------------------- 鸡
def build_chicken():
    p = []
    p.append(sphere((0, 0, 0.26), (0.19, 0.25, 0.21), "light", 10, 5))
    p.append(sphere((0, 0.14, 0.47), (0.12, 0.13, 0.13), "light", 10, 5))
    p.append(cone((0, 0.27, 0.45), 0.05, 0.0, 0.12, "mid", (math.radians(90), 0, 0), 6))
    p.append(cone((0, 0.13, 0.62), 0.04, 0.0, 0.10, "bright", verts=5))
    p.append(cone((0.19, 0.02, 0.28), 0.10, 0.03, 0.26, "light", (0, math.radians(20), 0), 6))
    p.append(cone((-0.19, 0.02, 0.28), 0.10, 0.03, 0.26, "light", (0, math.radians(-20), 0), 6))
    p.append(cone((0, -0.30, 0.36), 0.11, 0.02, 0.28, "mid", (math.radians(-115), 0, 0), 6))
    p.append(cyl((0.07, -0.02, 0.10), 0.02, 0.22, "mid", verts=6))
    p.append(cyl((-0.07, -0.02, 0.10), 0.02, 0.22, "mid", verts=6))
    p.append(sphere((0.06, 0.24, 0.52), (0.02, 0.02, 0.02), "dark", 8, 4))
    p.append(sphere((-0.06, 0.24, 0.52), (0.02, 0.02, 0.02), "dark", 8, 4))
    export("chicken", p)


# ---------------------------------------------------------------- 妖（类人）
def build_goblin():
    p = []
    p.append(cube((0, 0, 0.92), (0.36, 0.24, 0.56), "dark"))
    p.append(sphere((0, 0.02, 1.34), (0.20, 0.21, 0.22), "dark", 10, 5))
    p.append(cone((-0.20, 0.02, 1.52), 0.06, 0.0, 0.22, "dark", (0, math.radians(-35), 0), 6))
    p.append(cone((0.20, 0.02, 1.52), 0.06, 0.0, 0.22, "dark", (0, math.radians(35), 0), 6))
    p.append(cube((0, 0.20, 1.32), (0.16, 0.10, 0.08), "mid"))
    p.append(sphere((-0.09, 0.20, 1.40), (0.035, 0.035, 0.035), "bright", 8, 4))
    p.append(sphere((0.09, 0.20, 1.40), (0.035, 0.035, 0.035), "bright", 8, 4))
    p.append(cyl((-0.28, 0.02, 1.02), 0.06, 0.60, "mid", (0, 0, math.radians(8)), 8))
    p.append(cyl((0.28, 0.02, 1.02), 0.06, 0.60, "mid", (0, 0, math.radians(-8)), 8))
    p.append(cyl((-0.12, 0, 0.32), 0.07, 0.66, "mid", verts=8))
    p.append(cyl((0.12, 0, 0.32), 0.07, 0.66, "mid", verts=8))
    export("goblin", p)


# ---------------------------------------------------------------- 树
def build_tree():
    p = []
    p.append(cyl((0, 0, 1.30), 0.20, 2.60, "bark", verts=8))
    p.append(cone((0, 0, 3.00), 1.55, 0.0, 2.10, "leaf", verts=9))
    p.append(cone((0, 0, 4.05), 1.15, 0.0, 1.90, "leaf", verts=9))
    p.append(cone((0, 0, 5.00), 0.78, 0.0, 1.60, "leaf", verts=8))
    export("tree", p)


# ---------------------------------------------------------------- 物品
def build_berry():
    p = []
    p.append(sphere((0, 0, 0.10), (0.09, 0.09, 0.09), "bright", 10, 5))
    p.append(sphere((0.09, 0.05, 0.07), (0.08, 0.08, 0.08), "bright", 10, 5))
    p.append(sphere((-0.08, 0.06, 0.08), (0.075, 0.075, 0.075), "bright", 10, 5))
    p.append(cyl((0, 0, 0.20), 0.018, 0.10, "bark", verts=5))
    export("berry", p)


def build_stick():
    p = []
    p.append(cyl((0, 0, 0.16), 0.035, 0.62, "wood", (0, math.radians(62), 0), 7))
    p.append(cyl((0.10, 0.04, 0.24), 0.022, 0.26, "wood", (0, math.radians(20), 0), 5))
    export("stick", p)


def build_stone():
    p = []
    p.append(ico((0, 0, 0.14), 0.24, "stone", (1.25, 0.95, 0.62)))
    p.append(ico((0.16, -0.06, 0.09), 0.13, "stone", (1.1, 0.9, 0.7)))
    export("stone", p)


def build_fish():
    p = []
    p.append(sphere((0, 0, 0.16), (0.10, 0.26, 0.15), "light", 10, 5))
    p.append(cone((0, -0.30, 0.16), 0.11, 0.01, 0.20, "light", (math.radians(90), 0, 0), 6))
    p.append(cone((0, 0.20, 0.28), 0.05, 0.0, 0.14, "mid", (math.radians(-90), 0, 0), 5))
    p.append(sphere((-0.06, 0.14, 0.20), (0.02, 0.02, 0.02), "dark", 8, 4))
    p.append(sphere((0.06, 0.14, 0.20), (0.02, 0.02, 0.02), "dark", 8, 4))
    export("fish", p)


if __name__ == "__main__":
    for fn in (build_wolf, build_deer, build_chicken, build_goblin,
               build_tree, build_berry, build_stick, build_stone, build_fish):
        fn()
    print("ALL MODELS DONE ->", OUT)
