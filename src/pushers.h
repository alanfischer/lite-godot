// What moving brush entities (brushes.h: a door, a lift, a train) do to the bodies pmove moves, by GoldSrc's rules
// (SV_PushMove): who stands on one goes with it, who is in its way is pushed out of it, and if someone can't be,
// for a wall or a floor, it doesn't move and nobody does.
#pragma once
#include <stdint.h>

#include "brushes.h"
#include "walk_player.h"

namespace pushers {

struct pushed {
	pmove::player * body; // null: nobody
	walk_player::player_world * world; // as it sees it
};

// Whether p stands on b.
inline bool rides(const pushed & p, const brushes::one & b) {
	using pmove::F;
	if (!p.body->on_ground || !b.solid)
		return false;
	F under[3];
	pmove::detail::copy(under, p.body->origin);
	under[1] = under[1] - F::from_int(2); // as far as pmove looks for its floor
	return p.world->level->holds(b, under);
}

// Slides b to off (Q16 map units) from where the map has it, and who that moves. Below 0; or which of who is in its way and
// can't be moved, and then all is as it was.
template <int N> int push(brushes::one & b, const int32_t off[3], const pushed (&who)[N]) {
	using pmove::F;
	int32_t was[3];
	F by[3], from[N][3];
	bool riding[N] = {}, went[N] = {};
	for (int k = 0; k < 3; k++) {
		was[k] = b.at[k] - b.is->pos[k];
		by[k] = F::from_raw(off[k] - was[k]);
	}
	for (int i = 0; i < N; i++)
		riding[i] = who[i].body && rides(who[i], b);
	brushes::move(b, off);
	if (!b.solid)
		return -1;
	for (int i = 0; i < N; i++) {
		if (!who[i].body || (!riding[i] && !who[i].world->level->holds(b, who[i].body->origin)))
			continue;
		pmove::player & p = *who[i].body;
		pmove::detail::copy(from[i], p.origin);
		went[i] = true;
		b.solid = false; // it goes with it, not against it
		pmove::carry(p, by, *who[i].world);
		b.solid = true;
		if (who[i].world->level->holds(b, p.origin)) {
			for (int k = 0; k <= i; k++)
				if (went[k]) {
					pmove::detail::copy(who[k].body->origin, from[k]);
					who[k].world->place(*who[k].body);
				}
			brushes::move(b, was);
			return i;
		}
		who[i].world->place(p);
	}
	return -1;
}

} // namespace pushers
