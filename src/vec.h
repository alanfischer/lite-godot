// A place or a way as a game's scripts see it: what Godot's Vector3 is in the C++ tools/gdsub.py
// makes of them (Host::vec), for a host whose floats are thousandths of a metre. In Godot's axes,
// held in Q16 map units; a unit vector is a metre long. Integer only, so every build agrees bit for bit.
#pragma once
#include <stdint.h>

#include "angle.h"
#include "space.h"

namespace space {

struct vec {
	int32_t x = 0, y = 0, z = 0;

	// Of thousandths of a metre, and its parts in them, to the nearest: a part made comes back.
	static constexpr vec make(int32_t x, int32_t y, int32_t z) { return { units(x), units(y), units(z) }; }
	int32_t get_x() const { return thousandths(x); }
	int32_t get_y() const { return thousandths(y); }
	int32_t get_z() const { return thousandths(z); }

	static vec of(const int32_t * v) { return { v[0], v[1], v[2] }; }
	void onto(int32_t v[3]) const { v[0] = x, v[1] = y, v[2] = z; }

	// A metre the way yaw faces (1024 to a turn), across the ground, or looking up by pitch.
	static vec ahead(int yaw) { return { mul(metre, way_x(yaw)), 0, mul(metre, way_z(yaw)) }; }
	static vec ahead(int yaw, int pitch) {
		int32_t q14[3];
		way(yaw, pitch, q14);
		return { mul(metre, q14[0]), mul(metre, q14[1]), mul(metre, q14[2]) };
	}

	vec operator+(const vec & b) const { return { x + b.x, y + b.y, z + b.z }; }
	vec operator-(const vec & b) const { return { x - b.x, y - b.y, z - b.z }; }
	vec operator-() const { return { -x, -y, -z }; }
	// Times k thousandths.
	vec operator*(int32_t k) const { return { scaled(x, k), scaled(y, k), scaled(z, k) }; }

	// Thousandths of a metre, rounded down.
	int32_t length() const { return space::thousandths(space::length(x, y, z)); }
	// A metre long, this way (Godot's length of 1, in a host whose floats are thousandths); none from none.
	vec normalized() const {
		const int64_t l = space::length(x, y, z);
		return l ? vec { part_of(x, l), part_of(y, l), part_of(z, l) } : vec {};
	}
	int32_t distance_to(const vec & b) const { return (*this - b).length(); }

private:
	static constexpr int32_t nearest(int64_t a, int64_t b) { return static_cast<int32_t>((a < 0 ? a - b / 2 : a + b / 2) / b); }
	static constexpr int32_t units(int32_t mm) { return nearest(int64_t(mm) * metre, 1000); }
	static int32_t thousandths(int32_t v) { return nearest(int64_t(v) * 1000, metre); }
	// v * metre / l, by the quick divide where it fits, as within 20 m it does.
	static int32_t part_of(int32_t v, int64_t l) {
		constexpr int32_t units = metre >> 16, most = INT32_MAX / units;
		if (!v)
			return 0;
		return l <= most ? div16_fits(v * units, static_cast<int32_t>(l)) : static_cast<int32_t>(int64_t(v) * metre / l);
	}
	static int32_t scaled(int32_t v, int32_t k) { return static_cast<int32_t>(int64_t(v) * k / 1000); }
};

} // namespace space
