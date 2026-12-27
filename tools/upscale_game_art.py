#!/usr/bin/env python3
"""Make high-resolution units, buildings, ground and icons from your own copy of the game.

    pip install onnx onnxruntime numpy pillow        (openvino as well makes it several times faster)
    python3 tools/upscale_game_art.py GAME_FOLDER --models FOLDER

GAME_FOLDER holds DKREIGN.EXE and the "dark" folder. The result is written to
dark/upscaled/battle.hd in it, where the engine looks for it. It is made from
the game's artwork, so keep it to yourself: do not publish it.

--models is a folder with RealESRGAN_x4plus.pth, version 0.1.0, from
https://github.com/xinntao/Real-ESRGAN/releases (BSD-3-Clause).

There are about 13,000 pictures. They are packed onto sheets, and finished
sheets are kept in --work, so an interrupted run can be continued.
"""
import argparse
import hashlib
import io
import pathlib
import struct

import numpy as np
from PIL import Image, ImageFilter

from upscale_menu_art import find, fingerprint, picture_model

SHEET = 256   # Pixels, before enlarging.
BORDER = 8    # Between pictures on a sheet.
MARGIN = 2    # Colour kept around each picture, for its smooth outline.
GAMMA = 0.8
TILE = 24

# Pixels drawn in a team's colours, 32 to 39 from dark to light, become greys.
# The engine turns the greys into the colours of the team; see hd_battle.cpp.
TEAM_FIRST, TEAM_DARKEST, TEAM_STEP = 32, 40, 22


# --- game files -------------------------------------------------------------

def archive(path):
    """The files in a .ftg archive."""
    data = path.read_bytes()
    _, offset, count = struct.unpack_from("<4s2I", data)
    for i in range(count):
        name, at, size = struct.unpack_from("<28s2I", data, offset + i * 36)
        yield name.split(b"\0")[0].decode().lower(), data[at:at + size]


def palette(path):
    return np.frombuffer(path.read_bytes(), np.uint8, 768, 8).reshape(3, 256).T * 4


def sprite_pictures(data):
    """Each different picture in a sprite as (index, covered, team) arrays."""
    if data[:4] != b"RSPR":
        return  # Shadows and lights have no colours of their own.
    _, frames, rotations, width, height, images, sections = struct.unpack_from("<7i", data, 4)
    at = 32 + frames * rotations * 4
    used = set(np.frombuffer(data, "<u4", frames * rotations, 32).tolist())
    at += sections * 16 + frames * 4
    starts = np.frombuffer(data, "<u4", images * 2, at)[::2]
    pixels = at + images * 8 + 4
    for image in sorted(used):
        index, covered, team = np.zeros((height, width), np.uint8), np.zeros((height, width), bool), np.zeros((height, width), bool)
        p = pixels + int(starts[image])
        for y in range(height):
            x = 0
            while x < width:
                x += data[p]
                p += 1
                if x >= width:
                    break
                count, flagged = data[p] & 127, data[p] > 127
                p += 1
                if x + count > width:
                    return  # A broken sprite that the game never shows.
                index[y, x:x + count] = np.frombuffer(data, np.uint8, count, p)
                covered[y, x:x + count], team[y, x:x + count] = True, flagged
                x, p = x + count, p + count
        if covered.any():
            rows, columns = np.flatnonzero(covered.any(1)), np.flatnonzero(covered.any(0))
            box = np.s_[rows[0]:rows[-1] + 1, columns[0]:columns[-1] + 1]
            yield index[box], covered[box], team[box]


def tile_pictures(path):
    data, at = np.frombuffer(path.read_bytes(), np.uint8), 8
    for count, size in ((128, 577), (64, 576), (64, 577)):  # Textures, open water, water at a coast.
        block = data[at:at + count * size].reshape(count, size)
        yield from block[:, size - 576:].reshape(count, TILE, TILE)
        at += count * size


def key(rgb, covered, team, index):
    """Must match picture_key in hd_battle.cpp."""
    r, g, b = (rgb[..., i].astype(np.uint32) for i in range(3))
    value = np.where(team, 0x02000000 | index.astype(np.uint32), 0x01000000 | r << 16 | g << 8 | b) * covered
    return fingerprint(value.astype("<u4").view(np.uint8))


