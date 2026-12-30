#!/usr/bin/env python3
"""A panorama (tools/sky.py): that a skybox's sides end up the right way round and that clouds are
ready for the fog; and a map with nothing but one, for sky.cpp to look at: sky.py OUT.bin."""
import struct
import sys
import tempfile

import numpy as np
from PIL import Image

import blob  # noqa: E402  (and the converter's folder)
import sky  # noqa: E402

DRIFT = 45.0  # degrees a minute, as sky.cpp has it
SEC_NODES, SEC_LEAVES, SEC_SKY = 1, 2, 18  # map.h (sky.cpp checks)

# A skybox whose sides are each one colour, but for a white top left corner.
SIDES = {"rt": (200, 0, 0), "lf": (0, 200, 0), "up": (0, 0, 200), "bk": (200, 200, 0), "ft": (0, 200, 200)}
with tempfile.TemporaryDirectory() as folder:
    for side, rgb in SIDES.items():
        face = np.full((64, 64, 3), rgb, np.uint8)
        face[:32, :32] = 255
        Image.fromarray(face).save(f"{folder}/box{side}.tga")
    box = sky.from_skybox(folder, "box")
q = sky.COLUMNS // 4
# Clockwise from -z: what goldsrc-godot's shader shows facing -z, +x, +z, -x just over the horizon, right of the middle.
for turn, side in enumerate(("ft", "lf", "bk", "rt")):
    assert (box[2, turn * q + q // 8] == SIDES[side]).all(), f"{side} is not {turn} quarters round: {box[2, turn * q + q // 8]}"
    assert (box[2, turn * q - q // 8] == 255).all(), f"{side} is mirrored"
assert {tuple(c) for c in box[-1].round().astype(int).tolist()} == {SIDES["up"], (255, 255, 255)}, "up is not overhead"

day = sky.clouds((150, 180, 205), (76, 128, 204))
clear = int(sky.CLEAR / (sky.CLEAR + sky.BEND) * sky.ROWS)
assert (day[:clear] == (150, 180, 205)).all(), "the sky by the horizon is not the fog's colour"
assert (day == sky.clouds((150, 180, 205), (76, 128, 204))).all(), "the clouds differ from one time to the next"

# Each texel its own row's number.
rows = np.repeat(np.arange(sky.ROWS)[:, None], sky.COLUMNS, 1)
sections = {SEC_NODES: (1, struct.pack("<H2h6h3H", 0, -1, -1, *[0] * 6, 0, 0, 0xFFFF)),
            SEC_LEAVES: (1, bytes(24)),
            SEC_SKY: (1, sky.pack(rows, 0, DRIFT, "<"))}
blob.write(sys.argv[1], sections, bytes(32 * 256))  # room for the colormap's rows
