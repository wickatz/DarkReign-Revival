#!/usr/bin/env python3
"""Make high-resolution, smoother movies from your own copy of the game.

    pip install numpy openvino onnx
    python3 tools/upscale_movies.py GAME_FOLDER --models FOLDER

GAME_FOLDER holds DKREIGN.EXE and the "dark" folder. The result is written to
dark/upscaled/movies.hd in it, where the engine looks for it if it was built
with dav1d (DARKREIGN_DAV1D_ROOT). It holds pictures only: the sound and the
timing still come from the original files. It is made from the game's movies, so
keep it to yourself: do not publish it.

ffmpeg with SVT-AV1 is needed. --models is a folder with:

    realesr-general-x4v3.pth, realesr-general-wdn-x4v3.pth, RealESRGAN_x4plus.pth
        https://github.com/xinntao/Real-ESRGAN/releases (BSD-3-Clause)
    flownet.param, flownet.bin
        models/rife-v4.6 in https://github.com/nihui/rife-ncnn-vulkan (MIT)

Cutscenes: 320x240 at 15 pictures a second become 1280x960 at 30. The turning
cube between the menus: 640x480 at 10 become 1600x900 with two pictures added
between every two, for a window of any shape. All of it takes about 45
minutes on four cores. Finished pieces are kept in --work, so an interrupted run
can be continued.
"""
import argparse
import concurrent.futures
import functools
import multiprocessing
import os
import pathlib
import struct
import subprocess

import numpy as np

import movie_models as models

unpacked_folder = None  # Set for every process by prepare().

PIECE = 90  # Frames of the original in each piece.
CUBE_SIZE = (1600, 900)
CUBE_STEPS = 3
CUTSCENES = ("intro", "outro", "segue", "rsintro", "rsoutros", "rsoutrox", "hello", "rshello")
# CUBE01 follows most of the others, without a pause.
CUBES = {"cube00": None, "cube01": None, "cube_in": None, "cube_out": None, "cube02": "cube01", "cube03": "cube01",
         "cube04": "cube01", "cube05": "cube01", "cube_up2": "cube01", "cube_dn2": "cube01"}


# --- pictures: height x width x RGB, from 0 to 1 ------------------------------

@functools.lru_cache(4)
def read_movie(path):
    """All frames. They are unpacked once, to be shared by every process."""
    unpacked = unpacked_folder / (path.stem.lower() + ".npy")
    if not unpacked.exists():
        partial = unpacked.with_suffix(f".{os.getpid()}.npy")
        np.save(partial, decode_movie(path))
        os.replace(partial, unpacked)
    return np.load(unpacked, mmap_mode="r")


def decode_movie(path):
    size = subprocess.run(["ffprobe", "-v", "error", "-select_streams", "v", "-show_entries", "stream=width,height",
                           "-of", "csv=p=0", path], capture_output=True, text=True, check=True).stdout.strip().split(",")
    data = subprocess.run(["ffmpeg", "-v", "error", "-i", path, "-an", "-fps_mode", "passthrough", "-f", "rawvideo",
                           "-pix_fmt", "rgb24", "-"], capture_output=True, check=True).stdout
    return np.frombuffer(data, np.uint8).reshape(-1, int(size[1]), int(size[0]), 3)


def unit(picture):
    return picture.astype(np.float32) / 255


def blur(plane, radius):
    plane = np.pad(plane, radius, "edge")
    k = 2 * radius + 1
    total = np.cumsum(np.cumsum(np.pad(plane, ((1, 0), (1, 0))), 0), 1)
    return (total[k:, k:] - total[:-k, k:] - total[k:, :-k] + total[:-k, :-k]) / k / k


def smooth(picture, radius=5, contrast=.04):
    """Removes blocks and dots of nearly the same colour, and keeps edges (a guided filter)."""
    result = np.empty_like(picture)
    for i in range(3):
        plane = picture[..., i].astype(np.float64)
        mean = blur(plane, radius)
        variance = np.maximum(blur(plane * plane, radius) - mean * mean, 0)
        keep = variance / (variance + contrast * contrast)
        result[..., i] = blur(keep, radius) * plane + blur(mean * (1 - keep), radius)
    return result.clip(0, 1)


