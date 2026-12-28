// The level as hop::lite sees it: the BSP's hulls and, if it has one, its ground, as one
// hop::lite::traceable. A lite simulator made with HasTraceable sweeps its bodies against this as
// well as against each other, so creatures, arrows and the player meet the walls, the terrain
// and one another through the same simulator.
//
// The traceables are hop-godot's (src/hop_bsp_lite_traceable.h, hop_heightfield_lite_traceable.h,
// and hop_lite_level.h, which makes one of the two, and says how they meet lite's rules). This is
// the engine's part: the map's hulls, its ground read in place from the ROM (ground_trace.h), the
// level's bound, and its scale, 40 units to the metre.
//
// Integer arithmetic throughout, so the GBA and the PC agree bit for bit.
#pragma once
#include <stdint.h>
#include <string.h>

#include <hop/lite.h>
#include <hop_bsp_lite_traceable.h>
#include <hop_heightfield_lite_traceable.h>
#include <hop_lite_level.h>

#include "brushes.h"
#include "ground_trace.h"
#include "map.h"

namespace lite_world {

using F = hop::fixed16;
using vec = hop::vec3<F>;

static_assert(hopbsp::up_axis == 1, "the native builds use Godot's axes, y up: build with -DHOPBSP_UP=1 -DPMOVE_UP=1");

inline constexpr int32_t units_per_metre = 40;
using units = hopbsp::lite_units<units_per_metre>;

// Metres to map units: exact. In range to ±819 m, past any map.
inline F to_units(F m) { return units::to_units(m); }
inline void to_units(const vec & m, F u[3]) { units::to_units(m, u); }
// Map units to metres, to the nearest raw.
inline F to_metres(F u) { return units::to_metres(u); }
inline vec to_metres(const F u[3]) { return units::to_metres(u); }

// The level's bound in map units, for level's constructor: the BSP's root node, and the
// ground's grid.
inline void bound_of(const uint8_t * blob, const map::ground * g, F mins[3], F maxs[3]) {
	map::header h;
	memcpy(&h, blob, sizeof h);
	map::node root;
	memcpy(&root, blob + h.sec[map::sec_nodes].offset, sizeof root);
	for (int i = 0; i < 3; ++i) {
		mins[i] = F::from_int(root.mins[i] - 64);
		maxs[i] = F::from_int(root.maxs[i] + 64);
	}
	if (g) {
		const int32_t span = g->cell * g->size;
		const int32_t lo[2] = { g->corner[0] - span, g->corner[1] }; // its columns run along -x
		for (int k = 0; k < 2; ++k) {
			const int i = 2 * k; // x, z
			if (F::from_raw(lo[k]) < mins[i])
				mins[i] = F::from_raw(lo[k]);
			if (F::from_raw(lo[k] + span) > maxs[i])
				maxs[i] = F::from_raw(lo[k] + span);
		}
		if (F::from_raw(g->floor_base - (64 << 16)) < mins[1])
			mins[1] = F::from_raw(g->floor_base - (64 << 16));
	}
}

// The ground's grids, one a hull, read in place from the blob.
struct ground_grids {
	const map::ground * g = nullptr;
	ground_trace::field grid(int hull) const { return ground_trace::field_of(*g, hull); }
};

using map_traceable = hopbsp::bsp_lite_traceable<units_per_metre>;
using ground_traceable = hopbsp::heightfield_lite_traceable<ground_trace::heights, ground_grids, units_per_metre>;

// The map's hulls, and those of its brush entities (brushes.h) that are solid, each where it stands: hulls of the same
// blob, from their own roots, so the same trace, moved by where the entity is. As lite_level takes it.
class map_and_brushes {
public:
	using move = hopbsp::lite_move<units_per_metre>;
	using hit = hop::lite::trace_hit<F>;

	map_and_brushes(const hopbsp::hull<F> * hulls, const F mins[3], const F maxs[3]) : map_(hulls, mins, maxs), one_(one_hulls_, mins, maxs) {
		for (int i = 0; i < 4; ++i)
			one_hulls_[i] = hulls[i];
	}
	void name(uintptr_t map, uintptr_t brush) {
		map_.user_id = map;
		one_.user_id = brush;
	}

