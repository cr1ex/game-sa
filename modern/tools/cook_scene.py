#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Cook a static, opaque glTF 2.0 binary scene into the standalone pilot format."""

import argparse
import json
import math
from pathlib import Path
import struct
import tempfile
import zlib

LIMIT = 128 * 1024 * 1024
HEADER = struct.Struct("<8sIIIIQII")
CAMERA = struct.Struct("<7f")
VERTEX = struct.Struct("<14f")
INDEX = struct.Struct("<I")
IDENTITY = (1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1)


def uint(value):
    if type(value) is not int or value < 0:
        raise ValueError(f"expected a nonnegative integer, got {value!r}")
    return value


def entry(items, index):
    index = uint(index)
    if index >= len(items):
        raise ValueError(f"glTF table index {index} is out of range")
    return items[index]


def finite_vector(values, length, low=-math.inf, high=math.inf):
    if len(values) != length or any(
        type(n) not in (int, float) or not math.isfinite(n) or not low <= n <= high
        for n in values
    ):
        raise ValueError(f"expected {length} finite numbers in range")
    return tuple(values)


def read_glb(path):
    with path.open("rb") as stream:
        data = stream.read(LIMIT + 1)
    if not 28 <= len(data) <= LIMIT or struct.unpack_from("<4sII", data) != (b"glTF", 2, len(data)):
        raise ValueError("invalid or oversized GLB 2.0 header")

    json_bytes, json_type = struct.unpack_from("<I4s", data, 12)
    binary_offset = 20 + json_bytes
    if json_type != b"JSON" or json_bytes % 4 or binary_offset + 8 > len(data):
        raise ValueError("invalid GLB JSON chunk")
    binary_bytes, binary_type = struct.unpack_from("<I4s", data, binary_offset)
    if binary_type != b"BIN\0" or binary_bytes % 4 or binary_offset + 8 + binary_bytes != len(data):
        raise ValueError("expected one embedded GLB binary chunk")

    doc = json.loads(data[20:binary_offset])
    if doc["asset"]["version"] != "2.0" or doc.get("extensionsRequired"):
        raise ValueError("only core glTF 2.0 is supported by this cooker")
    buffers = doc["buffers"]
    if len(buffers) != 1 or "uri" in buffers[0]:
        raise ValueError("the scene must use a single embedded buffer")
    declared = uint(buffers[0]["byteLength"])
    if not declared <= binary_bytes <= declared + 3:
        raise ValueError("GLB buffer length disagrees with the binary chunk")
    start = binary_offset + 8
    return doc, memoryview(data)[start:start + declared]


def records(doc, binary, index, shape, component_formats):
    accessor = entry(doc["accessors"], index)
    component = accessor["componentType"]
    if (accessor["type"] != shape or component not in component_formats
            or accessor.get("sparse") or accessor.get("normalized")):
        raise ValueError("unsupported vertex or index accessor")
    record = struct.Struct("<" + component_formats[component])
    view = entry(doc["bufferViews"], accessor["bufferView"])
    count = uint(accessor["count"])
    view_start = uint(view.get("byteOffset", 0))
    view_size = uint(view["byteLength"])
    offset = uint(accessor.get("byteOffset", 0))
    stride = uint(view.get("byteStride", record.size))
    if (view["buffer"] != 0 or stride < record.size or count == 0 or view_start + view_size > len(binary)
            or offset + stride * (count - 1) + record.size > view_size):
        raise ValueError("accessor data falls outside its buffer view")
    first = view_start + offset
    return count, (record.unpack_from(binary, first + i * stride) for i in range(count))


def matrix_for(node):
    if "matrix" in node:
        matrix = finite_vector(node["matrix"], 16)
        if (matrix[3], matrix[7], matrix[11], matrix[15]) != (0, 0, 0, 1):
            raise ValueError("non-affine node transform")
        return matrix

    sx, sy, sz = finite_vector(node.get("scale", (1, 1, 1)), 3)
    tx, ty, tz = finite_vector(node.get("translation", (0, 0, 0)), 3)
    q = finite_vector(node.get("rotation", (0, 0, 0, 1)), 4)
    length = math.hypot(*q)
    if length < 1e-12:
        raise ValueError("empty node rotation")
    x, y, z, w = (n / length for n in q)
    return (
        sx * (1 - 2 * (y*y + z*z)), sx * 2 * (x*y + z*w), sx * 2 * (x*z - y*w), 0,
        sy * 2 * (x*y - z*w), sy * (1 - 2 * (x*x + z*z)), sy * 2 * (y*z + x*w), 0,
        sz * 2 * (x*z + y*w), sz * 2 * (y*z - x*w), sz * (1 - 2 * (x*x + y*y)), 0,
        tx, ty, tz, 1,
    )


def multiply(a, b):
    return tuple(sum(a[k*4+row] * b[column*4+k] for k in range(4))
                 for column in range(4) for row in range(4))


def cross(a, b):
    return a[1]*b[2] - a[2]*b[1], a[2]*b[0] - a[0]*b[2], a[0]*b[1] - a[1]*b[0]


def normal_transform(matrix):
    a, b, c = matrix[:3], matrix[4:7], matrix[8:11]
    columns = (cross(b, c), cross(c, a), cross(a, b))
    determinant = sum(x*y for x, y in zip(a, columns[0]))
    if not math.isfinite(determinant) or abs(determinant) < 1e-12:
        raise ValueError("singular model transform")
    return columns, -1 if determinant < 0 else 1


