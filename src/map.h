// The map blob written by tools/convert.py, read in place from ROM. Keep in step with it.
// Everything in it is in Godot's axes (x, y up, z: the BSP's -x, z, y), in map units.
#pragma once
#include <stdint.h>
#include <string.h>

namespace map {

enum section_id {
	sec_planes,
	sec_nodes,
	sec_leaves,
	sec_marks,
	sec_faces,
	sec_faceverts,
	sec_verts,
	sec_textures,
	sec_texdata,
	sec_vis,
	sec_palette,
	sec_colormap,
	sec_cameras,
	sec_fog, // count 1 with fog, else 0
	sec_fogmaps, // count: fog levels
	sec_ground, // count 1 with ground (a terrain's heightfield), else 0
	sec_entities, // count: the map's entities, then their brushes, keys and strings
	sec_lights, // count: faces, each a light_map (with convert.py --lightmaps), else 0
	sec_sky, // count 1 with a panorama (convert.py --panorama), else 0: the sky is one colour
	sec_blends, // count: tables of 256 x 256 (face_blend), else 0
	sec_triggers, // count: the nodes of the triggers' tree, then each trigger's entity
	sec_count
};

constexpr uint32_t blob_magic = 0x31424157; // 'WAB1'
constexpr uint32_t blob_version = 15;
constexpr int light_levels = 32;

struct section {
	uint32_t offset, count;
};
struct header {
	uint32_t magic, version;
	section sec[sec_count];
};

struct plane {
	int32_t n[3]; // Q30
	int32_t dist; // Q16 map units
};

struct node { // children: >= 0 node, < 0 leaf ~c
	uint16_t plane;
	int16_t children[2];
	int16_t mins[3], maxs[3];
	uint16_t firstface, numfaces, parent; // parent 0xFFFF at the root
};

struct leaf {
	int16_t contents, parent;
	int16_t mins[3], maxs[3];
	uint16_t firstmark, nummarks;
	int32_t visofs; // byte offset of its PVS row, -1 none
};

struct face {
	uint16_t plane;
	uint8_t side, light; // side 1: faces against the plane
	uint16_t firstvert, numverts, tex, flags; // flags: face_sky and the rest below
	int32_t s[3], soff; // u = s.p + soff: s Q24, soff Q16 texels
	int32_t t[3], toff;
};

constexpr uint16_t face_sky = 1; // the sky: the panorama, or without one, a flat colour, full bright
constexpr uint16_t face_holes = 2; // a "{" texture: texel 0 is see-through
// Mixed with what is behind it: its colour c over d is blends[t][c << 8 | d], t this less 1; 0 for not.
constexpr int face_blend_shift = 4;
constexpr uint16_t face_blend = 15 << face_blend_shift;
constexpr uint16_t face_through = face_holes | face_blend; // what is behind it shows

// A face's lightmap (sec_lights, one per face, then their bytes): w x h luxels, each its light
// level times 8, from offset bytes into the section after the entries. Luxel (0, 0) is at u0,
// v0 in the face's own texel coordinates (as soff and toff, u = s.p + soff), and a texel is su,
// sv luxels (all Q16). w 0: none, the face keeps its one level (face::light).
struct light_map {
	uint32_t offset;
	uint16_t w, h;
	int32_t u0, v0, su, sv;
};

struct texture {
	uint16_t w, h;
	uint8_t wshift, hshift;
	uint16_t pad;
	uint32_t offset;
};

// The sky's picture (tools/sky.py), all the way round: sky_columns to a turn, clockwise from above,
// column 0's left edge towards -z. Row v, from the horizon up, is at a slope (height over distance) s
// with v / sky_rows = s / (s + sky_bend). A row has its first quarter again at its end, so a view, 90
// degrees across, never wraps.
constexpr int sky_columns = 512, sky_rows = 128, sky_stride = sky_columns + sky_columns / 4;
constexpr int sky_bend_halves = 3; // sky_bend, 1.5, in halves
struct sky {
	int32_t drift; // how far it turns, columns a tick of the world's, Q16
	uint8_t index; // the palette index of the sky's one colour (the fog's, if there is fog)
	uint8_t plain; // rows 0 to plain - 1 are all of it
	uint16_t pad;
	uint8_t texels[1]; // sky_rows rows of sky_stride palette indices
};

struct camera {
	int32_t pos[3]; // Q16 map units
	int16_t yaw, pitch; // 1024 to a turn
};

// Fog: none at start, all at end (the far plane). The renderer measures it in 1/z, which is
// linear on screen: a fog value g / z - c, in map units, is bin * 2^bin_bits, bin 0 at end
// and bin `bins` at start; level[bin] is the fog level there, 0 (none) to levels (all fog).
// Fog level f >= 1 uses fogmaps block f - 1: light_levels rows of 256, as the colormap.
struct fog {
	int32_t start, end; // Q16 map units, ahead of the camera
	int32_t g, c, k; // k = g / 7680, for a face's fog value (render.cpp: setup_face)
	uint8_t index, levels, bins, bin_bits; // index: the fog's palette colour
	uint8_t level[1]; // bins + 1 of them
};

// The ground (tools/ground.py): a heightfield drawn by columns into what the BSP leaves undrawn.
// size x size cells, row after row, by z ascending: colour (a palette index, lit) in the low
// byte, height in the high. Cell (c, r) covers x from corner[0] - c cell to one cell less, and
// z from corner[1] + r cell to one cell more: so its (c, r) to (c + 1, r + 1) diagonal, along
// which hop splits a cell, is the one Godot's terrain mesh splits it along. The edge of the grid is
// water, wider than any ray to the far plane. Over water a cell's height is the water's surface
// (base: the lowest height); the floor, which has the seabed there, for walking and swimming, is
// hulls()'.
struct ground {
	int32_t corner[2]; // Q16 map units: x and z. Its columns run along -x, its rows along +z
	int32_t cell; // Q16 map units a cell
	int32_t inv_cell; // cells a map unit, Q24
	int32_t base, step; // Q16 map units: the height of height 0, and of each step up
	int32_t floor_base, floor_step; // the same, for the floor the hulls' grids were grown from
	uint16_t size;
	uint8_t shift; // size = 1 << shift
	uint8_t sky; // the sky's palette index
	uint16_t cells[1]; // size * size of them

