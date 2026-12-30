// Walking: the game's player (loop.cpp), on the shared player's world (walk_player.h).
// pmove-godot's player move (pmove.h) in fixed16, its traces through hop::lite (or full hop, with
// PHYSICS=hop) against the level: the map's BSP hulls (hull_blob.h, the --big-endian blob on the
// calculator) and, if it has one, its ground (lite_world.h). Gravity, stairs, slopes, water and
// jumping are pmove's; the numbers are the game's player's (its player_config.h). Platform free.
#pragma once
#include <stdint.h>

#include "ladders.h"
#include "render.h"
#include "walk_player.h"

namespace walk {

// The player ticks 20 times a second; the camera is drawn between the last two.
inline constexpr uint32_t tick_us = 50000;

// map: the renderer's blob; hulls: convert_hulls.py's, in the CPU's byte order. The player stands
// at the map's start. Called again with another map, it starts over there. False if the hull blob
// is rejected.
bool init(const uint8_t * map, const uint8_t * hulls);

// The map from its beginning again: a new world, with nothing in it but the map, its ladders and the
// player, at the map's start. False if the player doesn't fit there.
bool begin();

// The player standing where the eye is (Q16 map units), still. False, and the player left where
// it was, if its box doesn't fit there: in a wall, or outside the map.
bool place_eye(const int32_t eye[3]);

// The map's player start, as an eye and a facing (1024 to a turn).
void start_pose(int32_t eye[3], int & yaw);

// One tick: forward and side are -1, 0 or 1, yaw and pitch (up positive) 1024 to a turn. Touching one
// of the map's ladders (ladders.h) the player climbs it.
void tick(int yaw, int pitch, int forward, int side, bool jump, bool sprint);

// The eye between the last two ticks, a (Q16) of the way from the one before to the last.
void eye_between(int32_t a, int32_t eye[3]);

// The player's origin, the centre of its box (Q16 map units).
void origin(int32_t o[3]);
// Adds vel (Q16 map units a second) to the player's velocity: a blast's push.
void push(const int32_t vel[3]);

// How the player moves, from its next tick on: the game's player_config.h, till the game changes it.
pmove::config & how();

// The player itself, for what moves it besides its own walking (pushers.h).
pmove::player & body();

// What the player climbs besides the map's ladders: none, till the game puts one there (ladders.h).
ladders::pole & pole();

// Whether the last tick had the player on a ladder, or that.
bool on_ladder();

// The player's world: the simulator, the level, the ladders, and the player's body (self). Others share it
// (a game's creatures add their own bodies), through a copy, each with its own
// self. It is made anew as the map begins (init, begin), and never while it is played: placing the
// player only moves its body. generation counts the times, for whoever adds bodies later than that.
walk_player::player_world * world();
uint32_t generation();
// The player's body out of everyone's way, while flying: placed again by the next tick.
void park();

// The walk's check: the scripted player (walk_script.h) from the map's start for n ticks, and a
// hash of the player after each. Every build gives the same hash for the same map (1200 ticks:
// WALK_HASH, which pc/walk_hash.cpp prints, for a device's to be held against).
uint64_t script_hash(int n);

} // namespace walk
