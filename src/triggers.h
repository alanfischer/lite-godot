// The map's triggers: the pieces of it that are neither seen nor solid but notice who is in them (GoldSrc's trigger_hurt,
// trigger_multiple). A game asks which of them a box touches, and what that does is the game's.
//
// A map can have hundreds, so they are in a tree, made by convert.py and read in place: by where the map has each. Any
// can be moved (move()): one that is stands on a short list, with its box where it is now, and the tree's word on it is
// not taken; put back, it is the tree's again. So nothing is rebuilt, and only those that have moved take room.
//
// They go by number, 0 to count() - 1, in the map's order.
#pragma once
#include <stdint.h>
#include <string.h>

#include "map.h"
#include "sections.h"

namespace triggers {

inline constexpr int max = 256, max_moved = 16;

struct box {
	int16_t mins[3], maxs[3]; // whole map units
};

// Some of them.
struct set {
	uint32_t bits[max / 32] = {};

	bool has(int k) const { return bits[k >> 5] >> (k & 31) & 1; }
	void add(const set & more) {
		for (int w = 0; w < max / 32; w++)
			bits[w] |= more.bits[w];
	}
	void put(int k, bool in) { bits[k >> 5] = (bits[k >> 5] & ~(1u << (k & 31))) | static_cast<uint32_t>(in) << (k & 31); }
	// Each, in the map's order.
	template <class Each> void each(Each what) const {
		for (int w = 0; w < max / 32; w++)
			for (uint32_t left = bits[w]; left; left &= left - 1)
				what(w * 32 + __builtin_ctz(left));
	}
};

struct state {
	const map::trigger_node * tree;
	const uint16_t * which; // each one's entity
	const map::entity * entities;
	int nodes, count, left_out;
	int num_moved, no_room; // no_room: times one was to be moved and the list was full
	uint32_t changes; // goes up as any of them moves, and with each map: for what is kept of an answer
	struct {
		uint16_t number;
		box at;
	} moved[max_moved];
};
inline state now EWRAM_INLINE(triggers);

// The map's, each where the map has it: as it begins.
COLD_INLINE(triggers) inline void find(const uint8_t * map) {
	const uint32_t changes = now.changes + 1;
	now = state {};
	now.changes = changes;
	int n;
	now.entities = map::entities(map, n);
	now.tree = map::triggers(map, now.nodes);
	const int all = (now.nodes + 1) / 2; // a tree of two ways
	now.which = reinterpret_cast<const uint16_t *>(now.tree + now.nodes);
	now.count = all < max ? all : max;
	now.left_out = all - now.count;
}

inline int count() { return now.count; }
// The times there was no room for one: in the map, or to move.
inline int left_out() { return now.left_out + now.no_room; }
inline const map::entity & at(int k) { return now.entities[now.which[k]]; }
// Entity e's number, or -1.
inline int number_of(const map::entity * e) {
	const int which = static_cast<int>(e - now.entities);
	int k = 0;
	for (int past = now.count; k < past;) { // they are in the map's order
		const int mid = (k + past) / 2;
		if (now.which[mid] < which)
			k = mid + 1;
		else
			past = mid;
	}
	return k < now.count && now.which[k] == which ? k : -1;
}

// Its place on the list of those moved, or -1.
inline int moved_at(int k) {
	for (int i = 0; i < now.num_moved; i++)
		if (now.moved[i].number == k)
			return i;
	return -1;
}
// Where it is now.
inline box box_of(int k) {
	if (const int i = moved_at(k); i >= 0)
		return now.moved[i].at;
	const map::brush & b = *at(k).shape();
	return { { b.mins[0], b.mins[1], b.mins[2] }, { b.maxs[0], b.maxs[1], b.maxs[2] } };
}

// Puts it at off (Q16 map units) from where the map has it. False, and it stays where it is, if too many have moved.
inline bool move(int k, const int32_t off[3]) {
	now.changes++;
	int i = moved_at(k);
	if (!(off[0] | off[1] | off[2])) {
		if (i >= 0)
			now.moved[i] = now.moved[--now.num_moved];
		return true;
	}
	if (i < 0) {
		if (now.num_moved == max_moved) {
			now.no_room++;
			return false;
		}
		i = now.num_moved++;
		now.moved[i].number = static_cast<uint16_t>(k);
	}
	const map::brush & b = *at(k).shape();
	for (int a = 0; a < 3; a++)
		map::moved_bound(b, a, off[a], now.moved[i].at.mins[a], now.moved[i].at.maxs[a]);
	return true;
}

// Adds to found those that box lo to hi (whole map units) touches, a side against a side included.
PHYSICS_INLINE(triggers) inline void touching(const int32_t lo[3], const int32_t hi[3], set & found) {
	const auto touches = [&](const int16_t mins[3], const int16_t maxs[3]) {
		return hi[0] >= mins[0] && lo[0] <= maxs[0] && hi[2] >= mins[2] && lo[2] <= maxs[2] && hi[1] >= mins[1] && lo[1] <= maxs[1];
	};
	for (int n = 0; n < now.nodes;) {
		const map::trigger_node & nd = now.tree[n];
		if (!touches(nd.mins, nd.maxs)) {
			n = nd.past;
			continue;
		}
		n++;
		if (nd.trigger < now.count && moved_at(nd.trigger) < 0)
			found.put(nd.trigger, true);
	}
	for (int i = 0; i < now.num_moved; i++)
		if (touches(now.moved[i].at.mins, now.moved[i].at.maxs))
			found.put(now.moved[i].number, true);
}

} // namespace triggers