	// After the cells: what the walk traces, a grid for each hull (ground_hulls).
	const struct ground_hull * hulls() const;
};

// The floor as a hull walks on it (tools/grow_ground.cpp, with hop-godot's
// hop_heightfield_hull.h): at each point, the highest floor under the hull's footprint centred
// there, so a box's sweep is its centre's sweep over its hull's grid (src/ground_trace.h).
// Hull 0 is the point hull, the floor itself; 1 (and 3, the same footprint) is a player's,
// 2 a large monster's, as in hop_bsp_hull.h's HULL_SIZES. Points are q to a cell, with the
// floor's own points among them; heights are exact, in steps of floor_step / q.
//
// A grid's points cover the floor and the footprint past it; only a rectangle of them holds
// anything but the deepest floor, and only it is stored: height = base + step * v inside it,
// base outside.
inline constexpr int ground_hull_count = 3;
struct ground_hull {
	int32_t origin[2]; // Q16 map units: point (0, 0)'s x and z
	int32_t cell; // Q16 map units between points
	int32_t base, step; // Q16 map units
	int32_t top; // Q16 map units: the highest point
	int32_t half; // Q16 map units: the footprint's half width it was grown for
	uint16_t width, depth; // points
	uint16_t x0, y0, w, d; // the stored rectangle
	uint32_t offset; // of its w * d heights (uint16), from the ground's start
};

inline const ground_hull * ground::hulls() const {
	const uintptr_t end = reinterpret_cast<uintptr_t>(cells + size * size);
	return reinterpret_cast<const ground_hull *>((end + 3) & ~uintptr_t(3));
}

// A blob's ground, or null if it has none.
inline const ground * ground_of(const uint8_t * blob) {
	const header * h = reinterpret_cast<const header *>(blob);
	return h->sec[sec_ground].count ? reinterpret_cast<const ground *>(blob + h->sec[sec_ground].offset) : nullptr;
}

// One of the map's entities, every one it has, with every key as the map's maker wrote it, for the
// game to make of what it will: read them as the map loads, since a key is looked up by its name.
// Where it stands, the way it faces and its piece of the map are worked out already.
struct entity {
	int32_t pos[3]; // Q16 map units: its "origin", 0 without one (most brush entities)
	int16_t yaw; // the way it faces, 1024 to a turn: its "angles" or "angle"
	int16_t model; // the BSP model that is its shape ("model" "*3"), 0 the world itself, -1 none
	uint32_t keys, strings; // from here to its key_values, and to the strings all entities share
	uint16_t num_keys;
	uint16_t brush_at; // to its brush, in words from here; 0 without a model

	// Where its piece of the map is; null without one.
	const struct brush * shape() const;