def is_cut(a, b):
    def small(picture):
        h, w = picture.shape[:2]
        return picture[:h // 24 * 24, :w // 32 * 32].reshape(24, h // 24, 32, w // 32, 3).mean((1, 3))
    a, b = small(a), small(b)
    difference = abs(a - b).mean()
    u, v = a - a.mean(), b - b.mean()
    alike = (u * v).sum() / max(1e-6, np.sqrt((u * u).sum() * (v * v).sum()))
    return difference > .04 and alike < .55 or difference > .3


def calm(before, picture, after, strength=.6, tolerance=.035):
    """Less noise: mixes in what the neighbours predict, where that agrees."""
    predicted = models.between(before, after, .5)
    difference = np.stack([blur((predicted - picture)[..., i], 1) for i in range(3)], 2)
    weight = np.exp(-(blur(abs(difference).mean(2), 2) / tolerance) ** 2)[..., None] * strength
    return (picture * (1 - weight) + predicted * weight).astype(np.float32)


def calmed(frames, i):
    here = unit(frames[i])
    if not 0 < i < len(frames) - 1:
        return here
    before, after = unit(frames[i - 1]), unit(frames[i + 1])
    if is_cut(before, here) or is_cut(here, after):
        return here
    return calm(before, here, after)


# --- pieces of AV1 ------------------------------------------------------------

class Encoder:
    def __init__(self, path, width, height, quality):
        self.path, self.partial = path, path.with_suffix(".partial")
        self.process = subprocess.Popen(
            ["ffmpeg", "-v", "error", "-y", "-f", "rawvideo", "-pix_fmt", "rgb24", "-s", f"{width}x{height}", "-r", "30",
             "-i", "-", "-vf", "scale=out_color_matrix=bt709:out_range=tv", "-pix_fmt", "yuv420p", "-c:v", "libsvtav1",
             "-preset", "8", "-crf", str(quality), "-svtav1-params", "lp=1", "-f", "ivf", str(self.partial)],
            stdin=subprocess.PIPE, stderr=subprocess.DEVNULL)

    def add(self, picture):
        self.process.stdin.write((picture * 255 + .5).clip(0, 255).astype(np.uint8).tobytes())

    def finish(self):
        self.process.stdin.close()
        if self.process.wait():
            raise SystemExit(f"ffmpeg could not write {self.partial}")
        os.replace(self.partial, self.path)


def units(path):
    """The temporal units in an IVF file."""
    data = path.read_bytes()
    at = struct.unpack_from("<H", data, 6)[0]
    while at < len(data):
        size = struct.unpack_from("<I", data, at)[0]
        yield data[at + 12:at + 12 + size]
        at += 12 + size


# --- cutscenes ----------------------------------------------------------------

def cutscene_piece(source, path, start):
    frames = read_movie(source)
    count = len(frames)
    end = min(start + PIECE, count)
    encoder = Encoder(path, frames.shape[2] * 4, frames.shape[1] * 4, 30)
    large = models.enlarge(calmed(frames, start))
    for i in range(start + 1, end + 1):
        encoder.add(large)
        j = min(i, count - 1)
        held = all(np.array_equal(frames[j], frames[k]) for k in (j - 1, max(j - 2, 0), min(j + 1, count - 1)))
        following = large if held else models.enlarge(calmed(frames, j))
        still = held or i == count or is_cut(unit(frames[j - 1]), unit(frames[j]))
        encoder.add(large if still else models.between(large, following, .5))
        large = following
    encoder.finish()


def plan_cutscene(source, folder):
    count, height, width = read_movie(source).shape[:3]
    folder.mkdir(parents=True, exist_ok=True)
    tasks = [(cutscene_piece, source, folder / f"{start:05d}.ivf", start) for start in range(0, count, PIECE)]
    return tasks, count, 2, (width * 4, height * 4)


# --- the cube -----------------------------------------------------------------

def make_room(shell, work):
    """Keeps the room behind the cube, original size and enlarged. It never changes,
    so one careful picture of it replaces the noise of every frame."""
    small, large = work / "room.npy", work / "room-large.npy"
    if not (small.exists() and large.exists()):
        frames = [read_movie(find(shell, name + ".smk")) for name in ("cube00", "cube_in", "cube02", "cube04", "cube_up2", "cube03", "cube05")]
        usual = unit(np.median(np.concatenate([f[::2] for f in frames]), 0))
        empty = unit(frames[1][0])  # The cube has not arrived yet, but the lamps are dim.
        sides = np.zeros(usual.shape[:2], np.float32)
        sides[370:] = 1
        sides[:, :120] = sides[:, 520:] = 1
        sides = blur(sides, 12)[..., None]
        room = (empty * (1 - sides) + usual * sides).astype(np.float32)
        np.save(small, room)
        np.save(large, models.enlarge_slowly(smooth(room)))


def widen(picture):
    """A 16:9 picture from a 4:3 one. The middle keeps its shape; towards the sides
    it is stretched gently, and a little is cut from the top and bottom."""
    height, width = picture.shape[:2]
    across, down = CUBE_SIZE
    step = height / 1.08 / down
    y = (np.arange(down) + .5) * step + height * (1 - 1 / 1.08) / 2 - .5
    u = (np.arange(across) + .5) / across * 2 - 1
    slope = across * step / width
    x = ((slope * u - (slope - 1) * np.abs(u) ** 3 * np.sign(u)) + 1) / 2 * width - .5
    for axis, at in ((0, y), (1, x)):
        first = np.clip(np.floor(at).astype(int), 0, picture.shape[axis] - 2)
        part = np.clip(at - first, 0, 1).astype(np.float32).reshape((-1, 1, 1) if axis == 0 else (1, -1, 1))
        picture = np.take(picture, first, axis) * (1 - part) + np.take(picture, first + 1, axis) * part
    return picture


def cube_clip(source, path, next_source, work):
    small, large = np.load(work / "room.npy"), np.load(work / "room-large.npy")
    frames = read_movie(source)
    following = read_movie(next_source) if next_source else None

    def finished(frames, i):
        picture = calmed(frames, i)
        enlarged = models.enlarge(smooth(picture), .7)
        same = np.exp(-(blur(abs(picture - small).mean(2), 4) / .022) ** 2)
        same = blur(np.repeat(np.repeat(same, 4, 0), 4, 1), 6)[..., None]
        return widen(enlarged * (1 - same) + large * same).astype(np.float32)

    encoder = Encoder(path, *CUBE_SIZE, 26)
    here = finished(frames, 0)
    for i in range(1, len(frames) + 1):
        if i < len(frames):
            there, cut = finished(frames, i), is_cut(unit(frames[i - 1]), unit(frames[i]))
        elif following is not None:
            there, cut = finished(following, 0), is_cut(unit(frames[-1]), unit(following[0]))
        else:
            there, cut = here, True
        encoder.add(here)
        for step in range(1, CUBE_STEPS):
            encoder.add(here if cut else models.between(here, there, step / CUBE_STEPS))
        here = there
    encoder.finish()


def plan_cube(source, next_source, work):
    folder = work / source.stem.lower()
    folder.mkdir(parents=True, exist_ok=True)
    return [(cube_clip, source, folder / "00000.ivf", next_source, work)], len(read_movie(source)), CUBE_STEPS, CUBE_SIZE


# --- the pack -----------------------------------------------------------------

def find(folder, name):
    for path in folder.iterdir():
        if path.name.lower() == name:
            return path
    raise SystemExit(f"{name} is missing from {folder}")


def prepare(model_folder, work):
    global unpacked_folder
    models.use(model_folder)
    unpacked_folder = work / "unpacked"
    unpacked_folder.mkdir(parents=True, exist_ok=True)


def run(task):
    make, *arguments = task
    make(*arguments)
    return arguments[1]


def write_pack(path, movies):
    """See src/re/platform/movie_pictures.cpp."""
    at = 12 + 40 * len(movies)
    table, bodies = [], []
    for name, (tasks, count, steps, (width, height)), fills in movies:
        data = [unit for task in tasks for unit in units(task[2])]
        if len(data) != count * steps:
            raise SystemExit(f"{name}: {len(data)} pictures instead of {count * steps}")
        body = struct.pack(f"<{len(data)}I", *map(len, data)) + b"".join(data)
        table.append(struct.pack("<16s2I4H2I", f"{name}.smk".encode(), count, len(data), width, height, steps, fills, at, len(body)))
        bodies.append(body)
        at += len(body)
    path.parent.mkdir(exist_ok=True)
    partial = path.with_suffix(".partial")
    with partial.open("wb") as out:
        out.write(struct.pack("<4s2I", b"DKMV", 1, len(movies)) + b"".join(table))
        for body in bodies:
            out.write(body)
    os.replace(partial, path)
    print(f"{path}: {len(movies)} movies, {at / 1e6:.0f} MB")


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("game", type=pathlib.Path)
    parser.add_argument("--models", type=pathlib.Path, required=True)
    parser.add_argument("--work", type=pathlib.Path, default=pathlib.Path("movie-work"))
    parser.add_argument("--only", nargs="*", default=[*CUTSCENES, *CUBES], help="movies to include, without .smk")
    parser.add_argument("--jobs", type=int, default=os.cpu_count(), help="how many processes to use")
    options = parser.parse_args()
    prepare(options.models, options.work)
    data = find(options.game, "dark")
    shell, films = find(data, "shell"), find(data, "movies")
    cubes, cutscenes = [[name for name in names if name in options.only] for names in (CUBES, CUTSCENES)]
    if cubes:
        make_room(shell, options.work)
    movies = [(name, plan_cube(find(shell, name + ".smk"), CUBES[name] and find(shell, CUBES[name] + ".smk"), options.work), 1) for name in cubes]
    movies += [(name, plan_cutscene(find(films, name + ".smk"), options.work / name), 0) for name in cutscenes]
    missing = [task for _, (tasks, *_), _ in movies for task in tasks if not task[2].exists()]
    context = multiprocessing.get_context("spawn")
    with concurrent.futures.ProcessPoolExecutor(options.jobs, context, prepare, (options.models, options.work)) as pool:
        for done, future in enumerate(concurrent.futures.as_completed([pool.submit(run, task) for task in missing]), 1):
            path = future.result()
            print(f"{done} of {len(missing)}: {path.parent.name} {path.stem}", flush=True)
    write_pack(data / "upscaled" / "movies.hd", movies)


if __name__ == "__main__":
    main()