	bool trace(hit & result, const move & m) {
		bool inside = map_.trace(result, m);
		if (!brushes::now.count)
			return inside;
		// The box the move sweeps, whole units, with two more round it: a hull can be that much wider than its mover.
		int16_t lo[3], hi[3];
		for (int i = 0; i < 3; ++i) {
			const F a = m.a[i] < m.b[i] ? m.a[i] : m.b[i], b = m.a[i] < m.b[i] ? m.b[i] : m.a[i];
			lo[i] = whole(((a.raw - m.e[i].raw) >> 16) - 2);
			hi[i] = whole(((b.raw + m.e[i].raw) >> 16) + 3);
		}
		for (const brushes::one * b = brushes::now.list, * const end = b + brushes::now.count; b < end; ++b)
			if (b->solid && b->mins[0] <= hi[0] && b->maxs[0] >= lo[0] && b->mins[2] <= hi[2] && b->maxs[2] >= lo[2] && b->mins[1] <= hi[1] &&
			    b->maxs[1] >= lo[1])
				inside |= meet(result, m, *b);
		return inside;
	}
	void trace_segment(hit & result, const hop::segment<F> & seg) {
		result = hit {};
		trace(result, move(hop::rounded_box<F> {}, seg));
	}
	bool liquid_at(const F u[3]) const { return map_.liquid_at(u); }
	// Whether a player whose box's centre is at u is inside b, solid or not just now.
	bool holds(const brushes::one & b, const F u[3]) const {
		constexpr int beyond[3] = { 16 + 3, 36 + 3, 16 + 3 }; // hull 1's halves, and as much more as trace() allows
		for (int i = 0; i < 3; ++i)
			if (const int at = u[i].raw >> 16; at < b.mins[i] - beyond[i] || at > b.maxs[i] + beyond[i])
				return false;
		const F in[3] = { u[0] - F::from_raw(b.at[0]), u[1] - F::from_raw(b.at[1]), u[2] - F::from_raw(b.at[2]) };
		return hopbsp::hull_point_contents(one_hulls_[1], b.shape->heads[1], in) == hop_bsp::CONTENTS_SOLID;
	}

private:
	map_traceable map_;
	hopbsp::hull<F> one_hulls_[4]; // the entity's being traced
	map_traceable one_;

	static int16_t whole(int32_t v) { return static_cast<int16_t>(v < -32768 ? -32768 : v > 32767 ? 32767 : v); }

	// What m meets of b, if that is before result, by lite_level's rules for its two.
	bool meet(hit & result, move m, const brushes::one & b) {
		const F rn[3] = { result.normal.x, result.normal.y, result.normal.z };
		const bool sunk = result.hit && result.time == F {} && result.depth > F {};
		const bool push_only = sunk && hopbsp::lite_into(m.d, rn) >= F {};
		if (sunk && !push_only)
			return false;
		for (int i = 0; i < 4; ++i)
			one_hulls_[i].root = b.shape->heads[i];
		for (int i = 0; i < 3; ++i) {
			m.a[i] -= F::from_raw(b.at[i]);
			m.b[i] -= F::from_raw(b.at[i]);
		}
		hit s;
		const bool inside = one_.trace(s, m);
		const F sn[3] = { s.normal.x, s.normal.y, s.normal.z };
		if (push_only ? inside || s.hit
		              : inside || (s.hit && (!result.hit || s.time < result.time ||
		                                     (s.time == result.time && hopbsp::lite_into(m.d, sn) < hopbsp::lite_into(m.d, rn)))))
			result = s;
		return inside;
	}
};

// The map's hulls, its brush entities' and, if it has one, its ground, as one traceable.
class level : public hopbsp::lite_level<map_and_brushes, ground_traceable, units_per_metre> {
public:
	// What a hit's user_id names.
	static constexpr uintptr_t hit_map = 1;
	static constexpr uintptr_t hit_ground = 2;
	static constexpr uintptr_t hit_brush = 3;

	// hulls: the map's four (hulls::load_hulls). ground: the map's, or null. mins, maxs: the
	// level's bound in map units (bound_of), for the world's cull.
	level(const hopbsp::hull<F> * hulls, const map::ground * ground, const F mins[3], const F maxs[3])
	    : lite_level(&map_, ground ? &ground_ : nullptr, mins, maxs), grids_ { ground }, map_(hulls, mins, maxs),
	      ground_(ground_grids { ground }, ground ? ground_trace::water_level(*ground) : F {}, mins, maxs) {
		map_.name(hit_map, hit_brush);
		ground_.user_id = hit_ground;
	}

	// Is a point's way from a to b (map units) clear of both? What a trace_segment would say, but
	// the ground asked by sight_line, which is far quicker along a long line.
	bool clear(const F a[3], const F b[3]) {
		const F d[3] = { b[0] - a[0], b[1] - a[1], b[2] - a[2] };
		hop::segment<F> seg;
		seg.origin = to_metres(a);
		seg.direction = to_metres(d);
		hop::lite::trace_hit<F> hit;
		const ground_trace::sight s = grids_.g ? ground_trace::sight_line(grids_.grid(0), a, b) : ground_trace::sight::unsure;
		if (s == ground_trace::sight::blocked)
			return false;
		if (s == ground_trace::sight::clear)
			map_.trace_segment(hit, seg);
		else
			trace_segment(hit, seg);
		return !hit.hit;
	}

	bool holds(const brushes::one & b, const F u[3]) const { return map_.holds(b, u); }

	level(const level &) = delete; // it points at its own parts
	level & operator=(const level &) = delete;

private:
	ground_grids grids_;
	map_and_brushes map_;
	ground_traceable ground_;
};

} // namespace lite_world