	// The value of key, or other if it has none. Vectors ("angles", "rendercolor") are as written: in
	// the BSP's axes, in degrees.
	const char * get(const char * key, const char * other = "") const {
		const key_value * kv = pairs();
		const char * text = words();
		for (int i = 0; i < num_keys; i++)
			if (const char * k = text + kv[i].key; *k == *key && strcmp(k, key) == 0) // most differ in their first letter
				return text + kv[i].value;
		return other;
	}
	// Its i-th key, of num_keys, for a game to go through them.
	const char * key(int i) const { return words() + pairs()[i].key; }
	// The same as a whole number, what is after a point dropped; other if it isn't one.
	int32_t number(const char * key, int32_t other = 0) const {
		const char * s = get(key);
		const bool minus = *s == '-';
		s += minus;
		if (*s < '0' || *s > '9')
			return other;
		int32_t n = 0;
		for (; *s >= '0' && *s <= '9' && n < 100000000; s++)
			n = n * 10 + (*s - '0');
		return minus ? -n : n;
	}
	// The same in thousandths, "3.5" 3500, up to a million whole ones.
	int32_t thousandths(const char * key, int32_t other = 0) const {
		const char * s = get(key);
		const bool minus = *s == '-';
		s += minus;
		if (*s != '.' && (*s < '0' || *s > '9'))
			return other;
		int32_t n = 0;
		for (; *s >= '0' && *s <= '9'; s++)
			n = n < 100000 ? n * 10 + (*s - '0') : 1000000;
		n *= 1000;
		if (*s == '.')
			for (int32_t part = 100; *++s >= '0' && *s <= '9'; part /= 10)
				n += (*s - '0') * part;
		return minus ? -n : n;
	}
	bool is(const char * classname) const { return strcmp(get("classname"), classname) == 0; }

	struct key_value {
		uint16_t key, value; // from the start of the strings, each ended by a zero
	};

private:
	const key_value * pairs() const { return reinterpret_cast<const key_value *>(reinterpret_cast<const uint8_t *>(this) + keys); }
	const char * words() const { return reinterpret_cast<const char *>(this) + strings; }
};

// An entity's piece of the map, its BSP model.
struct brush {
	int16_t mins[3], maxs[3]; // whole map units, the entity's "origin" added
	int16_t heads[4]; // the roots of its hulls in the hull blob (hull_blob.h), before that is added
	// The part of the tree its faces are on, not joined to the world's: its root in sec_nodes (below 0: none), and
	// how many there are, less those never seen (convert.py). Its nodes' boxes are its faces'.
	int16_t node;
	uint16_t faces;
	uint16_t convex; // 1: no face of it can hide another, so they go in any order
	uint16_t pad;
};
// Where b is along axis i, off (Q16) from where the map has it: rounded outward.
inline void moved_bound(const brush & b, int i, int32_t off, int16_t & min, int16_t & max) {
	min = static_cast<int16_t>(b.mins[i] + (off >> 16));
	max = static_cast<int16_t>(b.maxs[i] + ((off + 0xFFFF) >> 16));
}
inline const brush * entity::shape() const {
	return brush_at ? reinterpret_cast<const brush *>(reinterpret_cast<const uint8_t *>(this) + 4 * brush_at) : nullptr;
}

// A blob's entities, count of them, in the map's order (the world itself, "worldspawn", first).
inline const entity * entities(const uint8_t * blob, int & count) {
	const header * h = reinterpret_cast<const header *>(blob);
	count = static_cast<int>(h->sec[sec_entities].count);
	return reinterpret_cast<const entity *>(blob + h->sec[sec_entities].offset);
}

// The triggers (triggers.h), those of the map's entities called "trigger_" that have a piece of it, by where it has them: a
// tree of two ways, a trigger at each end, depth first. A node's first child is the next node, and what is past all that is
// below it, for a box that doesn't touch it, is node past. After the nodes, each trigger's entity, a uint16_t each, in
// the map's order.
struct trigger_node {
	int16_t mins[3], maxs[3]; // whole map units, as brush's
	uint16_t past;
	uint16_t trigger; // no_trigger: a node with two below it
};
constexpr uint16_t no_trigger = 0xFFFF;
inline const trigger_node * triggers(const uint8_t * blob, int & count) {
	const header * h = reinterpret_cast<const header *>(blob);
	count = static_cast<int>(h->sec[sec_triggers].count);
	return reinterpret_cast<const trigger_node *>(blob + h->sec[sec_triggers].offset);
}

static_assert(sizeof(plane) == 16, "");
static_assert(sizeof(node) == 24, "");
static_assert(sizeof(leaf) == 24, "");
static_assert(sizeof(face) == 44, "");
static_assert(sizeof(texture) == 12, "");
static_assert(sizeof(camera) == 16, "");
static_assert(sizeof(brush) == 28, "");
static_assert(sizeof(entity) == 28, "");
static_assert(sizeof(ground_hull) == 44, "");
static_assert(sizeof(trigger_node) == 16, "");

} // namespace map
