// The map's ladders, its func_ladder entities, as trigger bodies in the player's simulator: what an
// Area3D is in Godot. What climbing one does is pmove's (pmove.h, ladder_water.gd).
//
// hop::lite's bodies are boxes, so a trigger is its brush's bound, and says only that the player may
// be on the ladder: a panel set across a corner fills little of its bound. The brush's own hulls,
// which hop-godot traces the walls with too, then say whether the player's box touches it (hull 1, as
// GoldSrc asks) and which face it is on (hull 0).
#pragma once
#include <stdint.h>

#include "angle.h"
#include "map.h"
#include "space.h"
#include "walk_player.h"

namespace ladders {

using walk_player::F;

// A ladder thicker than this both ways across, 3 m, is a whole rock face, with no one plane to climb:
// it has no normal, and the player goes where they look.
constexpr int32_t free_climb = 3 * space::metre;

// Something of the game's own that the player climbs from any side, a stalk, a pole: where its foot is, Q16 map units, how tall it
// is, 0 for none, and how far out from its middle it is caught, each way across. It is as good as an Area3D's box, no more: what of
// it stops the player is a body the game adds.
struct pole {
	int32_t foot[3] {}, tall = 0, reach = 0;

	// Whether p's box touches it, and into normal the way from its middle to them, level.
	bool on(const pmove::player & p, F normal[3]) const {
		constexpr int32_t half = 16 << 16, up = pmove::feet_below_origin << 16; // hull 1's
		const int32_t x = p.origin[0].raw - foot[0], y = p.origin[1].raw - foot[1], z = p.origin[2].raw - foot[2];
		const auto within = [](int32_t v, int32_t r) { return v <= r && v >= -r; };
		if (!tall || !within(x, reach + half) || !within(z, reach + half) || y < -up || y > tall + up)
			return false;
		const int64_t away = space::length(x, z);
		normal[0] = away < space::metre / 30 ? F {} : F::from_raw(ratio16(x, away));
		normal[1] = F {};
		normal[2] = away < space::metre / 30 ? F::from_int(1) : F::from_raw(ratio16(z, away));
		return true;
	}
};

class triggers {
public:
	static constexpr int max = 32;

	// The map's, found by their name: once, as it loads.
	void find(const uint8_t * map) {
		count_ = 0;
		int n;
		const map::entity * e = map::entities(map, n);
		for (int i = 0; i < n && count_ < max; i++)
			if (e[i].shape() && e[i].is("func_ladder"))
				ladder_[count_++] = &e[i];
	}

	// Into world's simulator, once each time it is made. Those past WALK_BODIES are left out.
	void add(walk_player::player_world & world) {
		for (int i = 0; i < count_; i++) {
			const map::brush & e = *ladder_[i]->shape();
			F middle[3], half[3];
			for (int k = 0; k < 3; k++) {
				middle[k] = F::from_raw((e.mins[k] + e.maxs[k]) * (1 << 15));
				half[k] = F::from_raw((e.maxs[k] - e.mins[k]) * (1 << 15));
			}
			body_[i] = world.sim->add_body(hop::rounded_box<F>::box(lite_world::to_metres(half)), lite_world::to_metres(middle),
			    F {}, hop::body_static | hop::body_trigger);
		}
	}

	// Whether the player p, world's own body, is on one, and into normal the way out of the face climbed.
	// normal is left as it was where that can't be told, from right in the ladder's middle, and is
	// zero off it. hulls: the map's four.
	bool on(walk_player::player_world & world, const pmove::player & p, const hopbsp::hull<F> * hulls, F normal[3]) const {
		for (int i = 0; i < count_; i++) {
			const map::entity & e = *ladder_[i];
			if (!body_[i] || !world.sim->overlaps(body_[i], world.self))
				continue;
			F at[3];
			for (int k = 0; k < 3; k++)
				at[k] = p.origin[k] - F::from_raw(e.pos[k]);
			if (hopbsp::hull_point_contents(hulls[1], e.shape()->heads[1], at) != hop_bsp::CONTENTS_SOLID)
				continue;
			face(e, hulls[0], at, normal);
			return true;
		}
		normal[0] = normal[1] = normal[2] = F {};
		return false;
	}

private:
	walk_player::sim_t::solid_ptr body_[max] {};
	const map::entity * ladder_[max] {};
	int count_ = 0;

	// The face a level line from the player to the ladder's middle comes in by: traced from outside, since
	// the player is mostly inside. at: the player, before e's origin is added. func_ladder.gd's rule in
	// Wizard Wars.
	static void face(const map::entity & e, hopbsp::hull<F> hull, const F at[3], F normal[3]) {
		const map::brush & b = *e.shape();
		int32_t lo[3], hi[3], middle[3]; // Q16
		for (int k = 0; k < 3; k++) {
			lo[k] = b.mins[k] * 65536 - e.pos[k];
			hi[k] = b.maxs[k] * 65536 - e.pos[k];
			middle[k] = lo[k] / 2 + hi[k] / 2;
		}
		const int32_t wide = hi[0] - lo[0], deep = hi[2] - lo[2];
		if ((wide < deep ? wide : deep) > free_climb)
			return;
		const int32_t x = at[0].raw - middle[0], z = at[2].raw - middle[2];
		const int64_t away = space::length(x, z);
		if (away < space::metre / 100)
			return;
		const F outside = F::from_raw(wide + deep);
		const F dx = F::from_raw(ratio16(x, away)) * outside, dz = F::from_raw(ratio16(z, away)) * outside;
		// At the height of the player's middle, or if a panel that leans or steps isn't there, at its waist.
		const int32_t edge = 2 << 16;
		const int32_t chest = at[1].raw < lo[1] + edge ? lo[1] + edge : at[1].raw > hi[1] - edge ? hi[1] - edge : at[1].raw;
		hull.root = b.heads[0];
		for (const int32_t y : { chest, middle[1] }) {
			const F to[3] = { F::from_raw(middle[0]), F::from_raw(y), F::from_raw(middle[2]) };
			const F from[3] = { to[0] + dx, to[1], to[2] + dz };
			// hopbsp::hull_sweep, for a point in a hull of clipnodes, which all of these are: the walk has
			// that one already, and hull_sweep brings the other three with it, 7 KB.
			hopbsp::hull_trace<F> tr;
			hopbsp::recursive_hull_check_in<true, false>(hull, hull.root, F {}, F::from_int(1), from, to, hopbsp::BLOCK_SOLID, tr, hopbsp::sweep_skin<F> {});
			if (tr.hit) {
				pmove::detail::copy(normal, tr.normal);
				return;
			}
		}
	}
};

} // namespace ladders
