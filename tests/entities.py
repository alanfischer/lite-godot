#!/usr/bin/env python3
"""A few entities as convert.py packs them, in a blob with nothing else: entities.py OUT.bin, for
entities.cpp to read back."""
import os
import struct
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "tools"))
from convert import MAGIC, VERSION, pack_entities  # noqa: E402

ENTS = [
    {"classname": "worldspawn", "message": "A map"},
    {"origin": "40 80 -120", "classname": "info_player_teamspawn", "angle": "90", "team_no": "2"},
    {"classname": "func_door", "model": "*12", "angle": "-1", "wait": "3.5", "lip": "-4", "team_no": "2"},
    {"classname": "monster", "origin": "0 0 0.5", "angles": "10 180 0", "angle": "90", "model": "models/a.mdl",
     "targetname": "", "speed": "fast"},
]
# The rows of the BSP's models lump its entities use: 0, the world, and 12, the door.
MODELS = [(-64, -8, 0, 64, 8, 32) + (0,) * 7] + [(0,) * 13] * 11 + [(8, -4, 0, 40, 4.4, 96, 0, 0, 0, 70, 90, 91, 92)]
SECTIONS, SEC_ENTITIES = 21, 16  # map.h: sec_count, sec_entities

head = 8 + 8 * SECTIONS
with open(sys.argv[1], "wb") as f:
    f.write(struct.pack("<II", MAGIC, VERSION))
    for i in range(SECTIONS):
        f.write(struct.pack("<II", head, len(ENTS) if i == SEC_ENTITIES else 0))
    f.write(pack_entities(ENTS, MODELS, [(0, 0, 0)] * 12 + [(8, 6, 1)]))
