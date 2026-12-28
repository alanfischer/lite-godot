#!/usr/bin/env python3
"""convert.py's --things rules, on a few entities: which become things, and as what."""
import json
import os
import sys
import tempfile

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "tools"))
from convert import read_things  # noqa: E402

RULES = [
    {"classes": ["game_monster_ghost"], "name": ["target"], "name_default": "Player", "body_default": -1},
    {"classes": ["game_monster_*", "game_fire"], "body": ["skin", "type"]},
]
ENTS = [
    {"classname": "worldspawn"},
    {"classname": "game_monster_ghost", "origin": "0 0 0"},
    {"classname": "game_monster_ghost", "origin": "0 0 0", "target": "Bob", "targetname": "Boo", "body": "2"},
    {"classname": "game_monster_orc", "origin": "0 0 0", "targetname": "Ugg", "type": "3"},
    {"classname": "game_monster_orc", "origin": "0 0 0", "skin": "1", "type": "3"},
    {"classname": "game_monster_orc", "targetname": "nowhere"},
    {"classname": "game_fire", "origin": "0 0 0"},
    {"classname": "light", "origin": "0 0 0"},
]
WANT = [("Ghost", "Player", -1), ("Ghost", "Bob", 2), ("Orc", "Ugg", 3), ("Orc", "", 1), ("Fire", "", 0)]

with tempfile.NamedTemporaryFile("w", suffix=".json") as f:
    json.dump(RULES, f)
    f.flush()
    got = [t[1:] for t in read_things(f.name, ENTS)]
if got != WANT or read_things(None, ENTS):
    sys.exit(f"things: got {got}, want {WANT}")
print("things: a game's rules pick its entities")