def material_for(doc, primitive):
    material = entry(doc["materials"], primitive["material"]) if "material" in primitive else {}
    pbr = material.get("pbrMetallicRoughness", {})
    if material.get("alphaMode", "OPAQUE") != "OPAQUE" or material.get("extensions") or any(
        name.endswith("Texture") for table in (material, pbr) for name in table
    ):
        raise ValueError("only untextured opaque glTF materials are supported")
    color = finite_vector(pbr.get("baseColorFactor", (1, 1, 1, 1)), 4, 0, 1)
    roughness, metallic = finite_vector((pbr.get("roughnessFactor", 1), pbr.get("metallicFactor", 1)), 2, 0, 1)
    emissive = finite_vector(material.get("emissiveFactor", (0, 0, 0)), 3, 0, 1)
    return (*color[:3], roughness, metallic, *emissive)


class SceneBuilder:
    def __init__(self):
        self.vertices = bytearray()
        self.indices = bytearray()
        self.low = [math.inf] * 3
        self.high = [-math.inf] * 3

    def add_primitive(self, doc, binary, primitive, matrix):
        attrs = primitive["attributes"]
        if (primitive.get("mode", 4) != 4 or primitive.get("extensions") or primitive.get("targets")
                or any(name == "COLOR_0" or name.startswith(("JOINTS_", "WEIGHTS_")) for name in attrs)):
            raise ValueError("only static triangle primitives without vertex colors are supported")
        count, positions = records(doc, binary, attrs["POSITION"], "VEC3", {5126: "3f"})
        normal_count, normals = records(doc, binary, attrs["NORMAL"], "VEC3", {5126: "3f"})
        if count != normal_count:
            raise ValueError("position and normal counts differ")
        if "indices" in primitive:
            index_count, rows = records(doc, binary, primitive["indices"], "SCALAR", {5121: "B", 5123: "H", 5125: "I"})
            indices = (row[0] for row in rows)
        else:
            index_count, indices = count, iter(range(count))
        if index_count % 3:
            raise ValueError("a triangle list must have three indices per triangle")
        if CAMERA.size + len(self.vertices) + len(self.indices) + count*VERTEX.size + index_count*INDEX.size > LIMIT:
            raise ValueError("scene exceeds the cooked payload size limit")

        base = len(self.vertices) // VERTEX.size
        shading = material_for(doc, primitive)
        columns, winding = normal_transform(matrix)
        for pos, norm in zip(positions, normals):
            world_pos = tuple(matrix[12+axis] + sum(pos[i] * matrix[4*i+axis] for i in range(3)) for axis in range(3))
            finite_vector(world_pos, 3, -1e6, 1e6)
            world_normal = tuple(winding * sum(norm[i] * columns[i][axis] for i in range(3)) for axis in range(3))
            length = math.hypot(*world_normal)
            if not math.isfinite(length) or length < 1e-12:
                raise ValueError("invalid transformed vertex normal")
            normal = tuple(component / length for component in world_normal)
            self.vertices += VERTEX.pack(*world_pos, *normal, *shading)
            for axis, value in enumerate(world_pos):
                self.low[axis] = min(self.low[axis], value)
                self.high[axis] = max(self.high[axis], value)

        triangle = struct.Struct("<3I")
        for a, b, c in zip(indices, indices, indices):
            if max(a, b, c) >= count:
                raise ValueError("glTF index exceeds the primitive vertex count")
            if winding < 0:
                b, c = c, b
            self.indices += triangle.pack(base + a, base + b, base + c)

    def decode(self, doc, binary):
        nodes = doc["nodes"]
        roots = entry(doc["scenes"], doc.get("scene", 0))["nodes"]
        pending = [(node, IDENTITY) for node in reversed(roots)]
        visited = set()
        while pending:
            index, parent = pending.pop()
            node = entry(nodes, index)
            if index in visited or "skin" in node:
                raise ValueError("scene must contain a static tree of nodes")
            visited.add(index)
            world = multiply(parent, matrix_for(node))
            if "mesh" in node:
                for primitive in entry(doc["meshes"], node["mesh"])["primitives"]:
                    self.add_primitive(doc, binary, primitive, world)
            pending.extend((child, world) for child in reversed(node.get("children", [])))

    def write(self, path):
        if not self.indices:
            raise ValueError("no triangles in the active GLB scene")
        center = tuple((low + high) / 2 for low, high in zip(self.low, self.high))
        extent = max(0.5, *(high - low for low, high in zip(self.low, self.high)))
        eye = tuple(c + extent*d for c, d in zip(center, (0.90, 0.50, 1.65)))
        finite_vector(eye, 3, -1e6, 1e6)
        camera = CAMERA.pack(*eye, *center, 38)
        checksum = zlib.crc32(self.indices, zlib.crc32(self.vertices, zlib.crc32(camera)))
        header = HEADER.pack(b"GSASCENE", 1, len(self.vertices)//VERTEX.size, len(self.indices)//INDEX.size,
                             VERTEX.size, len(camera) + len(self.vertices) + len(self.indices), checksum, 0)
        path.parent.mkdir(parents=True, exist_ok=True)
        temporary = None
        try:
            with tempfile.NamedTemporaryFile(dir=path.parent, delete=False) as stream:
                temporary = Path(stream.name)
                for data in (header, camera, self.vertices, self.indices):
                    stream.write(data)
            temporary.replace(path)
        finally:
            if temporary is not None:
                temporary.unlink(missing_ok=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("glb", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    try:
        if args.glb.resolve() == args.output.resolve():
            raise ValueError("the output must be separate from the source GLB")
        document, binary = read_glb(args.glb)
        scene = SceneBuilder()
        scene.decode(document, binary)
        scene.write(args.output)
    except (OSError, ValueError, KeyError, TypeError, OverflowError, struct.error) as error:
        parser.exit(1, f"cook_scene: {error}\n")
    print(f"Cooked {len(scene.indices)//12} triangles to {args.output}")


if __name__ == "__main__":
    main()
