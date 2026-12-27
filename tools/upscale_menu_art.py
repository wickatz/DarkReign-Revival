#!/usr/bin/env python3
"""Make high-resolution menu artwork from your own copy of the game.

    pip install onnx onnxruntime numpy pillow        (ffmpeg must be installed too)
    python3 tools/upscale_menu_art.py GAME_FOLDER --models FOLDER

GAME_FOLDER holds DKREIGN.EXE and the "dark" folder. The result is written to
dark/upscaled/menus.hd in it, where the engine looks for it. It is made from
the game's artwork, so keep it to yourself: do not publish it.

--models is a folder with three weight files from the Real-ESRGAN project
(https://github.com/xinntao/Real-ESRGAN/releases, BSD-3-Clause):

    v0.1.0    RealESRGAN_x4plus.pth
    v0.2.5.0  realesr-general-x4v3.pth
    v0.2.5.0  realesr-general-wdn-x4v3.pth

Pictures take about 20 seconds each on a four-core computer, movie frames about
two. Finished files are kept in --work, so an interrupted run can be continued.
"""
import argparse
import collections
import io
import pathlib
import pickle
import struct
import subprocess
import zipfile
import zlib

import numpy as np
import onnx
import onnxruntime
from onnx import TensorProto, helper, numpy_helper
from PIL import Image

MASK = (1 << 64) - 1
PRIME = 1099511628211


# --- networks ---------------------------------------------------------------

def load_weights(path):
    """Read a PyTorch weight file without running any code from it."""
    archive = zipfile.ZipFile(path)
    index = next(name for name in archive.namelist() if name.endswith("data.pkl"))
    prefix = index[: -len("data.pkl")]
    types = {"FloatStorage": np.float32, "HalfStorage": np.float16}

    def rebuild(storage, offset, size, *_):
        return storage[offset:offset + int(np.prod(size))].reshape(size).astype(np.float32)

    class Reader(pickle.Unpickler):
        def find_class(self, module, name):
            if (module, name) == ("collections", "OrderedDict"):
                return collections.OrderedDict
            if (module, name) == ("torch._utils", "_rebuild_tensor_v2"):
                return rebuild
            if module == "torch" and name in types:
                return name
            raise pickle.UnpicklingError(f"unexpected {module}.{name}")

        def persistent_load(self, key):
            return np.frombuffer(archive.read(f"{prefix}data/{key[2]}"), types[key[1]])

    data = Reader(io.BytesIO(archive.read(index))).load()
    return data["params_ema"] if "params_ema" in data else data["params"]


class Graph:
    def __init__(self):
        self.nodes, self.constants, self.count = [], [], 0

    def name(self):
        self.count += 1
        return f"t{self.count}"

    def constant(self, value):
        name = self.name()
        self.constants.append(numpy_helper.from_array(value, name))
        return name

    def add(self, kind, inputs, **options):
        name = self.name()
        self.nodes.append(helper.make_node(kind, inputs, [name], **options))
        return name

    def convolve(self, x, weights, layer):
        inputs = [x, self.constant(weights[layer + ".weight"]), self.constant(weights[layer + ".bias"])]
        return self.add("Conv", inputs, kernel_shape=[3, 3], pads=[1, 1, 1, 1])

    def enlarge(self, x, factor):
        return self.add("Resize", [x, "", self.constant(np.array([1, 1, factor, factor], np.float32))],
                        mode="nearest", coordinate_transformation_mode="asymmetric", nearest_mode="floor")

    def model(self, result):
        shape = [1, 3, None, None]
        graph = helper.make_graph(
            self.nodes + [helper.make_node("Identity", [result], ["y"])], "upscale",
            [helper.make_tensor_value_info("x", TensorProto.FLOAT, shape)],
            [helper.make_tensor_value_info("y", TensorProto.FLOAT, shape)], self.constants)
        return helper.make_model(graph, opset_imports=[helper.make_opsetid("", 17)], ir_version=8)

    def session(self, result):
        model = self.model(result)
        options = onnxruntime.SessionOptions()
        options.enable_cpu_mem_arena = False  # It would keep memory for every picture size seen.
        return onnxruntime.InferenceSession(model.SerializeToString(), options, providers=["CPUExecutionProvider"])


def layer_count(weights):
    return 1 + max(int(name.split(".")[1]) for name in weights if name.startswith("body."))


