"""The neural networks used by upscale_movies.py, run with OpenVINO."""
import pathlib

import numpy as np
import openvino
import openvino.opset13 as op

from upscale_menu_art import Graph, layer_count, load_weights, picture_model

GAMMA = 0.8  # Work on brightened colours, since much of the material is dark.
BORDER = 8

folder = None
core = openvino.Core()
ready = {}


def use(models):
    global folder
    folder = pathlib.Path(models)


def compiled(model):
    # One thread each: many processes side by side are twice as fast as many threads.
    # Pinned, they would all share the first core.
    return core.compile_model(model, "CPU", {"INFERENCE_PRECISION_HINT": "bf16", "INFERENCE_NUM_THREADS": 1,
                                             "ENABLE_CPU_PINNING": False})


def first(network, inputs):
    return next(iter(network(inputs).values()))[0]


def planes(picture):
    return picture.transpose(2, 0, 1)[None].astype(np.float32)


# --- four times larger ----------------------------------------------------------

def fast_model():
    """SRVGGNetCompact."""
    weights = load_weights(folder / "realesr-general-x4v3.pth")
    graph, x = Graph(), "x"
    for layer in range(layer_count(weights)):
        slope = weights[f"body.{layer}.weight"]
        if slope.ndim == 1:
            x = graph.add("PRelu", [x, graph.constant(slope.reshape(-1, 1, 1))])
        else:
            x = graph.convolve(x, weights, f"body.{layer}")
    x = graph.add("DepthToSpace", [x], blocksize=4, mode="CRD")
    return graph, graph.add("Add", [x, graph.enlarge("x", 4)])


def enlarging(kind, make, height, width):
    key = kind, height, width
    if key not in ready:
        graph, result = make()
        model = core.read_model(graph.model(result).SerializeToString())
        model.reshape((1, 3, height, width))
        ready[key] = compiled(model)
    return ready[key]


def enlarge(picture, gamma=GAMMA):
    height, width = picture.shape[:2]
    network = enlarging("fast", fast_model, height + 2 * BORDER, width + 2 * BORDER)
    padded = np.pad(picture, ((BORDER, BORDER), (BORDER, BORDER), (0, 0)), "reflect")
    edge = BORDER * 4
    large = first(network, planes(padded) ** gamma)[:, edge:-edge, edge:-edge]
    return (large.clip(0, 1) ** (1 / gamma)).transpose(1, 2, 0)


def enlarge_slowly(picture, gamma=.7):
    """With the larger network, in four parts."""
    height, width = picture.shape[0] // 2, picture.shape[1] // 2
    border = 16
    network = enlarging("slow", lambda: picture_model(folder), height + 2 * border, width + 2 * border)
    padded = np.pad(picture, ((border, border), (border, border), (0, 0)), "reflect")
    large = np.zeros((height * 8, width * 8, 3), np.float32)
    edge = border * 4
    for top in (0, height):
        for left in (0, width):
            part = padded[top:top + height + 2 * border, left:left + width + 2 * border]
            result = first(network, planes(part) ** gamma)[:, edge:-edge, edge:-edge].clip(0, 1) ** (1 / gamma)
            large[top * 4:(top + height) * 4, left * 4:(left + width) * 4] = result.transpose(1, 2, 0)
    return large


# --- pictures in between ----------------------------------------------------------

def between(a, b, time):
    """The picture part of the way from a to b, with everything moved along (RIFE 4.6).

    Enlarged pictures have no finer movement than the originals had, so for them
    it is worked out at half the size, which is several times faster."""
    height, width = a.shape[:2]
    part = 2 if height > 600 else 1
    unit = 64 * part
    full = (height + unit - 1) // unit * unit, (width + unit - 1) // unit * unit
    if ("between", *full) not in ready:
        ready["between", *full] = compiled(rife_model(*full, part))
    pad = lambda picture: planes(np.pad(picture, ((0, full[0] - height), (0, full[1] - width), (0, 0)), "edge"))
    result = first(ready["between", *full], [pad(a), pad(b), np.full((1, 1, *full), time, np.float32)])
    return result[:, :height, :width].transpose(1, 2, 0).clip(0, 1)


