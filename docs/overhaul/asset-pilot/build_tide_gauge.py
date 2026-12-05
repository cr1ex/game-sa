#!/usr/bin/env python3
"""Build a project-original tide gauge prop with Blender 4.3."""
import argparse
import json
import math
from pathlib import Path
import sys

import bpy
from mathutils import Vector

ASSET_ID = "prop.tide_gauge_01"


def linear(channel):
    return channel / 12.92 if channel <= 0.04045 else ((channel + 0.055) / 1.055) ** 2.4


def material(name, srgb, roughness, metallic=0.0, emission=0.0):
    mat = bpy.data.materials.new(name)
    mat.diffuse_color = (*map(linear, srgb), 1.0)
    mat.use_nodes = True
    shader = mat.node_tree.nodes.get("Principled BSDF")
    shader.inputs["Base Color"].default_value = mat.diffuse_color
    shader.inputs["Roughness"].default_value = roughness
    shader.inputs["Metallic"].default_value = metallic
    if emission:
        shader.inputs["Emission Color"].default_value = mat.diffuse_color
        shader.inputs["Emission Strength"].default_value = emission
    return mat


def box(name, location, size, mat=None, edge=0, angle=0):
    bpy.ops.mesh.primitive_cube_add(size=1, location=location)
    obj = bpy.context.object
    obj.name = name
    obj.scale = size
    bpy.ops.object.transform_apply(location=False, rotation=False, scale=True)
    obj.rotation_euler.y = angle
    if mat is not None:
        obj.data.materials.append(mat)
    if edge:
        bevel = obj.modifiers.new("Edge radius", "BEVEL")
        bevel.width = edge
        bevel.segments = 2
        normals = obj.modifiers.new("Weighted normals", "WEIGHTED_NORMAL")
        normals.keep_sharp = True
    return obj


def cylinder(name, location, radius, length, mat, sides=12, horizontal=False):
    bpy.ops.mesh.primitive_cylinder_add(vertices=sides, radius=radius, depth=length, location=location)
    obj = bpy.context.object
    obj.name = name
    obj.data.materials.append(mat)
    if horizontal:
        obj.rotation_euler.x = math.pi / 2
    for polygon in obj.data.polygons:
        polygon.use_smooth = len(polygon.vertices) == 4
    return obj


def reset():
    bpy.ops.wm.read_factory_settings(use_empty=True)
    bpy.context.scene.unit_settings.system = "METRIC"
    bpy.context.scene.unit_settings.scale_length = 1.0


def make_prop(high):
    concrete = material("Slate aggregate concrete", (0.50, 0.52, 0.51), 0.84)
    lacquer = material("Petrol blue enamel", (0.16, 0.36, 0.40), 0.44)
    steel = material("Brushed steel", (0.52, 0.56, 0.58), 0.42, 1)
    gasket = material("Dark gasket", (0.13, 0.14, 0.15), 0.71)
    ivory = material("Ivory gauge board", (0.76, 0.74, 0.64), 0.65)
    stripe = material("Ochre safety enamel", (0.88, 0.57, 0.23), 0.52)
    beacon = material("Amber status lens", (1.0, 0.58, 0.25), 0.36, emission=1.0)
    edge = 0.024 if high else 0
    box("Foundation", (0, 0, 0.11), (2.40, 1.80, 0.22), concrete, edge)
    for x in (-0.63, 0.63):
        side = "west" if x < 0 else "east"
        box(f"Cabinet post {side}", (x, 0.17, 0.68), (0.12, 0.14, 0.92), steel, edge)
    box("Instrument cabinet", (0, 0.17, 1.47), (1.52, 0.66, 0.91), lacquer, edge)
    box("Sloped rain cap", (0, 0.17, 1.97), (1.70, 0.81, 0.08), steel, edge, math.radians(-5))
    box("Door inset", (0, -0.174, 1.44), (1.25, 0.035, 0.69), gasket, edge)
    box("Gauge and access panel", (0, -0.201, 1.44), (1.18, 0.035, 0.62), lacquer, edge)
    box("Gauge face", (-0.315, -0.225, 1.44), (0.35, 0.025, 0.41), ivory)
    box("Safety stripe", (0, -0.23, 1.19), (1.11, 0.02, 0.06), stripe)
    cylinder("Telemetry mast", (0.61, 0.33, 2.40), 0.047, 0.86, steel, 16 if high else 6)
    cylinder("Beacon housing", (0.61, 0.33, 2.85), 0.11, 0.10, gasket, 16 if high else 6)
    cylinder("Status light", (0.61, 0.33, 2.95), 0.083, 0.12, beacon, 16 if high else 6)
    if not high:
        return
    for i in range(9):
        width = 0.135 if i % 4 == 0 else 0.068
        box(f"Gauge mark {i:02}", (-0.39 + width / 2, -0.240, 1.28 + i * 0.04), (width, 0.008, 0.011), gasket)
    box("Gauge needle", (-0.17, -0.244, 1.41), (0.15, 0.009, 0.021), stripe, angle=0.27)
    for i in range(5):
        box(f"Cabinet vent {i}", (0.30, -0.227, 1.41 + i * 0.045), (0.33, 0.016, 0.018), gasket, 0.005)
    for x in (-0.48, 0.48):
        for z in (1.23, 1.67):
            cylinder(f"Fastener {x:+.2f}/{z:.2f}", (x, -0.225, z), 0.018, 0.027, steel, 8, horizontal=True)
    for x in (-0.72, 0.72):
        box(f"Mount plate {x:+.2f}", (x, 0.16, 0.245), (0.29, 0.31, 0.05), steel, 0.012)
    cylinder("Cable sleeve", (-0.28, 0.33, 0.64), 0.045, 0.87, gasket, 12)


