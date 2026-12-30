#!/usr/bin/env python3
"""Two hundred triggers at random as convert.py packs them, small ones by the dozen and a few as big as the map, with other
entities between them, in a blob with nothing else: triggers.py OUT.bin, for triggers.cpp."""
import random
import sys

import blob  # noqa: E402  (and the converter's folder)
from convert import pack_entities, pack_triggers  # noqa: E402

SEC_ENTITIES, SEC_TRIGGERS = 16, 20  # map.h (triggers.cpp checks)
rng = random.Random(7)
ents, models = [{"classname": "worldspawn"}], [(-2000,) * 3 + (2000,) * 3 + (0,) * 7]
for i in range(200):
    if i % 9 == 0:
        ents.append({"classname": "light", "origin": "1 2 3"})
    if i % 25 == 0:  # a piece of the map that is no trigger, and a trigger that is no piece of it
        ents += [{"classname": "func_wall", "model": "*1"}, {"classname": "trigger_relay"}]
    size = 1500 if i % 40 == 0 else 60
    at = [rng.uniform(-1500, 1500) for _ in range(3)]
    models.append((*at, *(c + rng.uniform(1, size) for c in at)) + (0,) * 7)
    e = {"classname": rng.choice(["trigger_hurt", "trigger_multiple"]), "model": f"*{len(models) - 1}"}
    if i % 7 == 0:
        e["origin"] = "10 -20 30"
    ents.append(e)
entities = pack_entities(ents, models, [(0, 0, 0)] * len(models))
tree, nodes = pack_triggers(ents, models)
blob.write(sys.argv[1], {SEC_ENTITIES: (len(ents), entities), SEC_TRIGGERS: (nodes, tree)})