def picture_model(models):
    """RRDBNet: slow and detailed. Returns the graph and its result."""
    weights, graph = load_weights(models / "RealESRGAN_x4plus.pth"), Graph()
    convolve = lambda x, layer: graph.convolve(x, weights, layer)
    leaky = lambda x: graph.add("LeakyRelu", [x], alpha=0.2)
    fifth = graph.constant(np.float32(0.2))
    first = x = convolve("x", "conv_first")
    for block in range(layer_count(weights)):
        start = x
        for part in (1, 2, 3):
            seen = [x]
            for step in (1, 2, 3, 4):
                joined = graph.add("Concat", list(seen), axis=1)
                seen.append(leaky(convolve(joined, f"body.{block}.rdb{part}.conv{step}")))
            change = convolve(graph.add("Concat", seen, axis=1), f"body.{block}.rdb{part}.conv5")
            x = graph.add("Add", [x, graph.add("Mul", [change, fifth])])
        x = graph.add("Add", [start, graph.add("Mul", [x, fifth])])
    x = graph.add("Add", [first, convolve(x, "conv_body")])
    x = leaky(convolve(graph.enlarge(x, 2), "conv_up1"))
    x = leaky(convolve(graph.enlarge(x, 2), "conv_up2"))
    return graph, convolve(leaky(convolve(x, "conv_hr")), "conv_last")


def picture_network(models):
    graph, result = picture_model(models)
    return graph.session(result)


def movie_network(models):
    """SRVGGNetCompact: fast. An even mix of the two published weight files."""
    files = [load_weights(models / name) for name in ("realesr-general-x4v3.pth", "realesr-general-wdn-x4v3.pth")]
    weights = {name: ((files[0][name] + files[1][name]) / 2).astype(np.float32) for name in files[0]}
    graph, x = Graph(), "x"
    for layer in range(layer_count(weights)):
        slope = weights[f"body.{layer}.weight"]
        if slope.ndim == 1:
            x = graph.add("PRelu", [x, graph.constant(slope.reshape(-1, 1, 1))])
        else:
            x = graph.convolve(x, weights, f"body.{layer}")
    x = graph.add("DepthToSpace", [x], blocksize=4, mode="CRD")
    return graph.session(graph.add("Add", [x, graph.enlarge("x", 4)]))