def pictures(dark):
    """(key, colours, covered, is ground) for everything on the battlefield."""
    graphics = find(dark, "graphics")
    names = ("SNOW", "JUNGLE", "BARREN")
    palettes = {name: palette(find(graphics, name + ".PAL")) for name in names}
    changing = np.any([palettes[name] != palettes["SNOW"] for name in names], (0, 2))
    seen = set()

    def add(index, covered, team, colors, ground):
        rgb = colors[index]
        code = key(rgb, covered, team, index)
        if code in seen:
            return
        seen.add(code)
        grey = TEAM_DARKEST + (index.astype(int) - TEAM_FIRST) * TEAM_STEP
        yield code, np.where(team[..., None], grey[..., None], rgb).astype(np.uint8), covered, ground

    for name in names:
        full = np.ones((TILE, TILE), bool)
        for index in tile_pictures(find(graphics, name + ".TIL")):
            yield from add(index, full, ~full, palettes[name], True)
    for folder in (None, *names):
        for file in ("SPRITES.FTG", "SPRITEEX.FTG"):
            path = find(graphics, folder, file) if folder else find(graphics, file)
            for _, data in archive(path):
                for index, covered, team in sprite_pictures(data):
                    # A few common pictures use colours that differ between landscapes.
                    where = (folder,) if folder else names if changing[index[covered]].any() else names[:1]
                    for name in where:
                        yield from add(index, covered, team, palettes[name], False)


# --- enlarging --------------------------------------------------------------

def spread(rgb, covered, steps=10):
    """Continue the colours of a picture beyond its outline."""
    colors, weight = rgb * covered[..., None].astype(np.float32), covered.astype(np.float32)
    height, width = weight.shape
    for _ in range(steps):
        total, count = np.zeros_like(colors), np.zeros_like(weight)
        wide, heavy = np.pad(colors, ((1, 1), (1, 1), (0, 0))), np.pad(weight, 1)
        for dy in range(3):
            for dx in range(3):
                total += wide[dy:dy + height, dx:dx + width]
                count += heavy[dy:dy + height, dx:dx + width]
        fresh = (weight == 0) & (count > 0)
        colors[fresh] = total[fresh] / count[fresh][:, None]
        weight[fresh] = 1
    colors[weight == 0] = rgb[covered].mean(0)
    return colors


def scale2x(labels):
    padded = np.pad(labels, 1, "edge")
    up, down, left, right = padded[:-2, 1:-1], padded[2:, 1:-1], padded[1:-1, :-2], padded[1:-1, 2:]
    out, edge = labels.repeat(2, 0).repeat(2, 1), (up != down) & (left != right)
    for y, vertical in enumerate((up, down)):
        for x, horizontal in enumerate((left, right)):
            same = edge & (vertical == horizontal)
            out[y::2, x::2][same] = vertical[same]
    return out


def restore(large, small, amount, hue=None):
    """Pull the average colour of each original pixel back towards the original.

    hue: the amount for colour differences, where it is not the same as for brightness.
    """
    height, width = small.shape[:2]
    error = small - large.reshape(height, 4, width, 4, 3).mean((1, 3))
    brightness = (error @ np.array([0.3, 0.6, 0.1], np.float32))[..., None]
    error = brightness * amount + (error - brightness) * (amount if hue is None else hue)
    grown = [Image.fromarray(error[..., i].astype(np.float32)).resize((width * 4, height * 4), Image.BILINEAR) for i in range(3)]
    return large + np.stack([np.asarray(channel) for channel in grown], -1)


def smooth(small):
    c = small.round().clip(0, 255).astype(np.uint32)
    c = scale2x(scale2x(c[..., 0] << 16 | c[..., 1] << 8 | c[..., 2]))
    large = Image.fromarray(np.stack([c >> 16, c >> 8 & 255, c & 255], -1).astype(np.uint8))
    return restore(np.asarray(large.filter(ImageFilter.GaussianBlur(1.1))).astype(np.float32), small, 0.5)


class Network:
    def __init__(self, models):
        graph, result = picture_model(models)
        try:
            import openvino
        except ImportError:
            session = graph.session(result)
            self.run = lambda x: session.run(None, {"x": x})[0]
            return
        core = openvino.Core()
        model = core.read_model(io.BytesIO(graph.model(result).SerializeToString()))
        compiled = {}

        def run(x):
            if x.shape not in compiled:
                model.reshape(list(x.shape))
                compiled[x.shape] = core.compile_model(model, "CPU")
            return compiled[x.shape](x)[0]
        self.run = run

    def __call__(self, rgb):
        x = (rgb.astype(np.float32) / 255) ** GAMMA
        return self.run(x.transpose(2, 0, 1)[None])[0].transpose(1, 2, 0).clip(0, 1) ** (1 / GAMMA) * 255


