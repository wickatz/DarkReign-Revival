#!/usr/bin/env python3
"""Packs models for the three-dimensional view into models.hd.

    pack_models.py MODELS OUT/models.hd [NAME...]

MODELS holds these files for each model, however they were made:

    NAME.npz         v: vertices as x, y, z, u, v, part (float32); one unit is a map
                     tile, x is east, y is north, z is up, and a model faces south.
                     i: triangle corners (uint16). parts: how many parts there are.
                     poses: three rows of four for each part, for each pose (float32).
                     states: height that is built so far and burning, for each pose.
    NAME.json        radius, and the sprites that the model takes the place of.
    NAME_color.png   colour
    NAME_orm.png     team colour, roughness and metal as red, green and blue
    NAME_normal.png  normals in the model's own directions

A sprite in NAME.json has name (without .spr), role (nothing, body, attached or
scenery), anchor (the middle of the model in the sprite, in its pixels), follows
(leans with the ground), steps (goes from pose to pose at once), deck (of a bridge:
half its size from west to east and from north to south, and how high its deck is),
north (the bridge is crossed from north to south), nature (trees, rocks and the like, which
players can keep as pictures), frames (the pose of each frame; 255 shows nothing), and
optionally terrain (the only kind of map it is for; without it, all that have no
model of their own), fixed_from and fixed_heading
(from this frame on it is always drawn at this heading, in degrees), lift (how high
it flies) and mount (where an attached part turns on this body: how far from the
middle to the front, and how high).
Needs numpy and Pillow. The formats are read by src/re/render/models.cpp.
"""
import argparse
import io
import json
import pathlib
import struct

import numpy as np
from PIL import Image

CATALOGUE = 1
ROLES = {"nothing": 0, "body": 1, "attached": 2, "scenery": 3}
NEVER = 0xFFFFFFFF


def picture(path, quality, subsampling):
    out = io.BytesIO()
    Image.open(path).convert("RGB").save(out, "JPEG", quality=quality, subsampling=subsampling)
    return out.getvalue()


def text(value, size=16):
    data = value.lower().encode("ascii")
    if len(data) > size:
        raise SystemExit(f"{value} is too long")
    return data.ljust(size, b"\0")


def mesh(path):
    data = np.load(path)
    vertices, indices, poses, states = data["v"], data["i"], data["poses"], data["states"]
    parts = int(data["parts"])
    if parts > 16 or len(states) > 255 or len(poses) != parts * len(states) or indices.max() >= len(vertices):
        raise SystemExit(f"{path} does not fit the format")
    head = struct.pack("<4I", len(vertices), len(indices), parts, len(states))
    return head + b"".join(a.astype(kind).tobytes() for a, kind in
                           ((vertices, "<f4"), (indices, "<u2"), (poses, "<f4"), (states, "<f4")))


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("models", type=pathlib.Path)
    parser.add_argument("out", type=pathlib.Path)
    parser.add_argument("names", nargs="*")
    args = parser.parse_args()
    names = args.names or sorted(p.stem for p in args.models.glob("*.npz"))

    blobs, models, sprites = {}, [], {}
    for index, name in enumerate(names):
        about = json.loads((args.models / f"{name}.json").read_text())
        keys = [(index + 1) * 16 + part for part in range(4)]
        blobs[keys[0]] = mesh(args.models / f"{name}.npz")
        for key, part, quality, subsampling in ((keys[1], "color", 90, 2), (keys[2], "orm", 88, 0), (keys[3], "normal", 92, 0)):
            blobs[key] = picture(args.models / f"{name}_{part}.png", quality, subsampling)
        models.append(struct.pack("<4Qf", *keys, about["radius"]))
        for sprite in about["sprites"]:
            frames = bytes(sprite["frames"])
            sprites[sprite["name"].lower(), sprite.get("terrain", "")] = b"".join((
                text(sprite["name"]),
                struct.pack("<Ii2fI3fIf", ROLES[sprite["role"]], index, *sprite["anchor"], bool(sprite.get("follows")) + 2 * bool(sprite.get("steps")) + 4 * bool(sprite.get("north")) + 8 * bool(sprite.get("nature")),
                            *sprite.get("deck", (0, 0, 0)), sprite.get("fixed_from", NEVER), sprite.get("fixed_heading", 0)),
                struct.pack("<3f", sprite.get("lift", 0), *sprite.get("mount", (0, 0))),
                text(sprite.get("terrain", "")), struct.pack("<I", len(frames)), frames))
    blobs[CATALOGUE] = b"".join((struct.pack("<2I", 2, len(models)), *models, struct.pack("<I", len(sprites)), *sprites.values()))

    offset = 12 + 16 * len(blobs)
    table = b""
    for key in sorted(blobs):
        table += struct.pack("<QII", key, offset, len(blobs[key]))
        offset += len(blobs[key])
    args.out.parent.mkdir(parents=True, exist_ok=True)
    with open(args.out, "wb") as file:
        file.write(struct.pack("<4sII", b"DKHD", 1, len(blobs)) + table)
        for key in sorted(blobs):
            file.write(blobs[key])
    print(f"{len(models)} models, {len(sprites)} sprites, {offset / 1e6:.1f} MB")


if __name__ == "__main__":
    main()
