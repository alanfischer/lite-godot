"""A map's sky: a picture all the way round and up to straight overhead, which the renderer
(src/render.cpp) looks up by the way each pixel faces: from the map's skybox, or clouds made here.

COLUMNS columns go once round, clockwise from above, column 0's left edge towards Godot's -z. Rows go
up from the horizon: the middle of row j is at a slope (height over distance) of BEND t / (1 - t) with
t = (j + 1/2) / ROWS, so they are finest at the horizon and the last is all but overhead, and the
renderer finds a screen row's with one divide. What is below the horizon draws as row 0.

Each row is stored with its first quarter again at its end: a view is 90 degrees across, so it never
wraps.
"""

import struct

import numpy as np
from PIL import Image

# map.h: sky_columns, sky_rows, sky_bend
COLUMNS, ROWS, BEND = 512, 128, 1.5
TICKS = 20  # the world's ticks a second (src/walk.h)

# Clouds: their colour in the sun and underneath, and how much of the sky they cover (of 1).
CLOUD_RGB, SHADE_RGB = (244, 244, 242), (186, 198, 212)
COVER = 0.5
CLEAR = 0.1  # the slope up to which the sky is one colour, the fog's: the far hills fade into it


def directions(over=1):
    """The way each texel faces, in Godot's axes, over x over samples to a texel: x, y, z, each
    ROWS over x COLUMNS over. Not of length 1."""
    turn = (np.arange(COLUMNS * over) + 0.5) / (COLUMNS * over) * 2 * np.pi
    t = (np.arange(ROWS * over) + 0.5) / (ROWS * over)
    slope = BEND * t / (1 - t)
    y = np.repeat(slope[:, None], len(turn), 1)
    return np.broadcast_to(np.sin(turn), y.shape), y, np.broadcast_to(-np.cos(turn), y.shape)


def from_skybox(folder, name):
    """The picture (ROWS x COLUMNS x 3, 0..255) from the skybox's <name><side>.tga in folder. Its sides
    stand as Wizard Wars' game has them (src/systems/skybox.gd, and goldsrc-godot's sky shader)."""
    faces = {s: np.asarray(Image.open(f"{folder}/{name}{s}.tga").convert("RGB"), np.float32)
             for s in ("rt", "lf", "up", "bk", "ft")}
    x, y, z = directions(2)
    x = -x  # the shader's cube is mirrored
    ax, az = np.abs(x), np.abs(z)
    up = y >= np.maximum(ax, az)
    side = ~up & (ax >= az)
    ahead = ~up & ~side
    out = np.zeros(y.shape + (3,), np.float32)

    def take(face, where, s, t, depth):
        h, w, _ = face.shape
        col = ((s[where] / depth[where] + 1) / 2 * w).astype(int).clip(0, w - 1)
        row = ((t[where] / depth[where] + 1) / 2 * h).astype(int).clip(0, h - 1)
        out[where] = face[row, col]

    # OpenGL's rules for a cube map's faces.
    take(faces["rt"], side & (x > 0), -z, -y, ax)
    take(faces["lf"], side & (x <= 0), z, -y, ax)
    take(faces["bk"], ahead & (z > 0), x, -y, az)
    take(faces["ft"], ahead & (z <= 0), -x, -y, az)
    take(np.rot90(faces["up"]), up, x, z, y)
    # A texel is its samples' mean, half way to the brightest of them, or a night's stars go out.
    four = out.reshape(ROWS, 2, COLUMNS, 2, 3).transpose(0, 2, 1, 3, 4).reshape(ROWS, COLUMNS, 4, 3)
    best = four.sum(3).argmax(2)
    brightest = np.take_along_axis(four, best[:, :, None, None], 2)[:, :, 0]
    return (four.mean(2) + brightest) / 2


def clouds(horizon_rgb, top_rgb, seed=7):
    """The picture of a fair day: the sky from horizon_rgb up to top_rgb, and clouds on a flat layer
    overhead, so they close up towards the horizon. The same seed always gives the same sky."""
    x, y, z = directions()
    lattice = np.random.RandomState(seed).rand(256, 256)

    def smooth(t):
        return t * t * (3 - 2 * t)

    def noise(u, v):
        ui, vi = np.floor(u).astype(int), np.floor(v).astype(int)
        fu, fv = smooth(u - ui), smooth(v - vi)

        def at(a, b):
            return lattice[a % 256, b % 256]
        return ((at(ui, vi) * (1 - fu) + at(ui + 1, vi) * fu) * (1 - fv)
                + (at(ui, vi + 1) * (1 - fu) + at(ui + 1, vi + 1) * fu) * fv)

    away = 1.6 / (y + 0.18)  # how far off the layer is there: the 0.18 is the world's curve
    u, v = x * away + 40, z * away + 90
    density = sum(noise(u * 2 ** k + 17 * k, v * 2 ** k + 31 * k) / 2 ** k for k in range(5)) / 1.94
    cloud = smooth(((density - (0.72 - COVER / 2)) / 0.16).clip(0, 1)) * smooth(((y - CLEAR) / 0.2).clip(0, 1))
    shade = ((density - 0.55) / 0.2).clip(0, 1)[..., None]
    rise = (1 - np.exp(-((y - CLEAR) / 0.8).clip(0)))[..., None]
    sky = np.float32(horizon_rgb) * (1 - rise) + np.float32(top_rgb) * rise
    lit = np.float32(CLOUD_RGB) * (1 - shade) + np.float32(SHADE_RGB) * shade
    return sky * (1 - cloud[..., None]) + lit * cloud[..., None]


def pack(texels, index, drift, out):
    """The section, map.h's sky: texels (ROWS x COLUMNS palette indices), the sky's one colour's index,
    and drift, the degrees a minute the picture turns."""
    plain = 0
    while plain < ROWS and (texels[plain] == index).all():
        plain += 1
    columns_a_tick = drift / 360 * COLUMNS / 60 / TICKS
    return (struct.pack(out + "iBBH", round(columns_a_tick * 65536), index, plain, 0)
            + np.concatenate([texels, texels[:, :COLUMNS // 4]], 1).astype(np.uint8).tobytes())