def sheets(items):
    """Pack pictures onto sheets. Yields (width, height, [(item, x, y)])."""
    items = sorted(items, key=lambda item: (-item[1].shape[0], -item[1].shape[1], item[0]))
    sheet, x, y, row = [], 0, 0, 0
    for item in items:
        height, width = item[1].shape[:2]
        if height > SHEET or width > SHEET:
            yield -(-width // 64) * 64, -(-height // 64) * 64, [(item, 0, 0)]
            continue
        if x + width > SHEET:
            x, y, row = 0, y + row, 0
        if y + height > SHEET:
            yield SHEET, SHEET, sheet
            sheet, x, y, row = [], 0, 0, 0
        sheet.append((item, x, y))
        x, row = x + width, max(row, height)
    if sheet:
        yield SHEET, SHEET, sheet


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("game", type=pathlib.Path)
    parser.add_argument("--models", type=pathlib.Path, required=True)
    parser.add_argument("--work", type=pathlib.Path, default=pathlib.Path("upscaled-battle"))
    options = parser.parse_args()
    dark = find(options.game, "dark")
    options.work.mkdir(parents=True, exist_ok=True)

    items = []
    for code, rgb, covered, ground in pictures(dark):
        border = ((BORDER, BORDER), (BORDER, BORDER))
        if ground:
            padded = np.pad(rgb, (*border, (0, 0)), "wrap").astype(np.float32)
        else:
            padded = spread(np.pad(rgb, (*border, (0, 0))), np.pad(covered, border))
        items.append((code, padded, ground))
    todo = list(sheets(items))
    print(f"{len(items)} pictures on {len(todo)} sheets", flush=True)

    network, done = None, {}
    for number, (width, height, sheet) in enumerate(todo):
        name = hashlib.sha256(repr([(item[0], x, y) for item, x, y in sheet]).encode()).hexdigest()[:24]
        target = options.work / f"{name}.sheet"
        if not target.exists():
            network = network or Network(options.models)
            canvas = np.zeros((height, width, 3), np.float32)
            for (_, padded, _), x, y in sheet:
                canvas[y:y + padded.shape[0], x:x + padded.shape[1]] = padded
            enlarged, output = network(canvas), bytearray()
            for (code, padded, ground), x, y in sheet:
                h, w = padded.shape[:2]
                large = enlarged[y * 4:(y + h) * 4, x * 4:(x + w) * 4]
                if ground:
                    # Any variant may lie next to any other, so they must stay alike.
                    large = restore(restore(0.45 * large + 0.55 * smooth(padded), padded, 0.9), padded, 0.8)
                    cut = 4 * BORDER
                else:
                    large, cut = restore(large, padded, 0.4, 0.9), 4 * (BORDER - MARGIN)
                file = io.BytesIO()
                Image.fromarray((large[cut:-cut, cut:-cut] + 0.5).clip(0, 255).astype(np.uint8)).save(
                    file, "JPEG", quality=88, subsampling=0)
                output += struct.pack("<QI", code, file.tell()) + file.getvalue()
            partial = target.with_suffix(".tmp")
            partial.write_bytes(output)
            partial.replace(target)
            if number % 20 == 0:
                print(f"sheet {number + 1}", flush=True)
        data, at = target.read_bytes(), 0
        while at < len(data):
            code, size = struct.unpack_from("<QI", data, at)
            done[code] = data[at + 12:at + 12 + size]
            at += 12 + size

    output = dark / "upscaled" / "battle.hd"
    output.parent.mkdir(exist_ok=True)
    offset = 12 + 16 * len(done)
    with output.open("wb") as pack:
        pack.write(b"DKHD" + struct.pack("<2I", 1, len(done)))
        for code, data in done.items():
            pack.write(struct.pack("<Q2I", code, offset, len(data)))
            offset += len(data)
        for data in done.values():
            pack.write(data)
    print(f"{output}: {len(done)} pictures, {offset / 1e6:.0f} MB")


if __name__ == "__main__":
    main()
