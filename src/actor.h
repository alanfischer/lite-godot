// Someone in the world, as a game's shared scripts see and move them: the twin of addons/lite/actor.gd, which
// is the same host in Godot. gdsub (tools/gdsub.py) makes a class of a creature's script over this one:
//
//   struct darkling : darkling::Darkling<darkling_host> { ... };   // darkling_host adds to actor::actor
//                                                                  // what the script leaves abstract
//
// Every function and variable a script can reach is as actor.gd's of the same name. What only the
// game knows (who there is) it asks of World, the game's own, which knows them by its own Node: someone, or
// nobody ({}), with == and !=.
//
//   node player()
//   bool here(node), attacks(node)         there and alive; hurting whoever touches them
//   int32_t kind_of(node)                  -1 for nobody
//   space::vec place_of(node)              their feet
//   void hurt(node, int32_t amount, node by)
//   int touching(node me, node * out, int most)   whoever me stands against now
//   bool crowded(node me)                  someone near enough to me to be stood on (mover.h's)
//   bool clear_line(vec, vec)
//   space::dice & dice()
//
// and of Look, how the script's animations are drawn: static int sheet_anim(int anim), the sprite sheet's number for
// it, and static uint32_t once_ms(int anim), how long it lasts played once.
//
// The script's floats are thousandths: metres as millimetres, seconds as milliseconds. Integer only.
#pragma once
#include <stdint.h>

#include "angle.h"
#include "mover.h"
#include "space.h"
#include "sprites.h"
#include "vec.h"

namespace actor {

// Whether someone stands near me, for mover::move: one type for every Look, so that a game has one copy of move.
template <class World, class Node> struct crowd {
	const World * world;
	Node me;
	bool operator()() const { return world->crowded(me); }
};

template <class World, class Node, class Look> struct actor {
	using real = int32_t;
	using vec = space::vec;
	using node = Node;
	static constexpr real lit(double v) { return static_cast<real>(v * 1000 + (v < 0 ? -0.5 : 0.5)); }

	// The game's side: who this is, whether they are on this map, how they are drawn.
	World * world = nullptr;
	node me {};
	bool there = false;
	int sheet = -1;
	vec was; // global_position at the tick before, to draw them between
	int yaw = 0; // the way they face, 1024 to a turn, Q8 (yaw >> 8 is the renderer's)
	mover::body physical;
	int32_t anim = 0; // the script's
	uint32_t anim_ms = 0;
	bool once = false; // it plays once

	// What the script reads and writes.
	vec global_position; // the feet
	vec velocity; // a second
	bool visible = true;
	bool on_floor = false;
	bool solid = true;
	bool weightless = false;

	void move(real dt) {
		if (!solid)
			return;
		int32_t feet[3], vel[3];
		global_position.onto(feet);
		velocity.onto(vel);
		mover::move(physical, feet, vel, static_cast<uint32_t>(dt), !weightless, &on_floor, &walled_, crowd<World, Node> { world, me });
		global_position = vec::of(feet);
		velocity = vec::of(vel);
	}
	bool on_wall() const { return walled_; }
	// As many as are asked after at once; found anew by each touched().
	static constexpr int most_touched = 4;
	int32_t touched() { return solid ? world->touching(me, touched_, most_touched) : 0; }
	node touched_at(int32_t i) const { return touched_[i]; }
	void turn_toward(const vec & way, real rate, real dt) {
		const int64_t x = way.x >> 8, z = way.z >> 8;
		if (x * x + z * z >= int64_t(space::metre >> 8) * (space::metre >> 8) / 10000) // 0.01 m
			space::turn(yaw, yaw_of(way.x, way.z), int64_t(rate) * dt / 1000, 1);
	}
	vec facing() const { return { space::mul(space::metre, space::way_x(yaw >> 8)), 0, space::mul(space::metre, space::way_z(yaw >> 8)) }; }

	bool here(node who) const { return world->here(who); }
	node player() const { return world->player(); }
	vec place_of(node who) const { return world->place_of(who); }
	int32_t kind_of(node who) const { return world->kind_of(who); }
	bool attacks(node who) const { return world->attacks(who); }
	void hurt(node who, real amount) { world->hurt(who, amount, me); }
	bool clear_line(const vec & from, const vec & to) const { return world->clear_line(from, to); }

	void animate(int32_t a) {
		if (a != anim || once)
			play(a, false);
	}
	void animate_once(int32_t a) { play(a, true); }
	bool animation_over() const { return once && anim_ms >= Look::once_ms(anim); }
	real animation_time() const { return static_cast<real>(anim_ms); }
	void leave() { there = false; }

	static vec flat(const vec & v) { return { v.x, 0, v.z }; }
	real random(real from, real to) { return world->dice().roll(from, to); }

	// Its sprite's column now.
	int column() const { return sprites::column_of(sheet, Look::sheet_anim(anim), anim_ms, once); }

private:
	node touched_[most_touched] {};
	bool walled_ = false;

	void play(int32_t a, bool play_once) {
		anim = a;
		once = play_once;
		anim_ms = 0;
	}
};

// A tick of a script's class on an actor: its tick(), and out of everyone's way if it isn't solid
// after it. Its animation goes on by anim_ms, or by dt_ms if it isn't given.
template <class Script> void tick(Script & a, uint32_t dt_ms, uint32_t anim_ms) {
	a.anim_ms += anim_ms;
	a.tick(static_cast<int32_t>(dt_ms));
	if (!a.solid)
		mover::park(a.physical);
}
template <class Script> void tick(Script & a, uint32_t dt_ms) { tick(a, dt_ms, dt_ms); }

} // namespace actor