def rife_model(full_height, full_width, part):
    """Built from the published ncnn files: a text file of layers and one of weights."""
    raw, at = (folder / "flownet.bin").read_bytes(), 0

    def take(count, tagged):
        nonlocal at
        if tagged:
            tag = int.from_bytes(raw[at:at + 4], "little")
            at += 4
            if tag == 0x01306B47:  # Half precision.
                values = np.frombuffer(raw, np.float16, count, at)
                at += (count * 2 + 3) & ~3
                return values.astype(np.float32)
            if tag:
                raise SystemExit(f"flownet.bin: unknown weights {tag:#x}")
        values = np.frombuffer(raw, np.float32, count, at)
        at += 4 * count
        return values.copy()

    number = lambda value: op.constant(np.float32(value))
    integers = lambda *values: op.constant(np.array(values, np.int64))

    def warp(picture, movement, height, width):
        ys, xs = np.mgrid[0:height, 0:width].astype(np.float32)
        to_unit = np.array([2 / (width - 1), 2 / (height - 1)], np.float32).reshape(1, 2, 1, 1)
        grid = op.subtract(op.multiply(op.add(op.constant(np.stack([xs, ys])[None]), movement), op.constant(to_unit)), number(1))
        return op.grid_sample(picture, op.transpose(grid, np.array([0, 2, 3, 1])),
                              {"align_corners": True, "mode": "bilinear", "padding_mode": "border"})

    def resize(x, height, width):
        return op.interpolate(x, np.array([height, width], np.int64), "linear_onnx", "sizes",
                              axes=np.array([2, 3], np.int64), coordinate_transformation_mode="half_pixel")

    def channels(x, first, last):
        return op.slice(x, integers(first), integers(last), integers(1), integers(1))

    height, width = full_height // part, full_width // part
    inputs = [op.parameter([1, 3, full_height, full_width], np.float32), op.parameter([1, 3, full_height, full_width], np.float32),
              op.parameter([1, 1, full_height, full_width], np.float32)]
    # Halfway between the pixels, "linear" is their average.
    values = dict(zip(("in0", "in1", "in2"), [resize(x, height, width) for x in inputs] if part > 1 else inputs))
    one = np.array([1, 1])
    for line in (folder / "flownet.param").read_text().split("\n")[2:]:
        words = line.split()
        if not words or words[0] == "Input":
            continue
        kind, taken, given = words[0], int(words[2]), int(words[3])
        sources = [values[name] for name in words[4:4 + taken]]
        results = words[4 + taken:4 + taken + given]
        options = {}
        for word in words[4 + taken + given:]:
            key, text = word.split("=")
            options[int(key)] = [float(value) for value in text.split(",")]
        option = lambda key, default=0: options.get(key, [default])[0]
        x = sources[0]
        if kind == "Split":
            values.update((name, x) for name in results)
            continue
        if kind in ("Convolution", "Deconvolution"):
            depth, size, stride = int(option(0)), int(option(1)), int(option(3, 1))
            weights = take(int(option(6)), True).reshape(depth, -1, size, size)
            bias = op.constant(take(depth, False).reshape(1, depth, 1, 1))
            if kind == "Convolution":
                y = op.convolution(x, op.constant(weights), [stride] * 2, one, one, [1, 1])
            else:
                y = op.convolution_backprop_data(x, op.constant(weights.transpose(1, 0, 2, 3)), [stride] * 2,
                                                 pads_begin=one, pads_end=one, dilations=[1, 1])
            y = op.add(y, bias)
            if option(9) == 2:
                y = op.prelu(y, number(options[-23310][1]))
        elif kind == "ReLU":
            y = op.prelu(x, number(option(0)))
        elif kind == "Sigmoid":
            y = op.sigmoid(x)
        elif kind == "BinaryOp":
            other, what = number(option(2)) if option(1) else sources[1], int(option(0))
            y = op.subtract(other, x) if what == 7 else {0: op.add, 2: op.multiply, 3: op.divide}[what](x, other)
        elif kind == "Eltwise":
            y = op.add(op.multiply(x, number(options[-23301][1])), op.multiply(sources[1], number(options[-23301][2])))
        elif kind == "Concat":
            y = op.concat(sources, 1)
        elif kind == "Crop":
            y = channels(x, int(options[-23309][1]), int(options[-23310][1]))
        elif kind == "Interp":
            shape, scale = x.get_output_shape(0), option(1)
            y = resize(x, round(shape[2] * scale), round(shape[3] * scale))
        elif kind == "PixelShuffle":
            y = op.depth_to_space(x, "depth_first", int(option(0)))
        elif kind == "rife.Warp":
            y = warp(x, sources[1], height, width)
        else:
            raise SystemExit(f"flownet.param: unknown layer {kind}")
        values[results[0]] = y
    if at != len(raw):
        raise SystemExit("flownet.bin does not match flownet.param")
    if part == 1:
        return openvino.Model([values["out0"]], inputs)
    # The movement from each picture (add_73) and the share of the first (sigmoid_8), for the full size.
    movement = op.multiply(resize(values["327"], full_height, full_width), number(part))
    share = resize(values["332"], full_height, full_width)
    a = op.multiply(warp(inputs[0], channels(movement, 0, 2), full_height, full_width), share)
    b = op.multiply(warp(inputs[1], channels(movement, 2, 4), full_height, full_width), op.subtract(number(1), share))
    return openvino.Model([op.add(a, b)], inputs)
