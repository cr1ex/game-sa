#!/usr/bin/env python3
"""Verify two pinned CC0 inputs and cook a small glTF-style PBR texture set."""
import argparse
import hashlib
import io
import json
from pathlib import Path
import subprocess
import tempfile
from urllib.request import urlopen
import zipfile

from PIL import Image, PngImagePlugin

RESOLUTION = (1024, 1024)


def input_file(spec, cache, fetch):
    path = cache / spec["file"]
    if not path.is_file() and fetch:
        cache.mkdir(parents=True, exist_ok=True)
        with urlopen(spec["url"], timeout=45) as stream:
            data = stream.read(32 * 1024 * 1024 + 1)
        if len(data) > 32 * 1024 * 1024:
            raise ValueError(f"{path.name}: source exceeds the pilot bound")
        if hashlib.sha256(data).hexdigest() != spec["sha256"]:
            raise ValueError(f"{path.name}: download hash changed")
        path.write_bytes(data)
    if not path.is_file():
        raise FileNotFoundError(f"{path.name} is missing; provide it or use --fetch")
    with path.open("rb") as stream:
        if hashlib.file_digest(stream, "sha256").hexdigest() != spec["sha256"]:
            raise ValueError(f"{path.name}: cache hash changed")
    return path


def read_maps(spec, cache, fetch):
    files = [input_file(source, cache, fetch) for source in spec["source"]]
    if len(files) == 1 and files[0].suffix == ".zip":
        with zipfile.ZipFile(files[0]) as archive:
            # Read only approved PNG members, without extracting names from the archive.
            data = {role: archive.read(member) for role, member in spec["maps"].items()}
    else:
        verified = {file.name: file for file in files}
        data = {role: verified[member].read_bytes() for role, member in spec["maps"].items()}
    result = {}
    for role, pixels in data.items():
        with Image.open(io.BytesIO(pixels)) as image:
            if image.format != "PNG" or image.size != RESOLUTION:
                raise ValueError(f"{spec['id']}/{role}: unexpected format or dimensions")
            if role in {"color", "normal"}:
                result[role] = image.convert("RGB")
            elif image.mode in {"I", "I;16", "I;16B", "I;16L"}:
                gray = Image.new("L", image.size)
                gray.putdata([(min(65535, max(0, v)) + 128) // 257 for v in image.get_flattened_data()])
                result[role] = gray
            else:
                result[role] = image.convert("L")
    return result


def pack_map_set(maps):
    ao = maps.get("ao", Image.new("L", RESOLUTION, 255))
    if maps["roughness"].getextrema()[0] == maps["roughness"].getextrema()[1]:
        raise ValueError("unexpected constant roughness input")
    metal = Image.new("L", RESOLUTION, 0)
    return {
        "basecolor": maps["color"],
        "normalgl": maps["normal"],
        "orm": Image.merge("RGB", (ao, maps["roughness"], metal)),
    }


def cook(ktx, image, semantic, target, scratch):
    source = scratch / f"{semantic}.png"
    color = semantic == "basecolor"
    chunks = PngImagePlugin.PngInfo()
    if color:
        chunks.add(b"sRGB", b"\x00")
    image.save(source, pnginfo=chunks, compress_level=6)
    transfer = "srgb" if color else "linear"
    tex_format = "R8G8B8_SRGB" if color else "R8G8B8_UNORM"
    flags = ["--normalize"] if semantic == "normalgl" else []
    subprocess.run(
        [
            ktx, "create", "--testrun", "--format", tex_format, "--assign-tf", transfer,
            "--encode", "uastc", "--uastc-quality", "2", "--threads", "1",
            "--generate-mipmap", "--mipmap-filter", "box", "--mipmap-wrap", "wrap",
            "--zstd", "14", *flags, str(source), str(target),
        ],
        check=True,
    )
    subprocess.run([ktx, "validate", str(target)], check=True)
    return {"file": target.name, "transfer": transfer, "sha256": hashlib.sha256(target.read_bytes()).hexdigest()}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cache", required=True, type=Path)
    parser.add_argument("--out", required=True, type=Path)
    parser.add_argument("--ktx", default="ktx")
    parser.add_argument("--fetch", action="store_true")
    args = parser.parse_args()
    version = subprocess.check_output([args.ktx, "--version"], text=True).strip()
    if version != "ktx version: v4.4.2":
        raise RuntimeError(f"Pilot is pinned to ktx v4.4.2, got {version!r}")
    lock = json.loads(Path(__file__).with_name("sources.lock.json").read_text())
    args.out.mkdir(parents=True, exist_ok=True)
    records = []
    with tempfile.TemporaryDirectory() as work:
        for spec in lock["materials"]:
            maps = pack_map_set(read_maps(spec, args.cache, args.fetch))
            textures = [
                cook(args.ktx, image, name, args.out / f"{spec['id']}.{name}.ktx2", Path(work))
                for name, image in maps.items()
            ]
            records.append({
                "id": spec["id"], "source_license": spec["license"],
                "source_page": spec["asset_page"], "textures": textures,
                "size": list(RESOLUTION), "mip_levels": 11, "orm": ["occlusion", "roughness", "metallic"],
            })
    manifest = {"schema": 1, "encoder": version, "materials": records}
    (args.out / "materials.json").write_text(json.dumps(manifest, indent=2) + "\n")


if __name__ == "__main__":
    main()
