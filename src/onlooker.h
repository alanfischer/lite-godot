// What a game's shared scripts see of everyone else, whatever they are themselves: the part actor.h and thing.h have in
// common, as addons/lite/actor.gd and thing.gd do. It asks World, the game's own, which knows everyone by its own Node:
// someone, or nobody ({}), with == and !=.
//
//   node player()
//   bool here(node)                        there and alive
//   space::vec place_of(node)              their feet
//   int32_t others()                       how many actors there could be
//   node other(int32_t i)                  number i, there or not
//
// The script's floats are thousandths: metres as millimetres, seconds as milliseconds.
#pragma once
#include <stdint.h>

#include "vec.h"

template <class World, class Node> struct onlooker {
	using real = int32_t;
	using vec = space::vec;
	using node = Node;
	static constexpr real lit(double v) { return static_cast<real>(v * 1000 + (v < 0 ? -0.5 : 0.5)); }

	World * world = nullptr;

	node player() const { return world->player(); }
	bool here(node who) const { return world->here(who); }
	vec place_of(node who) const { return world->place_of(who); }
	int32_t others() const { return world->others(); }
	node other(int32_t i) const { return world->other(i); }
};