def export_glb(filepath):
    result = bpy.ops.export_scene.gltf(
        filepath=str(filepath), export_format="GLB", export_yup=True, export_animations=False,
        export_apply=True, export_tangents=False,
    )
    if result != {"FINISHED"}:
        raise RuntimeError(f"Unable to export {filepath}: {result}")


def preview(filepath):
    ground = material("Preview platform", (0.20, 0.22, 0.24), 0.82)
    box("Preview ground", (0, 0, -0.06), (200, 200, 0.10), ground)
    scene = bpy.context.scene
    scene.world = bpy.data.worlds.new("Preview ambient")
    scene.world.use_nodes = True
    background = scene.world.node_tree.nodes.get("Background")
    background.inputs["Color"].default_value = (0.38, 0.52, 0.68, 1)
    background.inputs["Strength"].default_value = 0.30

    def aim(obj, point):
        obj.rotation_euler = (Vector(point) - obj.location).to_track_quat("-Z", "Y").to_euler()

    for name, pos, energy, size, color in [
        ("Key", (-4, -5, 6), 850, 5, (1.0, 0.87, 0.71)),
        ("Fill", (4, -2, 4), 450, 4, (0.65, 0.83, 1.0)),
        ("Rim", (2, 4, 5), 1100, 3, (0.92, 0.96, 1.0)),
    ]:
        data = bpy.data.lights.new(name, "AREA")
        data.energy, data.size, data.color = energy, size, color
        light = bpy.data.objects.new(name, data)
        scene.collection.objects.link(light)
        light.location = pos
        aim(light, (0, 0, 1.1))
    data = bpy.data.cameras.new("Preview camera")
    data.type, data.ortho_scale = "ORTHO", 4.8
    camera = bpy.data.objects.new("Preview camera", data)
    scene.collection.objects.link(camera)
    camera.location = (5, -8, 4.1)
    aim(camera, (0, 0, 1.37))
    scene.camera = camera
    scene.render.engine = "CYCLES"
    scene.cycles.samples = 20
    scene.cycles.use_denoising = False
    scene.render.resolution_x, scene.render.resolution_y = 840, 620
    scene.render.resolution_percentage = 100
    scene.render.image_settings.file_format = "PNG"
    scene.render.filepath = str(filepath)
    bpy.ops.render.render(write_still=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--preview", action="store_true")
    args = parser.parse_args(sys.argv[sys.argv.index("--") + 1:])
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=True)

    reset()
    make_prop(True)
    export_glb(out / "tide_gauge_lod0.glb")
    if args.preview:
        preview(out / "tide_gauge_preview.png")

    reset()
    make_prop(False)
    export_glb(out / "tide_gauge_lod1.glb")

    reset()
    box("Box_Foundation", (0, 0, 0.11), (2.40, 1.80, 0.22))
    box("Box_Cabinet", (0, 0.17, 1.47), (1.52, 0.66, 0.91))
    box("Box_Post_West", (-0.63, 0.17, 0.68), (0.12, 0.14, 0.92))
    box("Box_Post_East", (0.63, 0.17, 0.68), (0.12, 0.14, 0.92))
    export_glb(out / "tide_gauge_collision.glb")
    manifest = {
        "schema": 1, "id": ASSET_ID, "source": "build_tide_gauge.py",
        "provenance": "Project-original procedural geometry",
        "license": "LicenseRef-Project-Original",
        "publication_status": "Local pilot; project licensing decision pending",
        "coordinate_system": "meters; glTF +X east, +Y up, -Z north",
        "lods": ["tide_gauge_lod0.glb", "tide_gauge_lod1.glb"],
        "collision": {"asset": "tide_gauge_collision.glb", "shape": "Compound boxes"},
    }
    (out / "tide_gauge.json").write_text(json.dumps(manifest, indent=2) + "\n")


if __name__ == "__main__":
    main()
