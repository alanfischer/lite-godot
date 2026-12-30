// Something lying, thrown or in flight, as a game's shared scripts see it: the twin of addons/lite/thing.gd, as actor.h
// is of actor.gd. A game's host for such a script extends this, and adds place(), where the thing is, and what the
// script leaves abstract.
//
// It asks World what onlooker.h does, and:
//
//   bool in_open(node)                     there, alive and solid: something can hit them
//   void hurt(node, int32_t amount, node by)
#pragma once
#include <stdint.h>

#include "onlooker.h"

namespace thing {

template <class World, class Node> struct thing : onlooker<World, Node> {
	bool in_open(Node who) const { return this->world->in_open(who); }
	void hurt(Node who, int32_t amount, Node by) { this->world->hurt(who, amount, by); }
};

} // namespace thing
