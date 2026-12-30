// The map's brush entities: the pieces of it that are entities of their own (GoldSrc's func_wall, func_door,
// func_illusionary). Each stands where the game puts it, and is seen or not, solid or not, as it says:
// the renderer (render.cpp) draws it there and the level (lite_world.h) traces against it there. All of
// them can move, none can turn. Nothing here says when a door opens: that is the game's.
//
// Which there are is the map's: every one that is seen (convert.py leaves out what never is) or solid.
// A trigger is neither: a game reads it from map::entities.
#pragma once
#include <stdint.h>
#include <string.h>

#include "map.h"
#include "sections.h"

// How many a map can have. The rest aren't there (left_out).
#ifndef MAX_BRUSHES
#define MAX_BRUSHES 64
#endif

namespace brushes {

inline constexpr int max = MAX_BRUSHES;
static_assert(max < 255, "render.cpp has an index in a byte");

struct one {
	const map::entity * is;
	const map::brush * shape;
	int32_t at[3]; // Q16 map units, what its model is moved by: its entity's "origin", till move()
	int16_t mins[3], maxs[3]; // its bound there, whole map units, rounded outward
	int16_t step[3]; // how far this tick has moved it, in 1/256 units, for the frames between two ticks: draw_between
	bool shown, solid;
	bool moved; // since the renderer last looked
};

struct state {
	one list[max];
	int count, left_out;
};
inline state now EWRAM_INLINE(brushes);

// The one that is entity e, or null.
inline one * of_entity(const map::entity * e) {
	for (int i = 0; i < now.count; i++)
		if (now.list[i].is == e)
			return &now.list[i];
	return nullptr;
}

// Puts b at off (Q16 map units) from where the map has it, at once: it isn't seen on its way.
inline void put(one & b, const int32_t off[3]) {
	bool same = true;
	for (int i = 0; i < 3; i++) {
		const int32_t to = b.is->pos[i] + off[i];
		same = same && to == b.at[i];
		b.at[i] = to;
		b.mins[i] = static_cast<int16_t>(b.shape->mins[i] + (off[i] >> 16));
		b.maxs[i] = static_cast<int16_t>(b.shape->maxs[i] + ((off[i] + 0xFFFF) >> 16));
	}
	b.moved = b.moved || !same;
}
// The same, as something that slides there in this tick.
inline void move(one & b, const int32_t off[3]) {
	int32_t step[3];
	bool far = false;
	for (int i = 0; i < 3; i++) {
		step[i] = b.step[i] + ((b.is->pos[i] + off[i] - b.at[i]) >> 8);
		far = far || step[i] != static_cast<int16_t>(step[i]);
	}
	put(b, off);
	for (int i = 0; i < 3; i++)
		b.step[i] = far ? int16_t {} : static_cast<int16_t>(step[i]);
}

// A tick begins: what slid in the last one stands where it got to.
inline void begin_tick() {
	for (int k = 0; k < now.count; k++) {
		one & b = now.list[k];
		if (b.step[0] | b.step[1] | b.step[2]) {
			b.step[0] = b.step[1] = b.step[2] = 0;
			b.moved = true; // it was drawn on its way
		}
	}
}
// For a frame a (Q16) of the way from the last tick but one to the last: what slides drawn as far on its way (back 1),
// and after it put where it is again (back -1). The player's eye is as far on its own, so a lift stays under it.
inline void draw_between(int32_t a, int back) {
	for (int k = 0; k < now.count; k++) {
		one & b = now.list[k];
		if (!(b.step[0] | b.step[1] | b.step[2]))
			continue;
		int32_t off[3];
		for (int i = 0; i < 3; i++)
			off[i] = b.at[i] - b.is->pos[i] - back * static_cast<int32_t>((int64_t(b.step[i]) * (65536 - a)) >> 8);
		put(b, off);
		b.moved = back > 0;
	}
}

// Both at once, as a func_wall_toggle is.
inline void show(one & b, bool on) { b.shown = b.solid = on; }

// Whether an entity stands in the way, by its class: a func_ that isn't one to walk through.
inline bool stands(const map::entity & e) {
	const char * name = e.get("classname");
	if (strncmp(name, "func_", 5) != 0)
		return false;
	static constexpr const char * walked_through[] = { "illusionary", "ladder", "water", "buyzone", "bomb_target", "hostage_rescue",
		"nogrenades", "tankcontrols", "traincontrols", "mortar_field" };
	for (const char * through : walked_through)
		if (strcmp(name + 5, through) == 0)
			return false;
	return true;
}

// The map's, as it begins: once as it loads. Both the renderer and the walk ask, whichever a build has.
COLD_INLINE(brushes) inline void find(const uint8_t * map) {
	now.count = now.left_out = 0;
	int n;
	const map::entity * e = map::entities(map, n);
	for (int i = 0; i < n; i++) {
		const map::brush * shape = e[i].shape();
		if (!shape || e[i].model <= 0)
			continue;
		const bool solid = stands(e[i]);
		if (!solid && !shape->faces)
			continue;
		if (now.count == max) {
			now.left_out++;
			continue;
		}
		one & b = now.list[now.count++];
		const one was = b;
		b = one {};
		b.is = &e[i];
		b.shape = shape;
		const int32_t here[3] = {};
		put(b, here);
		// A round of the same map begins again: what stands where it was last drawn hasn't moved.
		b.moved = was.is != b.is || was.moved || (was.step[0] | was.step[1] | was.step[2]) || memcmp(was.at, b.at, sizeof b.at) != 0;
		b.shown = shape->faces != 0;
		b.solid = solid;
		if (e[i].is("func_wall_toggle") && (e[i].number("spawnflags") & 1)) // starts off
			show(b, false);
	}
}

// Whether nothing in box b hides any of box a from eye, so that a can be drawn first (whole map units): a side of one
// parts them, and eye is on a's side of it.
inline bool before(const int32_t eye[3], const int32_t a_mins[3], const int32_t a_maxs[3], const int32_t b_mins[3], const int32_t b_maxs[3]) {
	for (int i = 0; i < 3; i++)
		if ((a_maxs[i] <= b_mins[i] && eye[i] <= b_mins[i]) || (a_mins[i] >= b_maxs[i] && eye[i] >= b_maxs[i]))
			return true;
	return false;
}

} // namespace brushes