def upscale(network, rgb, factor):
    """Work on brightened colours, since the menus are mostly near-black."""
    border, gamma = 8, 0.7
    padded = np.pad(rgb, ((border, border), (border, border), (0, 0)), "edge").astype(np.float32) / 255
    result = network.run(None, {"x": padded.transpose(2, 0, 1)[None] ** gamma})[0][0]
    result = result[:, 4 * border:-4 * border, 4 * border:-4 * border].clip(0, 1) ** (1 / gamma)
    image = Image.fromarray((result.transpose(1, 2, 0) * 255 + 0.5).astype(np.uint8))
    return image if factor == 4 else image.resize((image.width * factor // 4, image.height * factor // 4), Image.BOX)


# --- game files -------------------------------------------------------------

def fingerprint(pixels):
    """Must match dk::hd_art::Fingerprint."""
    key = 1469598103934665603
    data = pixels.tobytes()
    whole = len(data) // 8 * 8
    height, width = pixels.shape
    for word in np.frombuffer(data[:whole], "<u8").tolist() + list(data[whole:]) + [width << 32 | height]:
        key = (key ^ word) * PRIME & MASK
        key ^= key >> 29
    return key


def find(folder, *parts):
    """The game was written for a system that ignores case."""
    for part in parts:
        folder = next(entry for entry in folder.iterdir() if entry.name.lower() == part.lower())
    return folder


def decompress(source):
    out, control, at = bytearray(), 1, 0
    while at < len(source):
        if control == 1:
            control, at = source[at] | 0x100, at + 1
        if control & 1:
            out.append(source[at])
            at += 1
        else:
            low, high = source[at], source[at + 1]
            at += 2
            offset = ((high << 8) | low) | ~0xFFF
            for _ in range(3 + (high >> 4)):
                out.append(out[offset])
        control >>= 1
    return bytes(out)


def shell_pictures(shell):
    """Every picture in shell.rld as (name, pixels, palette)."""
    index, data = find(shell, "shell.rli").read_bytes(), find(shell, "shell.rld").read_bytes()
    for entry in range(struct.unpack_from("<I", index, 8)[0]):
        name, _, _, offset, packed, _ = struct.unpack_from("<12s5I", index, 12 + entry * 32)
        chunk, at, palette = decompress(data[offset:offset + packed]), 8, None
        while at < len(chunk):
            kind, size = struct.unpack_from("<2I", chunk, at)
            if kind == 0x52474233:  # RGB3
                palette = np.frombuffer(chunk, np.uint8, 768, at + 8).reshape(256, 3)
            elif kind == 0x5049584C:  # PIXL
                width, height = struct.unpack_from("<2H", chunk, at + 12)
                pixels = np.frombuffer(chunk, np.uint8, width * height, at + 16).reshape(height, width)
                yield name.split(b"\0")[0].decode(), pixels, palette
            at += size


def nearest(colors, palette):
    palette = palette.astype(int)
    return np.array([((palette - color) ** 2).sum(1).argmin() for color in colors.astype(int)]).astype(np.uint8)


def pictures(dark):
    shell = {name: (pixels, palette) for name, pixels, palette in shell_pictures(find(dark, "shell"))}
    for name, (pixels, palette) in shell.items():
        if not name.startswith("font"):
            yield name, pixels, palette

    # The settings screen comes with the engine and borrows the main menu's palette.
    art = (pathlib.Path(__file__).parent.parent / "src/re/ui/shell_settings_art.bin").read_bytes()
    pixels = np.frombuffer(zlib.decompress(art[192:]), np.uint8).reshape(-1, 640)
    palette = shell["main"][1]
    yield "settings", nearest(np.frombuffer(art, np.uint8, 192).reshape(64, 3), palette)[pixels], palette

    interface = find(dark, "graphics", "intface")
    for path in sorted(find(interface, "multmenu").iterdir()) + sorted(interface.iterdir()):
        if path.suffix.lower() not in (".bmp", ".pcx") or path.name.lower().startswith(("f12", "f14", "f16")):
            continue
        image = Image.open(path)
        if image.mode != "P" or image.width * image.height < 2500:
            continue
        pixels = np.array(image)
        palette = np.array(image.getpalette(), np.uint8).reshape(-1, 3)
        yield path.stem, pixels, palette
        if path.stem.lower() == "mm_main":
            # The engine covers two parts of this page; see ApplyMultiplayerMainMenuCovers.
            single, colors = shell["single"]
            remap = nearest(colors, palette)
            for x, y, width, height in ((204, 58, 232, 66), (204, 338, 232, 40)):
                pixels[y:y + height, x:x + width] = remap[single[y:y + height, x:x + width]]
            yield path.stem + " covered", pixels, palette


def movie_frames(path):
    def decode(layout):
        return np.frombuffer(subprocess.run(
            ["ffmpeg", "-v", "error", "-i", str(path), "-map", "0:v", "-fps_mode", "passthrough",
             "-f", "rawvideo", "-pix_fmt", layout, "-"], check=True, capture_output=True).stdout, np.uint8)

    width, height = struct.unpack_from("<2I", path.read_bytes(), 4)
    rgb = decode("rgb24").reshape(-1, height, width, 3)
    indexed = decode("pal8")
    size = len(indexed) // len(rgb)  # A palette may follow each frame.
    for number, colors in enumerate(rgb):
        yield indexed[number * size:number * size + width * height].reshape(height, width), colors


# --- output -----------------------------------------------------------------

def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("game", type=pathlib.Path)
    parser.add_argument("--models", type=pathlib.Path, required=True)
    parser.add_argument("--work", type=pathlib.Path, default=pathlib.Path("upscaled"))
    options = parser.parse_args()
    dark = find(options.game, "dark")
    options.work.mkdir(parents=True, exist_ok=True)

    def convert(network, name, pixels, rgb, factor, **quality):
        target = options.work / f"{fingerprint(pixels):016x}.jpg"
        if target.exists():
            return
        print(name, flush=True)
        partial = target.with_suffix(".tmp")
        upscale(network, rgb, factor).save(partial, "JPEG", **quality)
        partial.replace(target)

    network = picture_network(options.models)
    for name, pixels, palette in pictures(dark):
        convert(network, name, pixels, palette[pixels], 4, quality=93, subsampling=0)
    network = movie_network(options.models)
    for path in sorted(find(dark, "shell").iterdir()):
        if path.suffix.lower() != ".smk":
            continue
        for number, (pixels, rgb) in enumerate(movie_frames(path)):
            small = pixels.shape[1] < 200
            convert(network, f"{path.stem} {number + 1}", pixels, rgb, 4 if small else 2,
                    quality=90 if small else 82, subsampling=2)

    files = sorted(options.work.glob("*.jpg"))
    output = dark / "upscaled" / "menus.hd"
    output.parent.mkdir(exist_ok=True)
    offset = 12 + 16 * len(files)
    with output.open("wb") as pack:
        pack.write(b"DKHD" + struct.pack("<2I", 1, len(files)))
        for path in files:
            size = path.stat().st_size
            pack.write(struct.pack("<Q2I", int(path.stem, 16), offset, size))
            offset += size
        for path in files:
            pack.write(path.read_bytes())
    print(f"{output}: {len(files)} pictures, {offset / 1e6:.0f} MB")


if __name__ == "__main__":
    main()
