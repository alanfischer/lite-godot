# lite-godot

[![tests](https://github.com/alanfischer/lite-godot/actions/workflows/tests.yml/badge.svg)](https://github.com/alanfischer/lite-godot/actions/workflows/tests.yml)

A small engine for running a Godot game's own gameplay code on machines that can't run Godot: a
Game Boy Advance, a Casio fx-CG50 calculator.

The game's rules stay in GDScript. Godot runs those scripts as they are, and
[gdsub](#gdsub-gdscript-as-c) turns the same files into C++ for the small machines, where this engine
gives them a world: GoldSrc maps drawn by a software renderer, [hop](https://github.com/alanfischer/hop)
and [pmove](https://github.com/alanfischer/pmove-godot) to walk in them, sprites, shots and a HUD. All
of it is integer arithmetic, so every build draws the same pixels and walks the same steps.

[Wanderyn](https://github.com/alanfischer/wanderyn) is the first game on it, and shows how one is put
together (`native/`, `gba/` and `cg50/` there).

## Using it

Add it to a Godot project as a submodule, with the two it walks with beside it:

```sh
git submodule add https://github.com/alanfischer/lite-godot.git extern/lite-godot
git submodule add https://github.com/alanfischer/hop-godot.git extern/hop-godot
git submodule add https://github.com/alanfischer/pmove-godot.git extern/pmove-godot
git submodule update --init extern/lite-godot extern/pmove-godot
git submodule update --init --recursive extern/hop-godot
```

Godot ignores the folder (`.gdignore`). A build compiles `src/*.cpp` with the game's own files as C++20,
with these on its include path: `src/`, hop-godot's `src/` and `extern/hop/include/`, pmove-godot's
`src/`, and the folder of a `tables.h` made by `tools/gen_tables.py`. A Makefile includes `lite.mk`
and passes its `$(AXES)` to every compile. The game gives:

- **`player_config.h`**, how its player moves: `player_config()`, a `pmove::config`.
- **`app.h`'s functions**: a tick of the game's things, the player's attack, the frame's sprites, what is
  being said, and a screen in place of the world.
- **`platform.h`'s functions**, for each machine: the screen, the keys, the clock, where assets are.
- **Its maps**, through `tools/convert.py` and `tools/convert_hulls.py`. Every entity comes over
  with all its keys, and the game makes what it wants of them (`map::entities`).
- **Its sprites**, sheets rendered in Godot, through `tools/sprites.py`. `--anims` lists the animations
  the game knows, in the order of its own numbers for them.

It calls `loop.h`: load a map, begin it, run a frame, where the player is.

These are plain functions, each defined once: no virtual calls, so the layers cost nothing on a
16 MHz ARM. The engine needs no heap and no exceptions, and on the devices no library beyond
`<stdint.h>`, `<string.h>` and `<type_traits>`.

## What the game sees

The axes are Godot's, x, y up and z, and so are the yaws (`rotation.y`: 0 faces -z), so a script's
`v.y` or `Vector3.UP` means the same everywhere. The tools turn each BSP as they convert it: its
x, y, z become -x, z, y, as in goldsrc-godot, still in map units, 40 to the metre. hop's and pmove's
headers default to a BSP's z up, so they are built with `HOPBSP_UP=1` and `PMOVE_UP=1` (`lite.mk`).

The map's brush entities (doors, glass, crystals) are drawn, stand in the way and can move, all of them
alike (`brushes.h`): the game moves one or takes it away, and it is drawn and walked into where it is. They
slide but don't turn, and one that moves doesn't carry or push whoever it meets: the game sees to that. The
player climbs the map's `func_ladder`s, trigger bodies in the simulator as an `Area3D` is in Godot.

What only a machine has is kept from the rest: its start-up, screen, keys and sound. The GBA's is in
`gba/`, for every game (below). The fx-CG50's is still Wanderyn's, in its `cg50/`.

## On the GBA

`gba/gba.mk` makes a ROM of a game: the engine, `gba/`'s side of `platform.h`, and the ARM loops for
faces, spans, ground and hulls. The game's own Makefile says where its folder and maps are, includes it, and
assembles its data. `gba.mk`'s first lines say what it needs, and Wanderyn's `gba/Makefile` is an example.
Beside the files above, the game gives **`game_gba.h`**: how it starts, a frame of it, and the key help.
Built with `HUD_STRIP`, what is said and the frame rate are in a strip below the first two views, not over them (`platform.h`).
A game with a check or a demo of its own puts them in `check_gba.h` and `demo_gba.h`.

## Files

| Path | What |
|---|---|
| `src/loop.cpp`, `loop.h` | the frame loop: actions, the 20 Hz world tick, walking and flying, views and cameras, drawing between ticks, the HUD; loading a map and its sprite sheets |
| `src/app.h` | what the loop needs of a game (above) |
| `src/space.h`, `floor.h`, `angle.h` | integer distances, directions, turning, dice; the floor under a place |
| `src/mover.h` | a creature's body in the player's world, moved by pmove; lines of sight |
| `src/actor.h`, `addons/lite/actor.gd` | someone in the world as a shared script sees and moves them (below), on the devices and in Godot |
| `src/thing.h`, `addons/lite/thing.gd` | something lying, thrown or in flight, the same way |
| `src/onlooker.h` | what both of those see of everyone else |
| `src/shots.h` | what is thrown or fired: its flight, what it meets, its burst |
| `src/vec.h` | what a script's `Vector3` is in its C++ |
| `src/draw_list.h`, `caption.h` | a frame's sprites, sorted; a spoken line, wrapped and paged |
| `src/platform.h` | what the game needs of a machine (above) |
| `src/walk.cpp`, `walk.h` | the player between frames, and the walk's check (`walk::script_hash`, WALK_HASH) |
| `src/render.cpp`, `render.h`, `map.h` | the renderer and the map blob's layout |
| `src/pushers.h` | sliding a brush entity with the players who stand on it or are in its way |
| `src/brushes.h` | the map's brush entities: where each is, whether it is shown and solid |
| `src/triggers.h` | the map's triggers: which of them a box touches, by a tree the converter makes, and the few that have moved from where it has them |
| `src/ground.cpp`, `ground.h` | a terrain's columns (C loops; a GBA build brings its own ARM one), and for the GBA's sprites the ground's top in each column nearer than a depth (`watch`) |
| `src/hud.cpp`, `hud.h` | the HUD font and the frame-rate text (`hud::tenths`) |
| `src/flight.h` | turning, looking and flying |
| `src/walk_player.h` | the player's world: level, tick, the eye between ticks; and which simulator (hop::lite with room for `WALK_BODIES`, 24, of the player's and the game's bodies, or full hop with `WALK_HOP`) |
| `src/ladders.h` | the map's ladders as trigger bodies, whether the player is on one, and by which face; and a pole of the game's own to climb |
| `src/walk_script.h` | the player's start and input, and the walk's test script |
| `src/lite_world.h`, `hull_blob.h`, `ground_trace.h` | the level as a `hop::lite` traceable: the map's hulls and its ground |
| `src/sprites.cpp`, `sprites.h` | the sprite sheets; where a sprite or a spot (a shot, a burst) lands on the screen (`place`, `place_spot`); the scaling of a frame onto the screen (`lay`, then `raster` through a platform's plotter); and drawing them in software at the screen's own resolution over the scaled-up frame, fogged and (with `RENDER_DEPTH`) hidden behind what is nearer |
| `src/sections.h` | which of the GBA's memories a function or a table goes in |
| `src/resources.h` | the resource pack: assets kept beside a build rather than in it (a file beside the calculator's add-in): sprite sheets and pictures |
| `tools/gdsub.py` | a subset of GDScript to C++ (below) |
| `src/host_file.h` | reading a file on the PC |
| `tools/convert.py`, `ground.py` | BSP + WAD (and a terrain mesh) to the map blob, with all its entities, `--big-endian` and `--lightmaps` for the calculator, `--solid-water R G B` for see-through water drawn solid, mixed with that colour |
| `tools/sky.py` | for `convert.py --panorama`: the map's sky as a picture all the way round, from its skybox or, without one, of drifting clouds |
| `tools/sprites.py` | sprite sheets to sprite data, 15 colours a sheet: `--big-endian` for the calculator |
| `tools/image.py` | a picture to 16 colours for the resource pack, `--big-endian` for the calculator |
| `tools/resources.py` | blobs into a resource pack, `--big-endian` for the calculator |
| `tools/convert_hulls.py` | BSP to the collision hull blob, `--big-endian` for the calculator |
| `tools/axes.py` | the turn from a BSP's axes to Godot's |
| `tools/grow_ground.cpp` | bakes the floor each hull walks on into the blob |
| `tools/gen_tables.py` | sine and reciprocal tables (`tables.h`) |
| `tools/contact_sheet.py` | tiles frames into one PNG |
| `pc/main.cpp` | the renderer on a PC, writing each of a map's cameras as a frame |
| `pc/walk_hash.cpp` | the walk's check on a PC, for a device's to be held against |
| `pc/brush_rays.cpp` | a check that a map's brush entities are drawn in the right order, against rays |
| `tools/map_limits.py` | the renderer's limits on faces, nodes, leaves and brush entities, from a ROM's maps, for a machine with little RAM |
| `gba/gba.mk` | how a game becomes a GBA ROM |
| `gba/platform_gba.cpp`, `sprites_gba.cpp`, `sound_gba.cpp` | the GBA's side of `platform.h`: its screen, keys and clock; the sprites, drawn into the frame; music and voices from the cartridge |
| `gba/*.s`, `gba.ld`, `fixed16_gba.*`, `hull_walk.cpp` | its start-up, its memory, and what runs from its fast RAM |
| `gba/mgba_run.c` | runs a ROM in mGBA with no screen, and saves the frames it asks for |
| `gba/release.sh` | builds a game's ROM and puts it on a SuperFW flashcart's SD card, for the game's own `release_gba.sh` |
| `gba/sound.py`, `gbaheader.py` | a recording as the GBA plays it; a ROM's header |
| `lite.mk` | the flags every compile on the engine shares |
| `tests/run.sh` | all of its tests |

## gdsub: GDScript as C++

Game logic is what a game wants to change often and try at once in Godot. So it is written once, in
GDScript, and `tools/gdsub.py` turns it into C++:

```sh
python3 extern/lite-godot/tools/gdsub.py scripts/story/story.gd native/story_gen.h --namespace story
```

Godot runs `story.gd` as it is: no extension to build, and an edit shows at the next run. The script
keeps to a subset of GDScript that C++ can say the same way: enums, constants, typed variables and
functions, `if`, `match`, `while`, `for` over a `range()`, arithmetic on ints and floats, and `Vector3`s,
whose `x`, `y` and `z` can be read but not written. `gdsub.py`'s own docstring lists it. Anything else
(arrays, strings, signals, `await`, nodes) is refused with the file and line, so a script can't
quietly step outside it. The subset grows as a script needs it.

A script extends a host by path (`extends "story_host.gd"`). The host is what the script can see and
do, and the only part written twice: once in GDScript for Godot, and once in C++, where the script
becomes a class template over it (`Story<host>`) and calls the host's functions by the same names. A
host keeps to what only the game can know or do, so that the logic, and with it most of what could
differ, stays in the one script.

A shared script can extend another shared script, override its functions and call `super`; gdsub makes one class of the
whole chain. What it leaves `@abstract` each build brings: a script on top in Godot, a function of the host in C++.

A creature needs no host of its own: the engine has one, the **actor**. `addons/lite/actor.gd` is a
`PmoveCharacter3D` (pmove-godot's) with the functions a script needs (`move`, `touched`, `turn_toward`, `clear_line`,
`animate`, `place_of` someone else...), and `src/actor.h` is the same in C++, over `mover.h`. A game links `addons/lite`
into its own `addons/`, writes `creature.gd` on the actor, and keeps what only Godot has (skins, sounds) in a script that
extends that. Wanderyn's `creature.gd`, `soldier.gd`, `darkling.gd` and `golem.gd` are made that way.

What moves by physics rather than by itself, a weapon to pick up or a shot, has the **thing** in the same way:
`addons/lite/thing.gd`, a `RigidBody3D`, and `src/thing.h`. A script sees where it is and who is there to be hurt; how
it flies, falls and looks it leaves abstract. Wanderyn's `weapon.gd` and `bolt.gd` are made that way.

A script of constants alone (a player's speeds) needs no host at all.

The host also chooses what the script's floats are: single precision, or whole thousandths, so that
the script runs in integers on the devices. A real times a real is refused for now, because a host's
real may be a plain integer; a fixed-point real type would allow it.

A script may be its own host: it extends a class, and says all it needs of each build with `@abstract`
functions.

`--forward` writes the C++ host too: what the scripts ask for and don't define, each handed on to the
function of the same name on a body. In Godot the script is then the object's own, a node or the base of
one, and on the devices its C++ is a member of the struct whose rules it holds. Wizard Wars' spells,
doors and goals are made that way (its `src/shared/`). The host may be a script of the game's own, in another
folder than the script: what is used of it, its functions, its enums and the variables that start as a
number, a bool or an enum's value, the C++ host has too.

Two copies of a host can still drift apart, so play the same scenarios through both and compare:
Wanderyn's `native/tests/` does it with hand-written and random ones. `--check` fails when a generated
header is out of date.

## Tests

```sh
GODOT=/path/to/godot tests/run.sh
```

They need a C++20 compiler, python3 with numpy and Pillow, and hop-godot and pmove-godot beside this
checkout (or `HOP_GODOT`, `HOP` and `PMOVE_GODOT` set). With Godot, gdsub's sample is compared with the
GDScript it came from.
