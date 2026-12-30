// See render.h. On the GBA this whole file is ARM code in IWRAM (see gba.ld and the Makefile).
//
// Fixed-point conventions:
//   world positions        Q16 map units (int32), y up, as Godot
//   plane normals          Q30
//   camera basis           Q14 (from the sine table)
//   view-space positions   Q16, x right, y down, z forward
//
// The view is 120 pixels wide (or, with RENDER_WIDE, 240) with a 90 degree horizontal field of
// view (fx = width / 2), and h rows with a vertical focal length fy: 120 for square pixels at
// full height, 60 when each row is shown twice. ky = 240 / fy, and kx = 480 / width.
//
// Texturing. For a pixel (x, y), let r' = (kx x - (240 - kx / 2), ky (y + 1/2 - h/2), 240): the
// view ray through the pixel's centre, scaled by 240 so that it is integer (4x - 238 at 120
// columns). For the face's plane n.p = d
// in view space, with d > 0, a texture coordinate u = s.p + u0 at that pixel is
//
//     u = Pu / Q,   Pu = d (s.r') + u0 (n.r'),   Q = n.r'
//
// and Pu and Q are both linear in x and y, so each is a few adds per pixel step. Spans divide
// (with a reciprocal table) every seg_len pixels and step u and v linearly in between. Faces whose
// depth hardly varies skip all that: see "affine faces" below.
//
// Light. Each face has one light level, a colormap row. With RENDER_LIGHT (the fx-CG50's build)
// and a map converted with --lightmaps, a face with a lightmap is lit by it instead: at each
// segment's ends the light is read from the lightmap (bilinear) at the texel there, and stepped
// across the segment with u and v, each pixel taking its own colormap row.

#include "render.h"

#include <stddef.h>
#include <string.h>

#include "brushes.h"
#include "ground.h"
#include "map.h"
#include "sections.h"
#include "tables.h"

#define NOINLINE __attribute__((noinline))

#ifndef SEG_SHIFT
#define SEG_SHIFT 4
#endif
// On the GBA the hot loops are ARM (gba/face_arm.s, texture_arm.s, span_arm.s and walk_arm.s), the same to the bit as
// the C here, which is for every other machine.
#if defined(__arm__) && (SEG_SHIFT != 4 || defined(RENDER_DEPTH) || defined(RENDER_LIGHT) || defined(RENDER_WIDE))
#error "SEG_SHIFT, RENDER_DEPTH, RENDER_LIGHT and RENDER_WIDE are in the C loops only"
#endif

namespace renderer {

#ifdef RENDER_WIDE
int width = 120;
#endif

#ifdef RENDER_DEPTH
uint16_t zbuf[max_cells];
static bool depth_on; // this frame: the map has ground or sprites are wanted, so the BSP keeps depth
static bool depth_wanted; // keep_depth()
#else
alignas(4) uint8_t near_w[(max_rows + 3) / 4 * near_stride] EWRAM_BSS;
uint8_t far_w EWRAM_BSS;
static bool near_on; // this frame: the map has ground
#endif

frame_stats stats EWRAM_BSS;
bool profile = false;
COLD static uint32_t no_clock() { return 0; }
uint32_t (*clock)() = no_clock;
void (*leaf_reached)(int l) EWRAM_BSS; // set by whoever marks leaves (watch_leaf)
static uint32_t prof_last;
// Charge the time since the last tick to bucket b.
#define TICK(b) \
	do { \
		if (profile_built && profile) { \
			uint32_t now_ = clock(); \
			stats.cycles[b] += now_ - prof_last; \
			prof_last = now_; \
		} \
	} while (0)

namespace {

// Counts one more of the frame's field, but for the GBA, where nothing reads them and each is slow memory twice.
#if defined(__arm__) && !defined(RENDER_PROFILE)
#define TALLY(field) ((void)0)
#else
#define TALLY(field) (stats.field++)
#endif

#ifdef MAP_LIMITS // these, for a build with its maps in it (the GBA's)
#include MAP_LIMITS
#else
// Sized for every Wizard Wars map (the largest, ww_varrock, has 10,174 nodes and 6,616 leaves).
constexpr int max_faces = 16384;
constexpr int max_nodes = 10240;
constexpr int max_leaves = 8192;
constexpr int max_textures = 1024;
constexpr int max_links = 1024; // a brush entity in a leaf, or sprites in one
constexpr int max_pieces = 2048, max_piece_verts = 5120; // of brush entities, cut to their leaves
constexpr int max_kept = 128, kept_bytes = 8192; // see-through faces in a frame, and their undrawn runs
#endif
constexpr int vcache_size = 4096; // transformed vertices, by index modulo this: a power of two
constexpr int max_gaps = 12; // undrawn runs a scanline can hold
// Vertices of a face after clipping: each of the six clip planes adds at most one to a convex
// face, so the converter keeps faces to max_poly - 6 (MAX_FACE_VERTS in tools/convert.py).
constexpr int max_poly = 17;
constexpr int32_t near_z = near_plane; // near plane, map units
constexpr int seg_len = 1 << SEG_SHIFT; // pixels between exact texture coordinates

const map::header * hdr;
const map::plane * planes;
const map::node * nodes;
const map::leaf * leaves;
const uint16_t * marks;
const map::face * faces;
#ifdef RENDER_LIGHT
const map::light_map * lightmaps; // one per face, or null: the map has none
const uint8_t * light_bytes;
bool light_on = true; // set_lighting
#endif
const uint16_t * faceverts;
const int32_t * verts;
const map::texture * textures;
const uint8_t * texdata;
const uint8_t * vis;
// Read once a frame or less: in EWRAM, leaving IWRAM to the hot code and data.
const uint16_t * pal EWRAM_BSS;
const map::camera * cams EWRAM_BSS;
int num_cams EWRAM_BSS;
int num_nodes, num_leaves, num_faces, num_verts;

// View.
int vh = max_rows; // rows drawn
int fy = 120, cy = 80, ky = 2; // vertical focal length, centre row, 240 / fy
int cb = 80; // rows below the centre row: vh - cy (not vh / 2 when the horizon is sheared)

// The colormap's rows, by light. On the GBA the ones most faces are lit by (init) are in VRAM, which reads
// as fast as IWRAM: ten rows fit after each of mode 4's two pages, in the 2,560 bytes the screen never shows.
// The few other faces read theirs from the cartridge. Elsewhere all of them are together.
#ifdef __arm__
constexpr int fast_rows = 20;
inline uint8_t * fast_row(int k) { return reinterpret_cast<uint8_t *>(k < 10 ? 0x06009600 + k * 256 : 0x06013600 + (k - 10) * 256); }
#else
constexpr int fast_rows = map::light_levels;
uint8_t colormap[fast_rows * 256] IWRAM_DATA;
inline uint8_t * fast_row(int k) { return colormap + k * 256; }
#endif
const uint8_t * light_row[map::light_levels] EWRAM_BSS;

// The sky. With a panorama (map::sky), each view row shows one row of it (sky_v), and each view column a
// column of it (sky_col) that many past the view's left edge (sky_u): a lookup a pixel. That is exact
// down the middle of the view, and along the horizon in a level view, as it always is on a map with
// ground. Elsewhere it is near: off to the sides, the sky higher up sits a little low.
const map::sky * panorama EWRAM_BSS; // null: the sky is one colour
uint8_t sky_col[max_width];
uint8_t sky_v[max_rows] EWRAM_BSS;
int sky_u EWRAM_BSS;
uint32_t sky_time EWRAM_BSS;
int sky_v_cy EWRAM_BSS, sky_v_sp EWRAM_BSS; // the horizon and the pitch sky_v is for
uint8_t flat_sky[map::sky_columns / 4] EWRAM_BSS; // without a panorama, every row's

// Fog (map::fog), if the map has it: a far plane at its end, where it is all fog, and from its
// start, colormaps seen through more and more fog (in ROM). Without fog, far_z and fog_start_z
// are past everything.
constexpr int max_fog_bins = 64;
const uint8_t * fogmaps;
int32_t far_z = INT32_MAX, fog_start_z = INT32_MAX; // Q16 view z
int32_t fog_g, fog_c, fog_k;
int fog_bins, fog_bin_bits;
uint8_t fog_index; // what is past the far plane, and anything else nothing covers
int fog_levels = 0; // levels of fog, the last all fog
uint8_t fog_bin_level[max_fog_bins + 1];
int32_t recip_tab[257] IWRAM_DATA;
int32_t inv_len[seg_len] IWRAM_DATA; // 65536 / n

// Per frame. A byte a stamp keeps big maps' stamps small; each is cleared when its count comes round.
uint8_t frame;
uint8_t leaf_frame[max_leaves] EWRAM_BSS;
uint8_t node_frame[max_nodes] EWRAM_BSS;
uint8_t vis_frame; // leaf_frame's and node_frame's stamp: a new one when the camera's leaf changes
int vis_leaf EWRAM_BSS; // the leaf they are marked for, -1 none
uint8_t face_frame[max_faces] EWRAM_BSS;
#ifndef RENDER_DEPTH
// The depth of its first vertex past which each face is not drawn, in 16 map units, 255 never: where,
// even at its nearest, its longest side is under speck_halves half pixels, or its next longest (sides
// along the axes) under hair_halves. Far off, a wooden tower is a hundred such faces, each most of a face's work for a pixel or none.
#ifndef SPECK_HALVES
#define SPECK_HALVES 8
#endif
constexpr int speck_halves = SPECK_HALVES, hair_halves = 2, gone_bits = 4;
uint8_t face_gone[max_faces] EWRAM_BSS;
#endif
// Bit n: node n is worth an occlusion test. A test costs a few hundred cycles and nearly always
// fails, so only nodes with enough faces below them to repay it are tested.
#ifndef OCC_MIN_FACES
#define OCC_MIN_FACES 32
#endif
uint8_t occ_worth[max_nodes / 8] EWRAM_BSS;
// Bit n: node n is due one. What is in sight mostly stays so: a node found not hidden is let be till its turn comes round, an
// eighth of them each frame. One found hidden is tested each time.
uint8_t occ_due[max_nodes / 8] EWRAM_BSS;
constexpr int occ_turns = 8;
uint8_t leaf_watch[max_leaves / 8] EWRAM_BSS; // bit l: something is linked to leaf l, so call leaf_here when the walk reaches it

// A vertex transformed this frame. A map can have more vertices than the cache has room for
// (ww_chasm has 15,853), so each slot holds whichever vertex last used it.
struct view_vert {
	int32_t x, y, z; // view space, Q16
	uint8_t out; // outside which clip planes
	uint8_t frame;
	uint16_t id; // the vertex
	int32_t sx, sy; // screen, Q16: valid when out == 0
};
view_vert vcache[vcache_size] EWRAM_BSS;

int32_t cam[3]; // Q16
int32_t cR[3], cD[3], cF[3]; // Q14 right, down, forward
int32_t cam_view[3]; // the camera in view space, Q16
int view_yaw EWRAM_BSS;
int32_t aR[3], aD[3], aF[3]; // |basis|, to bound a box's extent in view space

// Coverage: per scanline, the sorted runs not yet drawn. n == line_full once the row is done.
constexpr uint8_t line_full = 0xFF;
struct scanline {
	uint8_t n;
	uint8_t s[max_gaps], e[max_gaps];
};
scanline lines[max_rows] IWRAM_ROWS;
int lines_left;

// A face's edges per row, those that go down and those that go up: the first pixel column at or right of the edge,
// 0 to width.
uint8_t edges[2][max_rows];
static_assert(max_width <= 255);
pixel * fb;

// ---------------------------------------------------------------------------------------------

// 1/x for 0 < x < 2^31, as r / 2^sh with r in [2^30, 2^31).
inline int32_t recip(uint32_t x, int * sh) {
	int n = 0;
	if (x < (1u << 15)) {
		x <<= 16;
		n += 16;
	}
	if (x < (1u << 23)) {
		x <<= 8;
		n += 8;
	}
	if (x < (1u << 27)) {
		x <<= 4;
		n += 4;
	}
	if (x < (1u << 29)) {
		x <<= 2;
		n += 2;
	}
	if (x < (1u << 30)) {
		x <<= 1;
		n += 1;
	}
	uint32_t i = (x >> 22) - 256;
	uint32_t f = (x >> 8) & 0x3FFF;
	int32_t a = recip_tab[i], b = recip_tab[i + 1];
	*sh = 61 - n;
	return a - static_cast<int32_t>((static_cast<uint64_t>(static_cast<uint32_t>(a - b)) * f) >> 14);
}

// recip out of line, for where it is not hot (a clip, an occlusion test, a face's setup): one
// copy of it there leaves IWRAM room.
NOINLINE int32_t recip_call(uint32_t x, int * sh) { return recip(x, sh); }

inline int64_t shift_right(int64_t v, int s) { return s >= 0 ? v >> s : v << -s; }

inline int bitlen64(uint64_t v) {
	int n = 0;
	if (v >> 32) {
		v >>= 32;
		n += 32;
	}
	if (v >> 16) {
		v >>= 16;
		n += 16;
	}
	if (v >> 8) {
		v >>= 8;
		n += 8;
	}
	if (v >> 4) {
		v >>= 4;
		n += 4;
	}
	if (v >> 2) {
		v >>= 2;
		n += 2;
	}
	if (v >> 1) {
		v >>= 1;
		n += 1;
	}
	return n + static_cast<int>(v);
}

// a x + b y + c, wrapping (the total fits in int32 even when a term does not).
inline int32_t lin(int32_t a, int x, int32_t b, int y, int32_t c) {
	return static_cast<int32_t>(static_cast<uint32_t>(a) * static_cast<uint32_t>(x) +
	                            static_cast<uint32_t>(b) * static_cast<uint32_t>(y) + static_cast<uint32_t>(c));
}

inline int32_t sinq(int a) { return sin_q14[a & 1023]; }
inline int32_t cosq(int a) { return sin_q14[(a & 1023) + 256]; }

inline int32_t dot_q14(const int32_t * a, const int32_t * b, int shift) {
	return static_cast<int32_t>(
	    (static_cast<int64_t>(a[0]) * b[0] + static_cast<int64_t>(a[1]) * b[1] + static_cast<int64_t>(a[2]) * b[2]) >>
	    shift);
}

// ---------------------------------------------------------------------------------------------
// Faces

// How a face draws: perspective spans, or affine (texture coordinates linear in screen space);
// either with one colormap, or with mode_fog, as many as the fog's levels along each span.
constexpr uint8_t mode_persp = 0, mode_affine = 1, mode_fog = 2;
constexpr uint8_t mode_sky = 4; // or as the panorama is where it stands
constexpr uint8_t mode_through = 8; // with either: what is behind shows through (map::face_through)

// Where the face being drawn is on screen.
struct face_shape {
	int32_t xmin, ymin, xmax, ymax; // Q16
	int ys, ye; // the rows it has pixels' middles in
	int y; // the first of them open under its bounds
	int first; // or a later one, before which it shows in none
	int n; // vertices, in sv and pv
};
#ifndef __arm__ // face_consts has it
face_shape shape;
#endif

struct active_face {
	const map::face * f;
	bool ready;
	uint8_t mode;
	uint8_t level; // the fog level of the whole face, unless mode_fog
	// Affine: u(x, y) = au x + bu y + cu, Q16 texels; duv is au and av packed.
	int32_t au, bu, cu, av, bv, cv;
	uint32_t duv;
	// Gradients: value at (x, y) = A x + B y + C.
	int32_t qa, qb, qc;
	int32_t ua, ub, uc, va, vb, vc;
	int ushift, vshift; // extra shift turning Pu * recip(Q) into Q16 texels
	const uint8_t * tex;
	const uint8_t * cmap;
	int32_t fa, fb, fc; // mode_fog: the fog value at (x, y), fa x + fb y + fc
#ifdef RENDER_DEPTH
	// The depth (see render.h) at (x, y), times 256: wa x + wb y + wc.
	int32_t wa, wb;
	int64_t wc;
#else
	bool flat; // flat_size or less: setup_flat
	int near_row; // from this row on, there can be ground nearer than some of it
#endif
#ifdef RENDER_LIGHT
	const map::light_map * lm; // its lightmap, or null: cmap is its one row
	int32_t ubase, vbase; // u and v here are the texel coordinates less these (Q16, wrapped)
#endif
};

active_face cur;

// Colormap rows for fog level `level` (0: none) at light `light`.
inline const uint8_t * cmap_for(int level, int light) {
	return level ? fogmaps + ((level - 1) * map::light_levels + light) * 256 : light_row[light];
}

// The fog level for a fog value, g / z - c in steps of 2^fog_bin_bits. A face's depths and a
// span's pixels both come here, so they agree.
inline int fog_level(int32_t v) {
	int b = v >> fog_bin_bits;
	return fog_bin_level[b < 0 ? 0 : b > fog_bins ? fog_bins : b];
}

// The high word of a b: a b / 2^32.
inline int32_t mul_hi(int32_t a, int32_t b) { return static_cast<int32_t>((static_cast<int64_t>(a) * b) >> 32); }

// The fog level at view depth z (Q16, at least near_z, so sh >= 48): g 2^16 / z - c, with
// 1 / z = r / 2^sh.
COLD int fog_level_z(int32_t z) {
	int sh;
	int32_t r = recip_call(static_cast<uint32_t>(z), &sh);
	return fog_level((mul_hi(fog_g, r) >> (sh - 48)) - fog_c);
}

// r'.x is ray_kx() x - ray_x0(): (x + 1/2 - width / 2) / (width / 2), times 240.
inline int ray_kx() { return 480 / width; }
inline int ray_x0() { return 240 - 240 / width; }
// The horizontal focal length, in columns.
inline int focal_x() { return width / 2; }

// r'.y at row 0.
inline int ray_y0() { return ky / 2 - ky * cy; } // ky (1/2 - cy); ky is even

// The face's plane in view space, for F.qa, qb, qc (see "Texturing" above), with n' = -n in
// view space in np, Q21. Returns d' = n.cam - d, Q16, which is > 0 for a face we can see.
inline int32_t face_plane(active_face & F, int32_t * np) {
	const map::face & f = *F.f;
	const map::plane & p = planes[f.plane];
	// World plane, oriented the way the face points.
	int32_t nw[3] = { p.n[0], p.n[1], p.n[2] };
	int32_t dw = p.dist;
	if (f.side) {
		nw[0] = -nw[0];
		nw[1] = -nw[1];
		nw[2] = -nw[2];
		dw = -dw;
	}
	int32_t dp = dot_q14(nw, cam, 30) - dw;
	np[0] = -dot_q14(nw, cR, 23);
	np[1] = -dot_q14(nw, cD, 23);
	np[2] = -dot_q14(nw, cF, 23);
	F.qa = ray_kx() * np[0];
	F.qb = ky * np[1];
	F.qc = -ray_x0() * np[0] + ray_y0() * np[1] + 240 * np[2];
	return dp < 1 ? 1 : dp;
}

// mode_fog: the fog value g / z - c on screen, fa x + fb y + fc. As 1 / z = Q / (7680 dp)
// (Q as qa, qb, qc), it is Q k / dp - c, with k = g / 7680 (under 2^17); and as 1 / dp is
// r / 2^sh, k / dp is m / 2^(sh - 17) with m = k r >> 17, under 2^31. With sh - 17 under 32 (dp
// under 4 units: the camera all but in the face's plane, so seeing it edge on), the face takes
// its far end's fog throughout instead.
//
// over_z: 7680 k / z (k under 2^17) over the plane of F at dp, as out[0] x + out[1] y + out[2];
// false if edge on.
NOINLINE bool over_z(const active_face & F, int32_t dp, uint32_t k, int32_t (&out)[3]) {
	int sh;
	const int32_t r = recip_call(static_cast<uint32_t>(dp), &sh);
	const int32_t m = static_cast<int32_t>((static_cast<uint64_t>(k) * static_cast<uint32_t>(r)) >> 17);
	const int s = sh - 17 - 32;
	if (s < 0)
		return false;
	out[0] = mul_hi(F.qa, m) >> s;
	out[1] = mul_hi(F.qb, m) >> s;
	out[2] = mul_hi(F.qc, m) >> s;
	return true;
}

COLD void setup_fog(active_face & F, int32_t dp) {
	int32_t p[3];
	if (!over_z(F, dp, fog_k, p)) {
		F.mode &= ~mode_fog;
		return;
	}
	F.fa = p[0];
	F.fb = p[1];
	F.fc = p[2] - fog_c;
}

// The same for an affine face, which has no use for its plane otherwise.
COLD void setup_fog_affine(active_face & F) {
	int32_t np[3];
	setup_fog(F, face_plane(F, np));
}

#ifdef RENDER_LIGHT
// The face's lightmap, if it has one, and where its texel coordinates wrap: the spans' u and v
// (Q16) are the face's own less ubase and vbase.
COLD void setup_light(active_face & F) {
	const map::face & f = *F.f;
	F.lm = light_on && lightmaps && lightmaps[&f - faces].w ? &lightmaps[&f - faces] : nullptr;
	if (!F.lm)
		return;
	constexpr uint32_t repeat = (64u << 16) - 1; // as setup_face wraps u0
	F.ubase = static_cast<int32_t>(static_cast<uint32_t>(dot_q14(f.s, cam, 24) + f.soff) & ~repeat);
	F.vbase = static_cast<int32_t>(static_cast<uint32_t>(dot_q14(f.t, cam, 24) + f.toff) & ~repeat);
}
#endif

#ifdef RENDER_DEPTH
// The face's depth gradients. As 1 / z = Q / (7680 dp) (see setup_fog), depth_k / z times 256
// is Q depth_k 256 / (7680 dp). Its own copy of the plane: setup_face rescales F's q gradients.
COLD void setup_depth(active_face & F) {
	active_face T;
	T.f = F.f;
	int32_t np[3];
	const int64_t den = 7680 * static_cast<int64_t>(face_plane(T, np));
	F.wa = static_cast<int32_t>((static_cast<int64_t>(T.qa) * depth_k * 256) / den);
	F.wb = static_cast<int32_t>((static_cast<int64_t>(T.qb) * depth_k * 256) / den);
	F.wc = (static_cast<int64_t>(T.qc) * depth_k * 256) / den;
}

// The depths of [x0, x1) of row y, clamped to 16 bits: at the near plane's edge a pixel's
// centre can be a little nearer than the clipped polygon's vertices.
NOINLINE void write_depth(const active_face & F, int y, int x0, int x1) {
	int32_t w = static_cast<int32_t>(static_cast<int64_t>(F.wa) * x0 + static_cast<int64_t>(F.wb) * y + F.wc);
	uint16_t * d = zbuf + y * width + x0;
	for (int n = x1 - x0; n > 0; n--, w += F.wa) {
		int32_t v = w >> 8;
		*d++ = static_cast<uint16_t>(v < 0 ? 0 : v > 65535 ? 65535 : v);
	}
}
#else
// The face write_near last wrote: near_k / z at (x, y) is p[0] x + p[1] y + p[2], Q12; edge on, it
// counts as near.
struct near_face_of {
	const map::face * f; // null: none yet this frame
	int32_t p[3];
} near_face;

NOINLINE void setup_near(const map::face * f) {
	active_face T;
	T.f = near_face.f = f;
	int32_t np[3];
	const int32_t dp = face_plane(T, np);
	if (!over_z(T, dp, (near_k << 12) / 7680, near_face.p)) {
		near_face.p[0] = near_face.p[1] = 0;
		near_face.p[2] = 255 << 12;
	}
}

// near_w's cells for [x0, x1) of row y, which the ground can reach (active_face::near_row).
NOINLINE void write_near(const map::face * f, int y, int x0, int x1) {
	if (near_face.f != f)
		setup_near(f);
	const int32_t a = near_face.p[0];
	int32_t w = lin(a, x0, near_face.p[1], y, near_face.p[2]) + (1 << 12);
	uint8_t * d = near_w + (y >> 2) * near_stride + (x0 >> 2);
	uint8_t * const end = near_w + (y >> 2) * near_stride + ((x1 - 1) >> 2) + 1;
	int low = far_w;
	for (; d < end; d++, w += 4 * a) {
		const int v = w < 1 << 12 ? 1 : w >= 255 << 12 ? 255 : w >> 12;
		*d = static_cast<uint8_t>(v);
		low = v < low ? v : low;
	}
	far_w = static_cast<uint8_t>(low);
}
#endif

// The gradients of a face in perspective, qa to vc and the shifts. Returns face_plane's d'.
#ifdef __arm__
extern "C" int32_t persp_gradients(active_face & F); // texture_arm.s
#else
NOINLINE int32_t persp_gradients(active_face & F) {
	const map::face & f = *F.f;
	int32_t np[3];
	int32_t dp = face_plane(F, np);
	const int ry0 = ray_y0();
	const int x0 = (shape.xmin >> 16) - 1, x1 = (shape.xmax >> 16) + 1;
	for (int axis = 0; axis < 2; axis++) {
		const int32_t * s = axis ? f.t : f.s;
		int32_t off = axis ? f.toff : f.soff;
		// s in view space (Q24), and u at the camera (Q16), wrapped to one 64-texel repeat.
		int32_t sv[3] = { dot_q14(s, cR, 14), dot_q14(s, cD, 14), dot_q14(s, cF, 14) };
		int32_t u0 = static_cast<int32_t>(static_cast<uint32_t>(dot_q14(s, cam, 24) + off) & ((64u << 16) - 1));
		// Pu coefficients per axis of r', Q32.
		int64_t k[3];
		for (int i = 0; i < 3; i++)
			k[i] = (static_cast<int64_t>(dp) * sv[i] + ((static_cast<int64_t>(u0) * np[i]) << 3)) >> 8;
		int64_t A = ray_kx() * k[0], B = ky * k[1], C = -ray_x0() * k[0] + ry0 * k[1] + 240 * k[2];
		// Scale into int32 with headroom over the face's screen bounds.
		uint64_t m = 0;
		for (int c = 0; c < 4; c++) {
			int64_t v = A * (c & 1 ? x1 : x0) + B * (c & 2 ? shape.ye : shape.ys) + C;
			uint64_t av = static_cast<uint64_t>(v < 0 ? -v : v);
			if (av > m)
				m = av;
		}
		int su = bitlen64(m) - 29;
		int32_t a = static_cast<int32_t>(shift_right(A, su)), b = static_cast<int32_t>(shift_right(B, su)),
		        c = static_cast<int32_t>(shift_right(C, su));
		// U16 = Pu_int * 2^(su+5) / Q_int.
		if (axis) {
			F.va = a;
			F.vb = b;
			F.vc = c;
			F.vshift = su + 5;
		} else {
			F.ua = a;
			F.ub = b;
			F.uc = c;
			F.ushift = su + 5;
		}
	}
	return dp;
}
#endif

#ifdef __arm__
WARM const uint8_t * texture_at(int t);
#else
inline const uint8_t * texture_at(int t) { return texdata + textures[t].offset; }
#endif

// The face's texture, and its colormap row.
inline void setup_texture(active_face & F) {
	const map::face & f = *F.f;
	F.tex = texture_at(f.tex);
#ifdef RENDER_LIGHT
	setup_light(F);
	F.cmap = cmap_for(F.level, F.lm ? 0 : f.light);
#else
	F.cmap = cmap_for(F.level, f.light);
#endif
	F.ready = true;
	TALLY(faces_drawn);
}

inline void setup_face(active_face & F) {
	const int32_t dp = persp_gradients(F);
	setup_texture(F);
	if (F.mode & mode_fog)
		setup_fog(F, dp);
}

inline int32_t tex_coord(int32_t p, int32_t r, int sh, int extra) {
	int64_t v = static_cast<int64_t>(p) * r;
	int s = sh - extra;
	if (s >= 32) // in practice always (32 to 41): the high word alone
		return static_cast<int32_t>(v >> 32) >> (s - 32);
	return static_cast<int32_t>(shift_right(v, s));
}

// Texture coordinates packed in one register: u in the high half and v in the low, each as
// 6.10 fixed point over a 64-texel repeat. One add steps both; a carry out of v nudges u by
// 1/1024 of a texel, which is invisible.
inline uint32_t pack_uv(int32_t u16, int32_t v16) {
	return (static_cast<uint32_t>(u16 >> 6) << 16) | (static_cast<uint32_t>(v16 >> 6) & 0xFFFF);
}
inline uint32_t pack_step(int32_t du16, int32_t dv16) {
	return (static_cast<uint32_t>(du16 >> 6) << 16) + static_cast<uint32_t>(dv16 >> 6);
}

// The row mask is in a register (texmask, hidden from the optimiser), so that ARM can mask and
// shift in one instruction: and r, mask, uv, lsr #4.
#define TEXEL(uv) tex[(((uv) >> 4) & texmask) | ((uv) >> 26)]
#define TEXMASK \
	uint32_t texmask = 0xFC0; \
	asm("" : "+r"(texmask))
#define PIXEL(i) \
	{ \
		uint32_t c = cm[TEXEL(uv)]; \
		put(dst[i], c); \
		uv += duv; \
	}

// n (> 0) pixels from dst, unrolled: Duff's device into a 16-pixel body. The first pass
// through the body does the n % 16 odd pixels (or all 16). PIXELS_OF draws each with PX(i).
#define PIXELS(n) PIXELS_OF(n, PIXEL)
#define PIXELS_OF(n, PIXEL) \
	do { \
		int iters_ = ((n) + 15) >> 4; \
		int k_ = (n) & 15; \
		if (k_) \
			dst += k_ - 16; \
		switch (k_) { \
			do { \
			case 0: \
				PIXEL(0) \
			case 15: \
				PIXEL(1) \
			case 14: \
				PIXEL(2) \
			case 13: \
				PIXEL(3) \
			case 12: \
				PIXEL(4) \
			case 11: \
				PIXEL(5) \
			case 10: \
				PIXEL(6) \
			case 9: \
				PIXEL(7) \
			case 8: \
				PIXEL(8) \
			case 7: \
				PIXEL(9) \
			case 6: \
				PIXEL(10) \
			case 5: \
				PIXEL(11) \
			case 4: \
				PIXEL(12) \
			case 3: \
				PIXEL(13) \
			case 2: \
				PIXEL(14) \
			case 1: \
				PIXEL(15) \
				dst += 16; \
			} while (--iters_ > 0); \
		} \
	} while (0)

#ifdef __arm__
// The same span in ARM, and a face's rows whole (span_arm.s): it leaves to the C below, which then lives in ROM, a span
// with a depth or a shift out of the ordinary (none on the test maps).
extern "C" void span_arm(active_face * F, int y, int x0, int x1);
extern "C" void rows_arm(active_face * F, int y, int ye);
#define SPAN_C COLD
#else
#define SPAN_C NOINLINE
#endif

// u and v (Q16 texels) at the ends of a perspective span's nseg segments from x0, n pixels: at
// x0 + k seg_len, and the last at x0 + n.
NOINLINE void seg_coords(const active_face & F, int y, int x0, int n, int nseg, int32_t * us, int32_t * vs) {
	int32_t q = lin(F.qa, x0, F.qb, y, F.qc);
	int32_t pu = lin(F.ua, x0, F.ub, y, F.uc);
	int32_t pv = lin(F.va, x0, F.vb, y, F.vc);
	const int32_t qa = static_cast<int32_t>(static_cast<uint32_t>(F.qa) << SEG_SHIFT),
	              ua = static_cast<int32_t>(static_cast<uint32_t>(F.ua) << SEG_SHIFT),
	              va = static_cast<int32_t>(static_cast<uint32_t>(F.va) << SEG_SHIFT);
	const int ush = F.ushift, vsh = F.vshift;
	const int rem = n - (nseg - 1) * seg_len;
	for (int k = 0;; k++) {
		int sh;
		int32_t r = recip(q > 0 ? static_cast<uint32_t>(q) : 1u, &sh);
		us[k] = tex_coord(pu, r, sh, ush);
		vs[k] = tex_coord(pv, r, sh, vsh);
		if (k == nseg)
			break;
		if (k + 1 < nseg) {
			q = lin(qa, 1, 0, 0, q);
			pu = lin(ua, 1, 0, 0, pu);
			pv = lin(va, 1, 0, 0, pv);
		} else {
			q = lin(F.qa, rem, 0, 0, q);
			pu = lin(F.ua, rem, 0, 0, pu);
			pv = lin(F.va, rem, 0, 0, pv);
		}
	}
}

SPAN_C void draw_span_c(active_face & F, int y, int x0, int x1) {
	const int n = x1 - x0;
	const int nseg = (n + seg_len - 1) >> SEG_SHIFT;
	pixel * dst = fb + y * width + x0;
	const uint8_t * tex = F.tex;
	const uint8_t * cm = F.cmap;
	TEXMASK;
	if (F.qa == 0) { // one depth all along (a floor's row): u and v are linear
		const int32_t q = lin(F.qb, y, 0, 0, F.qc);
		int sh;
		const int32_t r = recip(q > 0 ? static_cast<uint32_t>(q) : 1u, &sh);
		uint32_t uv = pack_uv(tex_coord(lin(F.ua, x0, F.ub, y, F.uc), r, sh, F.ushift),
		                      tex_coord(lin(F.va, x0, F.vb, y, F.vc), r, sh, F.vshift));
		const uint32_t duv = pack_step(tex_coord(F.ua, r, sh, F.ushift), tex_coord(F.va, r, sh, F.vshift));
		PIXELS(n);
		return;
	}
	int32_t us[max_width / seg_len + 2], vs[max_width / seg_len + 2];
	seg_coords(F, y, x0, n, nseg, us, vs);
	int left = n;
	for (int k = 0; k < nseg; k++) {
		uint32_t uv = pack_uv(us[k], vs[k]);
		uint32_t duv;
		int len;
		if (left >= seg_len) {
			len = seg_len;
			duv = pack_step((us[k + 1] - us[k]) >> SEG_SHIFT, (vs[k + 1] - vs[k]) >> SEG_SHIFT);
		} else {
			len = left;
			int32_t inv = inv_len[left];
			duv = pack_step(static_cast<int32_t>((static_cast<int64_t>(us[k + 1] - us[k]) * inv) >> 16),
			                static_cast<int32_t>((static_cast<int64_t>(vs[k + 1] - vs[k]) * inv) >> 16));
		}
		left -= len;
		PIXELS(len);
	}
}

#ifdef __arm__
inline void draw_span(active_face & F, int y, int x0, int x1) { span_arm(&F, y, x0, x1); }
inline void draw_span_affine(active_face & F, int y, int x0, int x1) { span_arm(&F, y, x0, x1); }
#else
#define draw_span draw_span_c
NOINLINE void draw_span_affine(const active_face & F, int y, int x0, int x1);
#endif

#ifdef RENDER_LIGHT
// The light at u, v (Q16 texels, as the spans have them), bilinear between the four luxels round
// it: its level, Q8 (its colormap row << 8, and a fraction).
inline int32_t light_at(const active_face & F, int32_t u, int32_t v) {
	const map::light_map & m = *F.lm;
	int32_t lu = static_cast<int32_t>((static_cast<int64_t>(u + F.ubase - m.u0) * m.su) >> 16);
	int32_t lv = static_cast<int32_t>((static_cast<int64_t>(v + F.vbase - m.v0) * m.sv) >> 16);
	const int32_t umax = (m.w - 1) << 16, vmax = (m.h - 1) << 16;
	lu = lu < 0 ? 0 : lu > umax ? umax : lu;
	lv = lv < 0 ? 0 : lv > vmax ? vmax : lv;
	const int iu = lu >> 16, iv = lv >> 16;
	const int32_t fu = (lu >> 8) & 0xFF, fv = (lv >> 8) & 0xFF;
	const uint8_t * p = light_bytes + m.offset + iv * m.w + iu;
	const int right = iu + 1 < m.w ? 1 : 0, down = iv + 1 < m.h ? m.w : 0;
	const int32_t top = (p[0] << 8) + (p[right] - p[0]) * fu; // Q8 bytes
	const int32_t bottom = (p[down] << 8) + (p[down + right] - p[down]) * fu;
	return ((top << 8) + (bottom - top) * fv) >> 11; // Q16 bytes, 8 to a level: Q8 levels
}

// A span of a face with a lightmap, perspective or affine: u, v and the light at each segment's
// ends, stepped across it; each pixel takes the colormap row of its light (cmap is row 0).
NOINLINE void draw_span_lit(const active_face & F, int y, int x0, int x1) {
	const int n = x1 - x0;
	const int nseg = (n + seg_len - 1) >> SEG_SHIFT;
	int32_t us[max_width / seg_len + 2], vs[max_width / seg_len + 2], ls[max_width / seg_len + 2];
	if (F.mode & mode_affine)
		for (int k = 0; k <= nseg; k++) {
			const int x = k < nseg ? x0 + k * seg_len : x1;
			us[k] = lin(F.au, x, F.bu, y, F.cu);
			vs[k] = lin(F.av, x, F.bv, y, F.cv);
		}
	else
		seg_coords(F, y, x0, n, nseg, us, vs);
	for (int k = 0; k <= nseg; k++)
		ls[k] = light_at(F, us[k], vs[k]);
	pixel * dst = fb + y * width + x0;
	const uint8_t * tex = F.tex;
	const uint8_t * cm = F.cmap;
	TEXMASK;
	int left = n;
	for (int k = 0; k < nseg; k++) {
		const int len = left >= seg_len ? seg_len : left;
		uint32_t duv;
		int32_t dl;
		if (len == seg_len) {
			duv = pack_step((us[k + 1] - us[k]) >> SEG_SHIFT, (vs[k + 1] - vs[k]) >> SEG_SHIFT);
			dl = (ls[k + 1] - ls[k]) >> SEG_SHIFT;
		} else {
			const int32_t inv = inv_len[len];
			duv = pack_step(static_cast<int32_t>((static_cast<int64_t>(us[k + 1] - us[k]) * inv) >> 16),
			                static_cast<int32_t>((static_cast<int64_t>(vs[k + 1] - vs[k]) * inv) >> 16));
			dl = ((ls[k + 1] - ls[k]) * inv) >> 16;
		}
		left -= len;
		uint32_t uv = pack_uv(us[k], vs[k]);
		int32_t l = ls[k];
#define LIT_PIXEL(i) \
	{ \
		uint32_t c = cm[(l & 0x1F00) | TEXEL(uv)]; \
		dst[i] = pixel_of(c); \
		uv += duv; \
		l += dl; \
	}
		PIXELS_OF(len, LIT_PIXEL);
#undef LIT_PIXEL
	}
}
#endif

inline void draw_span_cmap(active_face & F, int y, int x0, int x1, int level) {
#ifdef RENDER_LIGHT
	F.cmap = cmap_for(level, F.lm ? 0 : F.f->light);
	if (F.lm)
		draw_span_lit(F, y, x0, x1);
	else
#else
	F.cmap = cmap_for(level, F.f->light);
#endif
	if (F.mode & mode_affine)
		draw_span_affine(F, y, x0, x1);
	else
		draw_span(F, y, x0, x1);
}

// A mode_fog span: every fog_step pixels take the fog at their middle, and each run of them with
// the same fog is drawn as one span. A wall seen along its length goes from near to the far plane
// in a few pixels, so a step as long as a segment shows as teeth of fog in it. The fog value is
// linear along the span, so from where its fog is the last step's, so is the rest's: mostly that is
// all of it. In ROM.
constexpr int fog_step = 2;
void draw_span_through(const active_face & F, int y, int x0, int x1);
IWRAM_DRAW void draw_span_fog(active_face & F, int y, int x0, int x1) {
	if (F.mode & mode_through) { // here, so that the hot draw_run has one test less
		draw_span_through(F, y, x0, x1);
		return;
	}
	int32_t v = lin(F.fa, x0, F.fb, y, F.fc) + (fog_step / 2) * F.fa;
	int level = fog_level(v);
	const int last = x0 + ((x1 - x0 - 1) & ~(fog_step - 1)); // the last step's start
	const int end = fog_level(v + (last - x0) * F.fa);
	int xs = x0;
	for (int x = x0 + fog_step; level != end; x += fog_step) {
		v += fog_step * F.fa;
		const int lv = fog_level(v);
		if (lv != level) {
			draw_span_cmap(F, y, xs, x, level);
			xs = x;
			level = lv;
		}
	}
	draw_span_cmap(F, y, xs, x1, level);
}

// --- affine faces ------------------------------------------------------------------------
//
// When a face's depth hardly varies across it, its texture coordinates are close to linear in
// screen space, and a span needs no division at all. The error of the linear fit grows with
// the face's depth ratio and its size on screen; faces whose estimate is at most affine_err
// pixels are drawn this way. u and v are exact at three of the polygon's vertices.

struct view_pos {
	int32_t x, y, z; // view space, Q16
};
struct screen_pos {
	int32_t x, y; // screen, Q16
};
screen_pos sv[max_poly + 1]; // the face being drawn: screen positions, and the first again
view_pos polys[2][max_poly + 1]; // if it is clipped, its view-space positions, from the one into the other and back
view_pos * pv; // the one that has them
const uint16_t * whole; // or if it isn't, its vertices, in the cache

// Vertex k of the face being drawn, in view space.
inline view_pos view_at(int k) {
	if (!whole)
		return pv[k];
	const view_vert & v = vcache[whole[k] & (vcache_size - 1)];
	return { v.x, v.y, v.z };
}

#ifndef AFFINE_ERR
#define AFFINE_ERR 2 // these three (FLAT_SIZE, SPECK_HALVES) a slow machine's build can have higher
#endif
constexpr int affine_err = AFFINE_ERR;

#ifndef RENDER_DEPTH
// A face this few pixels across, each way, is drawn in its texture's average colour: near enough at
// that size, and most of what a small face costs is setting its texture up.
#ifndef FLAT_SIZE
#define FLAT_SIZE 8
#endif
constexpr int flat_size = FLAT_SIZE;
uint8_t flat_texel[max_textures] EWRAM_BSS; // by texture: a palette index

// These two only as a map loads, but for seconds if from the cartridge.
WARM_BRUSH void find_flat_texels(int count) {
	for (int t = 0; t < count; t++) {
		const uint8_t * p = texdata + textures[t].offset;
		uint32_t sum[3] = {};
		for (int i = 0; i < 64 * 64; i += 3) {
			const uint16_t c = pal[p[i]];
			for (int k = 0; k < 3; k++)
				sum[k] += (c >> (5 * k)) & 31;
		}
		int32_t mean[3]; // times 8
		for (int k = 0; k < 3; k++)
			mean[k] = static_cast<int32_t>(sum[k] / 171);
		uint32_t best = ~0u;
		for (int i = 1; i < 256; i++) { // not 0: undrawn
			uint32_t d = 0;
			for (int k = 0; k < 3; k++) {
				const int32_t e = mean[k] - ((pal[i] >> (5 * k)) & 31) * 8;
				d += static_cast<uint32_t>(e * e);
			}
			if (d < best) {
				best = d;
				flat_texel[t] = static_cast<uint8_t>(i);
			}
		}
	}
}

WARM_BRUSH void find_gone_depths() {
	for (int i = 0; i < num_faces; i++) {
		const uint16_t * fv = faceverts + faces[i].firstvert;
		int32_t most = 0, next = 0, sum = 0;
		for (int a = 0; a < 3; a++) {
			int32_t lo = INT32_MAX, hi = INT32_MIN;
			for (int k = 0; k < faces[i].numverts; k++) {
				const int32_t c = verts[fv[k] * 3 + a] >> 16;
				lo = c < lo ? c : lo;
				hi = c > hi ? c : hi;
			}
			const int32_t side = hi - lo + 1;
			sum += side;
			next = side > most ? most : side > next ? side : next;
			most = side > most ? side : most;
		}
		const int32_t speck = most * 2 * focal_x() / speck_halves, hair = next * 2 * focal_x() / hair_halves;
		int32_t z = speck < hair ? speck : hair;
		// The depth tested is the first vertex's, and the rest of a long, thin face can be far nearer:
		// by its box's diagonal at most, which is under its longest side and half the other two.
		z = (z + ((most + sum + 1) >> 1)) >> gone_bits;
		face_gone[i] = static_cast<uint8_t>(z < 254 ? z : 255);
	}
}

WARM_BRUSH void setup_flat(active_face & F) {
	const map::face & f = *F.f;
	F.mode = mode_affine;
	F.au = F.bu = F.cu = F.av = F.bv = F.cv = 0;
	F.duv = 0;
	F.tex = &flat_texel[f.tex];
	F.cmap = cmap_for(F.level, f.light);
	F.ready = true;
	TALLY(faces_drawn);
	TALLY(faces_affine);
}
#endif

// The gradients of an affine face, au to cv and duv; false if three of its vertices are all but in a line on screen.
#ifdef __arm__
extern "C" bool affine_gradients(active_face & F); // texture_arm.s
#else
// Fit a + b x + c y through three (x, y, value) points: x, y in Q16 pixels, values Q16.
// Returns false if the points are (nearly) collinear.
bool fit_plane(const screen_pos * p, const int32_t * val, int32_t * A, int32_t * B, int32_t * C) {
	int32_t dx1 = (p[1].x - p[0].x) >> 12, dy1 = (p[1].y - p[0].y) >> 12; // Q4
	int32_t dx2 = (p[2].x - p[0].x) >> 12, dy2 = (p[2].y - p[0].y) >> 12;
	int32_t det = dx1 * dy2 - dx2 * dy1; // Q8
	if (det > -64 && det < 64)
		return false; // under 1/4 px^2
	int64_t du1 = val[1] - val[0], du2 = val[2] - val[0];
	int64_t na = du1 * dy2 - du2 * dy1, nb = du2 * dx1 - du1 * dx2; // Q20
	bool neg = det < 0;
	int sh;
	int32_t r = recip_call(static_cast<uint32_t>(neg ? -det : det), &sh);
	// value per pixel, Q16: n * 2^4 / det
	auto solve = [&](int64_t num) -> int32_t {
		int64_t a = num < 0 ? -num : num;
		int m = 0;
		while ((a >> m) >= (1ll << 31))
			m++;
		int64_t q = static_cast<int64_t>(static_cast<int32_t>(num >> m)) * r;
		int32_t res = static_cast<int32_t>(q >> (sh - 4 - m));
		return neg ? -res : res;
	};
	*A = solve(na);
	*B = solve(nb);
	// At pixel centres: value(x, y) = A x + B y + C with x, y integers.
	*C =
	    val[0] - static_cast<int32_t>(
	                 (static_cast<int64_t>(*A) * (p[0].x - 32768) + static_cast<int64_t>(*B) * (p[0].y - 32768)) >> 16);
	return true;
}

NOINLINE bool affine_gradients(active_face & F) {
	const map::face & f = *F.f;
	const int n = shape.n;
	int idx[3] = { 0, n / 3, (2 * n) / 3 };
	screen_pos p[3];
	int32_t uv[2][3];
	for (int axis = 0; axis < 2; axis++) {
		const int32_t * s = axis ? f.t : f.s;
		int32_t off = axis ? f.toff : f.soff;
		int32_t svv[3] = { dot_q14(s, cR, 14), dot_q14(s, cD, 14), dot_q14(s, cF, 14) }; // Q24
		int32_t u0 = static_cast<int32_t>(static_cast<uint32_t>(dot_q14(s, cam, 24) + off) & ((64u << 16) - 1));
		for (int k = 0; k < 3; k++) {
			const view_pos c = view_at(idx[k]);
			const int32_t q[3] = { c.x, c.y, c.z };
			uv[axis][k] = dot_q14(svv, q, 24) + u0;
		}
	}
	for (int k = 0; k < 3; k++)
		p[k] = sv[idx[k]];
	if (!fit_plane(p, uv[0], &F.au, &F.bu, &F.cu))
		return false;
	if (!fit_plane(p, uv[1], &F.av, &F.bv, &F.cv))
		return false;
	F.duv = pack_step(F.au, F.av);
	return true;
}
#endif

inline bool setup_affine(active_face & F) {
	if (!affine_gradients(F))
		return false;
	setup_texture(F);
	if (F.mode & mode_fog)
		setup_fog_affine(F);
	TALLY(faces_affine);
	return true;
}

#ifndef __arm__
NOINLINE void draw_span_affine(const active_face & F, int y, int x0, int x1) {
	uint32_t uv = pack_uv(lin(F.au, x0, F.bu, y, F.cu), lin(F.av, x0, F.bv, y, F.cv));
	const uint32_t duv = F.duv;
	const uint8_t * tex = F.tex;
	const uint8_t * cm = F.cmap;
	pixel * dst = fb + y * width + x0;
	TEXMASK;
	PIXELS(x1 - x0);
}
#endif

inline const uint8_t * panorama_row(int y) { return panorama->texels + sky_v[y] * map::sky_stride + sky_u; }

// [s, e) of row y in the panorama.
NOINLINE void draw_sky(int y, int s, int e) {
	const uint8_t * const row = panorama_row(y);
	const uint8_t * at = sky_col + s, * const end = sky_col + e;
	pixel * p = fb + y * width + s;
	for (; end - at >= 4; at += 4, p += 4) {
		put(p[0], row[at[0]]);
		put(p[1], row[at[1]]);
		put(p[2], row[at[2]]);
		put(p[3], row[at[3]]);
	}
	for (; at < end; p++)
		put(*p, row[*at++]);
}

// Work out how the face's texture lies on screen: once something of it is to be drawn.
NOINLINE void make_ready(active_face & F) {
#ifndef RENDER_DEPTH
	if (F.flat)
		setup_flat(F);
	else
#endif
	if (!(F.mode & mode_affine) || !setup_affine(F)) {
		F.mode &= ~mode_affine;
		setup_face(F);
	}
#ifdef RENDER_DEPTH
	if (depth_on)
		setup_depth(F);
#endif
	TICK(prof_setup);
}

// Draw [s, e) of row y, all of it open.
NOINLINE void draw_run(active_face & F, int y, int s, int e) {
	TICK(prof_cover);
	if (F.mode == mode_sky) { // nothing to set up, and no depth: nothing is farther
		draw_sky(y, s, e);
		TICK(prof_span);
		return;
	}
	if (!F.ready)
		make_ready(F);
#ifdef RENDER_LIGHT
	if (F.lm && !(F.mode & (mode_fog | mode_through)))
		draw_span_lit(F, y, s, e);
	else
#endif
	if (F.mode == mode_persp)
		draw_span(F, y, s, e);
	else if (F.mode == mode_affine)
		draw_span_affine(F, y, s, e);
	else
		draw_span_fog(F, y, s, e);
#ifdef RENDER_DEPTH
	if (depth_on && !(F.mode & mode_through))
		write_depth(F, y, s, e);
#else
	if (y >= F.near_row)
		write_near(F.f, y, s, e);
#endif
	if (profile_built && profile) { // counted only when profiling: this is hot
		stats.spans++;
		stats.pixels += e - s;
		if (!(F.mode & mode_affine))
			stats.segments += (e - s + seg_len - 1) >> SEG_SHIFT;
		TICK(prof_span);
	}
}

// Draw [a, b) of row y where nothing nearer has drawn yet, and mark it drawn.
inline void cover(active_face & F, int y, int a, int b) {
	scanline & L = lines[y];
	int n = L.n;
	if (n == 1) { // most rows: one run left
		const int gs = L.s[0], ge = L.e[0];
		if (ge <= a || gs >= b)
			return;
		draw_run(F, y, a > gs ? a : gs, b < ge ? b : ge);
		if (a <= gs) {
			if (b >= ge) {
				L.n = line_full;
				lines_left--;
			} else {
				L.s[0] = static_cast<uint8_t>(b);
			}
		} else {
			L.e[0] = static_cast<uint8_t>(a);
			if (b < ge) {
				L.s[1] = static_cast<uint8_t>(b);
				L.e[1] = static_cast<uint8_t>(ge);
				L.n = 2;
			}
		}
		return;
	}
	for (int i = 0; i < n; i++) {
		int gs = L.s[i], ge = L.e[i];
		if (ge <= a)
			continue;
		if (gs >= b)
			break;
		int s = a > gs ? a : gs, e = b < ge ? b : ge;
		draw_run(F, y, s, e);
		if (a <= gs) {
			if (b >= ge) { // gap filled
				for (int j = i + 1; j < n; j++) {
					L.s[j - 1] = L.s[j];
					L.e[j - 1] = L.e[j];
				}
				n--;
				i--;
			} else {
				L.s[i] = static_cast<uint8_t>(b); // left part filled
			}
		} else if (b >= ge) {
			L.e[i] = static_cast<uint8_t>(a); // right part filled
		} else { // middle filled: split
			if (n < max_gaps) {
				for (int j = n; j > i + 1; j--) {
					L.s[j] = L.s[j - 1];
					L.e[j] = L.e[j - 1];
				}
				L.s[i + 1] = static_cast<uint8_t>(b);
				L.e[i + 1] = static_cast<uint8_t>(ge);
				n++;
			}
			L.e[i] = static_cast<uint8_t>(a);
			i++;
		}
	}
	if (n == 0) {
		n = line_full;
		lines_left--;
	}
	L.n = static_cast<uint8_t>(n);
}

// Cover rows [y, ye) of the face between its edges. Not inlined: in show_face, the row loop
// competes for registers with everything show_face keeps.
NOINLINE void cover_rows(active_face & F, int y, int ye) {
	for (; y < ye; y++) {
		if (lines[y].n == line_full)
			continue;
		int a = edges[0][y], b = edges[1][y];
		int xs = a < b ? a : b, xe = a < b ? b : a;
		if (xs < xe)
			cover(F, y, xs, xe);
	}
}

#ifdef __arm__
// cover_rows, by rows_arm where it can. The face shows in row y.
inline void face_rows(active_face & F, int y, int ye) {
	if (F.mode == mode_persp || F.mode == mode_affine) {
		make_ready(F);
		const int far_rows = F.near_row < ye ? F.near_row : ye; // those no ground is nearer in
		if (y < far_rows) {
			rows_arm(&F, y, far_rows);
			y = far_rows;
		}
	}
	if (y < ye)
		cover_rows(F, y, ye);
}
#else
#define face_rows cover_rows
#endif

// --- clipping and projection -------------------------------------------------------------------

#ifndef __arm__ // face_arm.s has it
// Signed distance to clip plane k (inside >= 0). 0 near, 1 left, 2 right, 3 top, 4 bottom, 5 far.
inline int64_t plane_dist(const view_pos & v, int k) {
	switch (k) {
	case 0:
		return static_cast<int64_t>(v.z) - near_z;
	case 1:
		return static_cast<int64_t>(v.z) + v.x;
	case 2:
		return static_cast<int64_t>(v.z) - v.x;
	case 3:
		return static_cast<int64_t>(cy) * v.z + static_cast<int64_t>(fy) * v.y;
	case 4:
		return static_cast<int64_t>(cb) * v.z - static_cast<int64_t>(fy) * v.y;
	default:
		return static_cast<int64_t>(far_z) - v.z;
	}
}

NOINLINE int clip_poly(const view_pos * in, int n, view_pos * out, int k) {
	int m = 0;
	for (int i = 0; i < n; i++) {
		const view_pos & a = in[i];
		const view_pos & b = in[i + 1 == n ? 0 : i + 1];
		int64_t da = plane_dist(a, k), db = plane_dist(b, k);
		if (da >= 0)
			out[m++] = a;
		if ((da >= 0) != (db >= 0)) {
			int64_t num = da, den = da - db;
			if (den < 0) {
				num = -num;
				den = -den;
			}
			while (den >= (1ll << 30)) {
				den >>= 1;
				num >>= 1;
			}
			int sh;
			int32_t r = recip_call(static_cast<uint32_t>(den > 0 ? den : 1), &sh);
			int32_t t = static_cast<int32_t>((num * r) >> (sh - 16)); // Q16, 0..1
			view_pos c;
			c.x = a.x + static_cast<int32_t>((static_cast<int64_t>(b.x - a.x) * t) >> 16);
			c.y = a.y + static_cast<int32_t>((static_cast<int64_t>(b.y - a.y) * t) >> 16);
			c.z = a.z + static_cast<int32_t>((static_cast<int64_t>(b.z - a.z) * t) >> 16);
			if (m < max_poly)
				out[m++] = c;
		}
	}
	return m;
}
#endif

inline void project(int32_t x, int32_t y, int32_t z, int32_t * sx, int32_t * sy) {
	int sh;
	int32_t r = recip(static_cast<uint32_t>(z > 0 ? z : 1), &sh);
	int32_t xz = static_cast<int32_t>((static_cast<int64_t>(x) * r) >> (sh - 16));
	int32_t yz = static_cast<int32_t>((static_cast<int64_t>(y) * r) >> (sh - 16));
	*sx = (focal_x() << 16) + focal_x() * xz;
	*sy = (cy << 16) + fy * yz;
}

#ifdef __arm__ // face_arm.s has it, for all but a vertex that lost its slot to another of its own face's
#define TRANSFORM COLD
#else
#define TRANSFORM
#endif
TRANSFORM void transform(int vi, view_vert & out) {
	const int32_t * p = verts + vi * 3;
	// In 32 bits: the vertex in 1/16 units (Q4) against the Q14 basis, less the camera's view
	// position, worked out once a frame. A vertex within 4,096 units on each axis (GoldSrc's
	// limit; convert.py checks) keeps each sum under 2^31, however far the camera is.
	int32_t q[3] = { p[0] >> 12, p[1] >> 12, p[2] >> 12 };
	out.x = ((q[0] * cR[0] + q[1] * cR[1] + q[2] * cR[2]) >> 2) - cam_view[0];
	out.y = ((q[0] * cD[0] + q[1] * cD[1] + q[2] * cD[2]) >> 2) - cam_view[1];
	out.z = ((q[0] * cF[0] + q[1] * cF[1] + q[2] * cF[2]) >> 2) - cam_view[2];
	// Outside which clip planes (bit k: plane_dist(k) < 0), written out: as a loop over
	// plane_dist the compiler keeps the switch.
	// In 32 bits, the rows' planes less 8 bits of the depths: |z| and |y| are under 2^14 units.
	const int32_t z = out.z, zy = cy * (out.z >> 8), zb = cb * (out.z >> 8), yy = fy * (out.y >> 8);
	uint8_t o = (out.z < near_z) | (z + out.x < 0) << 1 | (z - out.x < 0) << 2 | (zy + yy < 0) << 3 | (zb < yy) << 4 |
	            (out.z > far_z) << 5;
	out.out = o;
	if (!o)
		project(out.x, out.y, out.z, &out.sx, &out.sy);
	out.id = static_cast<uint16_t>(vi);
	out.frame = frame;
}

#ifdef __arm__
// draw_face up to where it is to be drawn, in ARM (face_arm.s), and what it needs of the frame and the map in one place.
extern "C" void face_arm(int fi, const uint16_t * fv, int n);
void show_face(const map::face & f, const uint16_t * fv);
struct face_consts_t {
	const uint8_t * cache_tag; // where the first slot's tag is: its out, frame and id
	uint32_t frame; // << 8
	uint32_t own[2]; // face_arm's
	const int32_t * verts;
	int32_t forward[4], right[3], down[4]; // cF, cR (its middle one is always 0: no roll), cD, each with cam_view's
	int32_t fy, cy, cb, far_z;
	const int32_t * recip; // recip_tab less 256 entries: 1/x by its top 10 bits
	int32_t fy_again, cy_16;
	int32_t vh;
	const map::face * faces;
	const uint16_t * faceverts;
	const uint8_t * gone;
	screen_pos * sv;
	scanline * lines;
	uint8_t (*edges)[max_rows];
	view_pos (*polys)[max_poly + 1];
	view_pos ** pv;
	void (*transform)(int, view_vert &);
	void (*show)(const map::face &, const uint16_t *);
	face_shape shape;
	int32_t cam_at[3]; // cam; from here on, texture_arm.s's
	int32_t ky, y0; // and ray_y0()
	const map::plane * planes;
	const uint16_t ** whole;
};
} // namespace
// What never changes is here; the rest is set_face_consts', place_camera's and use_verts'.
extern "C" {
constinit face_consts_t face_consts = [] {
	face_consts_t c {};
	c.cache_tag = &vcache[0].out;
	c.recip = recip_tab - 256;
	c.gone = face_gone;
	c.sv = sv;
	c.lines = lines;
	c.edges = edges;
	c.polys = polys;
	c.pv = &pv;
	c.transform = transform;
	c.show = show_face;
	c.whole = &whole;
	return c;
}();
}
namespace {
constexpr face_shape & shape = face_consts.shape;
#else
// Vertex vi in view space, transformed if this frame hasn't yet, or if another vertex has taken
// its slot since. Read a vertex's fields before asking for the next: the next can take the slot.
inline const view_vert & view_vertex(int vi) {
	view_vert & v = vcache[vi & (vcache_size - 1)];
	if (v.frame != frame || v.id != vi)
		transform(vi, v);
	return v;
}

// The face's n vertices, transformed; sv gets the screen positions of those inside every clip plane. Returns which planes
// any of them is outside of, or -1 if the face isn't to be drawn: its first vertex is farther than gone, in 16 map units (a
// speck or a hair), or all of them are outside one plane.
inline int face_verts(const uint16_t * fv, int n, int gone) {
	if (view_vertex(fv[0]).z >> 20 > gone)
		return -1;
	uint8_t all = 0xFF, any = 0;
	for (int k = 0; k < n; k++) {
		const view_vert & v = view_vertex(fv[k]);
		const uint8_t out = v.out;
		all &= out;
		any |= out;
		sv[k].x = v.sx; // valid if no vertex is out
		sv[k].y = v.sy;
	}
	return all ? -1 : any;
}
#endif

#ifdef __arm__
// DMA 3, words of 32 bits. The CPU waits till it is done, and no interrupt is taken: the strip's (HUD_STRIP) can't wait long,
// so a little at a time with that.
#ifdef HUD_STRIP
constexpr uint32_t dma_most = 64;
#else
constexpr uint32_t dma_most = ~0u;
#endif
enum class dma : uint32_t { copy = 0x84000000, fill = 0x85000000 }; // fill: all of them the word at from
__attribute__((always_inline)) inline void run_dma(dma what, const void * from, void * to, uint32_t words) {
	volatile uint32_t * const dma3 = reinterpret_cast<volatile uint32_t *>(0x040000D4);
	uint32_t src = reinterpret_cast<uint32_t>(from), dst = reinterpret_cast<uint32_t>(to);
	const auto run = [&](uint32_t n) {
		dma3[0] = src;
		dma3[1] = dst;
		dma3[2] = static_cast<uint32_t>(what) | n;
	};
	for (; words > dma_most; words -= dma_most, dst += 4 * dma_most) {
		run(dma_most);
		if (what == dma::copy)
			src += 4 * dma_most;
	}
	run(words);
}
COLD void copy_words(const void * from, void * to, uint32_t words) { run_dma(dma::copy, from, to, words); }
// Textures copied from the cartridge to where they read faster (texture_slots): the ones that lately cover most of the
// screen, which on most maps are a few. First the slots, then those a frame draws that aren't in one, till there is no room.
constexpr uint32_t texture_size = 64 * 64;
struct seen_texture {
	const uint8_t * at;
	int32_t cells; // of the screen, about, in this frame
	int t; // which, or -1
};
constexpr int max_slots = 4, max_seen = 12;
seen_texture seen[max_seen] EWRAM_BSS;
int num_slots EWRAM_BSS, num_seen EWRAM_BSS;

// Where texture t is, for a face of the shape there is now.
WARM const uint8_t * texture_at(int t) {
	const int32_t cells = ((shape.xmax - shape.xmin) >> 16) * (shape.ye - shape.first);
	seen_texture * s = seen, * const end = seen + num_seen;
	for (; s != end; s++)
		if (s->t == t) {
			s->cells += cells;
			return s->at;
		}
	const uint8_t * const at = texdata + textures[t].offset;
	if (num_seen < max_seen) {
		num_seen++;
		*s = { at, cells, t };
	}
	return at;
}

// Between frames: the texture that missed most into the slot that did least, if it is worth the copy.
WARM void keep_textures() {
	constexpr int32_t worth = 800;
	if (!num_slots)
		return;
	seen_texture * least = seen, * most = nullptr;
	for (int i = 1; i < num_slots; i++)
		if (seen[i].cells < least->cells)
			least = seen + i;
	for (int i = num_slots; i < num_seen; i++)
		if (!most || seen[i].cells > most->cells)
			most = seen + i;
	if (most && most->cells > least->cells + worth) {
		least->t = most->t;
		copy_words(most->at, const_cast<uint8_t *>(least->at), texture_size >> 2);
	}
	for (int i = 0; i < num_slots; i++)
		seen[i].cells = 0;
	num_seen = num_slots;
}
#else
inline void keep_textures() {}
#endif

// What a frame changes, but for where the camera is: after its number, and aim().
COLD void set_face_consts() {
#ifdef __arm__
	face_consts_t & c = face_consts;
	c.frame = static_cast<uint32_t>(frame) << 8;
	c.verts = verts;
	for (int i = 0; i < 3; i++) {
		c.forward[i] = cF[i];
		c.down[i] = cD[i];
	}
	c.right[0] = cR[0];
	c.right[1] = cR[2];
	c.fy = c.fy_again = fy;
	c.cy = cy;
	c.cy_16 = cy << 16;
	c.cb = cb;
	c.vh = vh;
	c.far_z = far_z;
	c.faces = faces;
	c.faceverts = faceverts;
	c.ky = ky;
	c.y0 = ray_y0();
	c.planes = planes;
#endif
}

// cam has changed, or cR, cD and cF.
COLD void place_camera() {
	cam_view[0] = dot_q14(cam, cR, 14);
	cam_view[1] = dot_q14(cam, cD, 14);
	cam_view[2] = dot_q14(cam, cF, 14);
#ifdef __arm__
	face_consts.right[2] = cam_view[0];
	face_consts.down[3] = cam_view[1];
	face_consts.forward[3] = cam_view[2];
	for (int i = 0; i < 3; i++)
		face_consts.cam_at[i] = cam[i];
#endif
}

// The faces' vertices are to be found at at.
inline void use_verts(const int32_t * at) {
	verts = at;
#ifdef __arm__
	face_consts.verts = at;
#endif
}

#ifndef __arm__ // face_arm.s has it
// The face's n edges, into edges.
void edge(const screen_pos & p0, const screen_pos & p1) {
	if (p0.y == p1.y)
		return;
	uint8_t * dst = edges[p0.y < p1.y ? 0 : 1];
	const screen_pos & top = p0.y < p1.y ? p0 : p1;
	const screen_pos & bot = p0.y < p1.y ? p1 : p0;
	int ys = (top.y + 32767) >> 16, ye = (bot.y + 32767) >> 16;
	if (ys < 0)
		ys = 0;
	if (ye > vh)
		ye = vh;
	if (ys >= ye)
		return;
	int sh;
	int32_t r = recip(static_cast<uint32_t>(bot.y - top.y), &sh);
	int64_t slope = (static_cast<int64_t>(bot.x - top.x) * r) >> (sh - 16); // Q16 px per row
	int64_t x = top.x + (((static_cast<int64_t>(ys) << 16) + 32768 - top.y) * slope >> 16);
	int32_t xi = static_cast<int32_t>(x) + 32767, s = static_cast<int32_t>(slope);
	for (int y = ys; y < ye; y++) {
		const int at = xi >> 16; // rounding can put it a column out
		dst[y] = static_cast<uint8_t>(at < 0 ? 0 : at > width ? width : at);
		xi += s;
	}
}

inline void face_edges(int n) {
	for (int k = 0; k < n; k++)
		edge(sv[k], sv[k + 1 == n ? 0 : k + 1]);
}
#endif

// The first row in [y0, y1) with an undrawn run reaching into columns [x0, x1), or y1 if none.
int first_open_row(int y0, int y1, int x0, int x1) {
	for (int y = y0; y < y1; y++) {
		const scanline & L = lines[y];
		if (L.n == line_full)
			continue;
		for (int i = 0; i < L.n; i++) {
			if (L.e[i] <= x0)
				continue;
			if (L.s[i] >= x1)
				break;
			return y;
		}
	}
	return y1;
}

// --- what shows what is behind it -----------------------------------------------------------------
//
// A face of a brush entity with holes in it, or mixed with what is behind it (map::face_through), covers nothing. As
// the walk reaches it, front to back like any other, the runs of it that nothing nearer covers are
// kept; once all that is behind it is drawn, the kept faces are drawn into their runs, the farthest first.

struct kept_face {
	uint16_t face;
	uint16_t at; // in kept_runs: for each row, how many runs, then the start and end of each
	uint8_t who; // brushes::now.list's
	uint8_t y0, y1;
};
kept_face kept[max_kept] EWRAM_BSS;
uint8_t kept_runs[kept_bytes] EWRAM_BSS;
int num_kept EWRAM_BSS, kept_used EWRAM_BSS;
bool kept_wait EWRAM_BSS; // through_later
bool keeping EWRAM_BSS; // the walk is on: not yet drawing them
uint8_t brush_now EWRAM_BSS; // whose faces are being drawn
const uint8_t * blends EWRAM_BSS;

// For face F, its edges in edges. While the walk is on, keeps rows [y, ye) of it and is false: not to be
// drawn yet. After, true.
WARM_BRUSH bool through_rows(active_face & F, int y, int ye) {
	if (!keeping) {
		F.mode = static_cast<uint8_t>((F.mode & ~mode_fog) | mode_through); // the fog of its far end
#ifndef RENDER_DEPTH
		F.flat = false;
		F.near_row = max_rows;
#endif
		return true;
	}
	if (num_kept == max_kept)
		return false;
	uint8_t * p = kept_runs + kept_used;
	bool any = false;
	for (int row = y; row < ye; row++) {
		if (p + 1 + 2 * max_gaps > kept_runs + kept_bytes)
			return false; // no room: not drawn
		uint8_t & n = *p++;
		n = 0;
		const scanline & L = lines[row];
		if (L.n == line_full)
			continue;
		const int down = edges[0][row], up = edges[1][row], a = down < up ? down : up, b = down < up ? up : down;
		for (int i = 0; i < L.n; i++) {
			const int s = L.s[i] > a ? L.s[i] : a, e = L.e[i] < b ? L.e[i] : b;
			if (s < e) {
				*p++ = static_cast<uint8_t>(s);
				*p++ = static_cast<uint8_t>(e);
				n++;
				any = true;
			}
		}
	}
	if (any) {
		kept[num_kept++] = { static_cast<uint16_t>(F.f - faces),
			static_cast<uint16_t>(kept_used), brush_now, static_cast<uint8_t>(y), static_cast<uint8_t>(ye) };
		kept_used = static_cast<int>(p - kept_runs);
	}
	return false;
}

// n (> 0) pixels of a see-through face from dst: texel hole isn't drawn (256: none is), and with a blend, colours
// go through it with what is there.
inline void draw_through_run(pixel * dst, int n, uint32_t uv, uint32_t duv, const uint8_t * tex, const uint8_t * cm, const uint8_t * blend, uint32_t hole) {
	TEXMASK;
	do {
		const uint32_t t = TEXEL(uv);
		uv += duv;
		if (t != hole) {
			uint32_t c = cm[t];
			if (blend)
				c = blend[c << 8 | (*dst & 0xFF)];
			put(*dst, c);
		}
		dst++;
	} while (--n);
}

NOINLINE void draw_span_through(const active_face & F, int y, int x0, int x1) {
	const int flags = F.f->flags;
	const int way = (flags & map::face_blend) >> map::face_blend_shift;
	const uint8_t * const blend = way ? blends + ((way - 1) << 16) : nullptr;
	const uint8_t * const cm = cmap_for(F.level, F.f->light);
	const uint32_t hole = flags & map::face_holes ? 0 : 256;
	pixel * dst = fb + y * width + x0;
	const int n = x1 - x0;
	if (F.mode & mode_affine) {
		draw_through_run(dst, n, pack_uv(lin(F.au, x0, F.bu, y, F.cu), lin(F.av, x0, F.bv, y, F.cv)), F.duv, F.tex, cm, blend, hole);
		return;
	}
	const int nseg = (n + seg_len - 1) >> SEG_SHIFT;
	int32_t us[max_width / seg_len + 2], vs[max_width / seg_len + 2];
	seg_coords(F, y, x0, n, nseg, us, vs);
	for (int k = 0, left = n; k < nseg; k++, left -= seg_len, dst += seg_len) {
		const int len = left < seg_len ? left : seg_len;
		const int32_t du = us[k + 1] - us[k], dv = vs[k + 1] - vs[k];
		const uint32_t duv = len == seg_len ? pack_step(du >> SEG_SHIFT, dv >> SEG_SHIFT)
		                                    : pack_step(static_cast<int32_t>((static_cast<int64_t>(du) * inv_len[len]) >> 16),
		                                          static_cast<int32_t>((static_cast<int64_t>(dv) * inv_len[len]) >> 16));
		draw_through_run(dst, len, pack_uv(us[k], vs[k]), duv, F.tex, cm, blend, hole);
	}
}

// Draw face f, whose shape is known: its vertices in the cache, or if fv is null, in pv.
NOINLINE void show_face(const map::face & f, const uint16_t * fv) {
	const face_shape & s = shape;
	const int n = s.n;
	const int32_t xmin = s.xmin, ymin = s.ymin, xmax = s.xmax, ymax = s.ymax;
	whole = fv;
	int32_t zmin = INT32_MAX, zmax = INT32_MIN;
	for (int k = 0; k < n; k++) {
		const int32_t z = view_at(k).z;
		if (z < zmin)
			zmin = z;
		if (z > zmax)
			zmax = z;
	}

	active_face & F = cur;
	F.f = &f;
	F.ready = false;
	// Affine error estimate, in pixels: about a quarter of the depth ratio's excess over 1,
	// times the face's size on screen.
	int32_t extent = (xmax - xmin) > (ymax - ymin) ? (xmax - xmin) : (ymax - ymin); // Q16
	// A sky face (map::face_sky) is the panorama's, or one flat colour: then affine is exact however deep it is.
	const bool sky = f.flags & map::face_sky;
	F.mode =
	    sky || static_cast<int64_t>(zmax - zmin) * (extent >> 8) <= static_cast<int64_t>(zmin) * (4 * affine_err << 8)
	        ? mode_affine
	        : mode_persp;
	if (sky && panorama)
		F.mode = mode_sky;
	// Fog, but not on the sky: it is the fog's colour already. A face whose fog varies across it
	// takes it a few pixels at a time (draw_span_fog).
	F.level = 0;
	if (zmax > fog_start_z && !sky) {
		F.level = static_cast<uint8_t>(fog_level_z(zmax));
		if ((zmin > fog_start_z ? fog_level_z(zmin) : 0) != F.level)
			F.mode |= mode_fog;
	}
#ifndef RENDER_DEPTH
	F.flat = xmax - xmin <= flat_size << 16 && ymax - ymin <= flat_size << 16;
	F.near_row = near_on ? ground::reach(zmax) : max_rows;
#endif
	int y = s.first;
	if (f.flags & map::face_through) {
		y = s.y;
		if (!through_rows(F, y, s.ye))
			return;
	}
	face_rows(F, y, s.ye);
	TICK(prof_cover);
}

// Face fi; or with fv, a piece of it: its n vertices.
#ifdef __arm__
inline void draw_face(int fi, const uint16_t * fv = nullptr, int n = 0) { face_arm(fi, fv, n); }
#else
NOINLINE void draw_face(int fi, const uint16_t * fv = nullptr, int n = 0) { // not inlined: walk recurses
	TALLY(faces_tried);
	const map::face & f = faces[fi];
	if (!fv) {
		fv = faceverts + f.firstvert;
		n = f.numverts;
	}
#ifndef RENDER_DEPTH
	static_assert(gone_bits == 4);
	const int any = face_verts(fv, n, face_gone[fi]);
#else
	const int any = face_verts(fv, n, INT32_MAX);
#endif
	if (any < 0) {
		TICK(prof_face);
		return;
	}
	if (any) {
		pv = polys[0];
		for (int k = 0; k < n; k++) {
			const view_vert & v = view_vertex(fv[k]);
			pv[k] = { v.x, v.y, v.z };
		}
		for (int k = 0; k < 6 && n >= 3; k++) {
			if (!(any & (1 << k)))
				continue;
			view_pos * const out = polys[pv == polys[0]];
			n = clip_poly(pv, n, out, k);
			pv = out;
		}
		if (n < 3) {
			TICK(prof_face);
			return;
		}
		for (int k = 0; k < n; k++)
			project(pv[k].x, pv[k].y, pv[k].z, &sv[k].x, &sv[k].y);
	}
	face_shape & s = shape;
	s.n = n;
	s.xmin = s.xmax = sv[0].x;
	s.ymin = s.ymax = sv[0].y;
	for (int k = 1; k < n; k++) {
		const int32_t x = sv[k].x, y = sv[k].y;
		if (y < s.ymin)
			s.ymin = y;
		if (y > s.ymax)
			s.ymax = y;
		if (x < s.xmin)
			s.xmin = x;
		if (x > s.xmax)
			s.xmax = x;
	}
	s.ys = (s.ymin + 32767) >> 16;
	s.ye = (s.ymax + 32767) >> 16;
	if (s.ys < 0)
		s.ys = 0;
	if (s.ye > vh)
		s.ye = vh;
	TICK(prof_face);
	if (s.ys >= s.ye || (s.xmin + 32767) >> 16 >= (s.xmax + 32767) >> 16) // between rows, or columns: no pixel's centre
		return;
	// Skip the edge walk if every row it touches is already drawn under its bounds.
	s.y = s.first = first_open_row(s.ys, s.ye, (s.xmin >> 16) - 1, (s.xmax >> 16) + 2);
	if (s.y == s.ye) {
		TICK(prof_cover);
		return;
	}
	face_edges(n);
	TICK(prof_edge);
	show_face(f, any ? nullptr : fv);
}
#endif

// --- the tree -------------------------------------------------------------------------------

// The side of plane p that pos (Q16) is on: 0 in front.
WARM_ARM int side_exactly(const map::plane & p, const int32_t pos[3]) {
	const int64_t d = ((static_cast<int64_t>(p.n[0]) * pos[0] + static_cast<int64_t>(p.n[1]) * pos[1] +
	                    static_cast<int64_t>(p.n[2]) * pos[2]) >>
	                   30) -
	                  p.dist;
	return d >= 0 ? 0 : 1;
}

// In 32 bits (n Q12, pos Q4: good to 6 units on a map 8,192 across), and exactly if it is close.
constexpr int32_t side_close = 8 << 16;
inline int side_of(const map::plane & p, const int32_t pos[3]) {
	const int32_t d =
	    (p.n[0] >> 18) * (pos[0] >> 12) + (p.n[1] >> 18) * (pos[1] >> 12) + (p.n[2] >> 18) * (pos[2] >> 12) - p.dist;
	return d > side_close ? 0 : d < -side_close ? 1 : side_exactly(p, pos);
}

NOINLINE int leaf_at(const int32_t pos[3]) {
	int n = 0;
	while (n >= 0) {
		const map::node & nd = nodes[n];
		n = nd.children[side_of(planes[nd.plane], pos)];
	}
	return ~n;
}

WARM void mark_leaf(int l) {
	leaf_frame[l] = vis_frame;
	int p = static_cast<uint16_t>(leaves[l].parent);
	while (p != 0xFFFF && p < num_nodes && node_frame[p] != vis_frame) {
		node_frame[p] = vis_frame;
		p = nodes[p].parent;
	}
}

// Marks what the camera's leaf can see, if it isn't marked already.
WARM void mark_visible(int camleaf) {
	if (camleaf == vis_leaf)
		return;
	vis_leaf = camleaf;
	if (++vis_frame == 0) {
		memset(leaf_frame, 0, num_leaves);
		memset(node_frame, 0, num_nodes);
		vis_frame = 1;
	}
	if (camleaf == 0 || leaves[camleaf].visofs < 0) {
		for (int l = 1; l < num_leaves; l++)
			mark_leaf(l);
		return;
	}
	const uint8_t * row = vis + leaves[camleaf].visofs;
	for (int l = 1; l < num_leaves; l++)
		if (row[(l - 1) >> 3] & (1 << ((l - 1) & 7)))
			mark_leaf(l);
	if (leaf_frame[camleaf] != vis_frame)
		mark_leaf(camleaf);
}

// The frustum's planes for boxes, whose corners are whole map units within 4,096: normals to 16
// bits, so that a corner's distance fits in 32, in units of 2^-14 or so. Rounding a normal moves
// a distance by under a unit: slack, which the tests allow for.
struct box_plane {
	int32_t n[3], d;
	uint8_t far[3], near[3]; // the box's corners farthest in and farthest out, as indices into mins, maxs
};
#ifdef __arm__
// What walk_arm.s needs of the frame and the map, in one place.
struct walk_consts_t {
	box_plane box[5];
	int32_t cam_q4[3];
	const map::node * nodes;
	const uint8_t * node_frame;
	const map::leaf * leaves;
	const uint8_t * leaf_frame;
	const map::plane * planes;
	uint8_t * face_frame;
	uint32_t frame;
	const map::face * faces;
	const uint16_t * marks;
	const uint8_t * leaf_watch;
	const uint8_t * occ_due;
	const int * lines_left;
	void (*leaf_here)(int);
	bool (*node_hidden)(int);
	int (*node_side)(int);
	uint32_t vis_frame;
	uint32_t cur, sp; // its own
} walk_consts;
constexpr box_plane (&box_planes)[5] = walk_consts.box;
#else
box_plane box_planes[5];
#endif
constexpr int32_t box_slack = 1 << 15;
// A leaf with this many faces or fewer is not tested against the view: testing it costs more.
constexpr int few_marks = 3;

WARM_ARM void set_box_planes(const int32_t (&frustum)[5][3]) {
	for (int k = 0; k < 5; k++) {
		box_plane & b = box_planes[k];
		int s = 0;
		for (int i = 0; i < 3; i++)
			while ((frustum[k][i] < 0 ? -frustum[k][i] : frustum[k][i]) >> s > 0x7FFF)
				s++;
		int64_t d = k == 4 ? static_cast<int64_t>(far_z) << 14 : 0; // times 2^30
		for (int i = 0; i < 3; i++) {
			b.n[i] = frustum[k][i] >> s;
			d -= static_cast<int64_t>(b.n[i]) * cam[i];
			b.far[i] = static_cast<uint8_t>(b.n[i] > 0 ? 3 + i : i);
			b.near[i] = static_cast<uint8_t>(b.n[i] > 0 ? i : 3 + i);
		}
		d >>= 16;
		constexpr int32_t most = 1 << 30; // no far plane: always inside
		b.d = d > most ? most : static_cast<int32_t>(d);
	}
}

// Test the box (mins, then maxs) against the frustum's planes in mask (bit k: plane k; 4 is the
// far plane). Returns -1 if it is wholly outside one of them, else mask without the planes it is
// wholly inside: those need no test for anything inside the box.
#ifdef __arm__ // for the brush entities: walk_arm.s has its own
WARM_BRUSH
#endif
int box_culled(const box_plane * b, const int16_t * box_at, int mask) {
	// Out of the cartridge once: each plane reads every side.
	const int32_t box[6] = { box_at[0], box_at[1], box_at[2], box_at[3], box_at[4], box_at[5] };
	for (int k = 0; mask >> k; k++, b++) {
		if (!(mask & (1 << k)))
			continue;
		const int32_t n0 = b->n[0], n1 = b->n[1], n2 = b->n[2], d = b->d;
		if (d + n0 * box[b->far[0]] + n1 * box[b->far[1]] + n2 * box[b->far[2]] < -box_slack)
			return -1;
		if (d + n0 * box[b->near[0]] + n1 * box[b->near[1]] + n2 * box[b->near[2]] >= box_slack)
			mask &= ~(1 << k);
	}
	return mask;
}

// The planes there are: the far one only in fog.
inline int view_planes() { return far_z == INT32_MAX ? 15 : 31; }

// Is everything inside the box hidden behind what is already drawn? The box is bounded in view
// space (its centre transformed, its half-size through |basis|), then on screen; it is hidden if
// no row in that rectangle has an undrawn run in its columns. Front to back, everything drawn
// so far is nearer than anything in the box, so a hidden box can be skipped whole. Not inlined:
// in walk it would nearly double the stack each level of the tree takes.
IWRAM_DRAW bool box_occluded(const int16_t * mins, const int16_t * maxs) {
	int32_t c[3], e[3];
	for (int i = 0; i < 3; i++) {
		c[i] = ((static_cast<int32_t>(mins[i]) + maxs[i]) << 15) - cam[i]; // Q16, from the camera
		e[i] = ((static_cast<int32_t>(maxs[i]) - mins[i]) << 15) + (1 << 16); // half size + 1 unit
	}
	int32_t cz = dot_q14(c, cF, 14), ez = dot_q14(e, aF, 14);
	int32_t z0 = cz - ez, z1 = cz + ez;
	if (z0 < near_z)
		return false; // reaches the camera
	int32_t cx = dot_q14(c, cR, 14), ex = dot_q14(e, aR, 14);
	int32_t cyv = dot_q14(c, cD, 14), ey = dot_q14(e, aD, 14);
	int s0, s1;
	int32_t r0 = recip_call(static_cast<uint32_t>(z0), &s0), r1 = recip_call(static_cast<uint32_t>(z1), &s1);
	auto over = [&](int32_t v, bool nearz) -> int32_t { // v / z in Q16
		return nearz ? static_cast<int32_t>((static_cast<int64_t>(v) * r0) >> (s0 - 16))
		             : static_cast<int32_t>((static_cast<int64_t>(v) * r1) >> (s1 - 16));
	};
	int32_t xlo = cx - ex, xhi = cx + ex, ylo = cyv - ey, yhi = cyv + ey;
	int32_t ax = over(xlo, xlo < 0), bx = over(xhi, xhi >= 0);
	int32_t ay = over(ylo, ylo < 0), by = over(yhi, yhi >= 0);
	// To pixels, rounded outward. |v/z| can be large when the box is off to the side: clamp.
	auto clampq = [](int32_t v) { return v<-(4 << 16) ? -(4 << 16) : v>(4 << 16) ? (4 << 16) : v; };
	const int64_t fx = focal_x();
	int x0 = static_cast<int>(((fx << 16) + fx * clampq(ax)) >> 16) - 1;
	int x1 = static_cast<int>(((fx << 16) + fx * clampq(bx)) >> 16) + 2;
	int y0 = static_cast<int>(((static_cast<int64_t>(cy) << 16) + fy * static_cast<int64_t>(clampq(ay))) >> 16) - 1;
	int y1 = static_cast<int>(((static_cast<int64_t>(cy) << 16) + fy * static_cast<int64_t>(clampq(by))) >> 16) + 2;
	if (x0 < 0)
		x0 = 0;
	if (x1 > width)
		x1 = width;
	if (y0 < 0)
		y0 = 0;
	if (y1 > vh)
		y1 = vh;
	return first_open_row(y0, y1, x0, x1) == y1;
}

// --- brush entities ------------------------------------------------------------------------------
//
// GoldSrc's way (R_DrawSolidClippedSubmodelPolygons), for all of them, moving or not: an entity is linked to the
// leaves its box is in, and when the walk reaches one of those, the part of it in that leaf is
// drawn, before anything farther. The part is what is left of its faces, cut by the planes of the tree that part its box
// between the leaves; most are in one leaf, and nothing is cut. Cutting is slow, so the pieces of an entity at rest are
// kept until it moves; while it moves, it is cut to a leaf as the walk reaches it, and only there; and out of view it is not
// even linked anew. Its own faces go front to back by its own part of the tree. It
// is drawn moved by moving the camera the other way: nothing below has to know.

struct link {
	uint16_t leaf, next;
	uint16_t first, count; // its pieces in the leaf, from its entity's first: once it is cut (brush_state)
	uint8_t who; // brushes::now.list's, or the sprites
};
constexpr uint8_t sprites_here = 255;
constexpr uint16_t no_link = 0xFFFF;
constexpr int link_buckets = 64;
link links[max_links] EWRAM_BSS;
uint16_t link_at[link_buckets] EWRAM_BSS, free_link EWRAM_BSS;
const brushes::one * brush_next EWRAM_BSS; // the entity drawn next in the leaf the walk is at

struct piece {
	uint16_t face;
	uint16_t at; // its first vertex, from its entity's first
	uint8_t n; // its vertices; or all_of_it, the face's own; or to_cut, there was no room for them
};
constexpr uint8_t all_of_it = 0, to_cut = 255;
piece pieces[max_pieces] EWRAM_BSS;
int32_t piece_verts[max_piece_verts][3] EWRAM_BSS;
int num_pieces EWRAM_BSS, num_piece_verts EWRAM_BSS;
enum class cut : uint8_t {
	never, // the map has just loaded: not linked yet
	moving, // linked this frame: cut to each leaf as it is drawn there
	at_rest, // it hasn't moved since: cut to all its leaves when it is next drawn
	kept, // its pieces are here
};
struct brush_state {
	int16_t top; // the node that first parts its box, or -1: it is in one leaf
	uint16_t piece, num_pieces, vert, num_verts; // its own of those
	cut as;
	bool stale; // it has moved since it was linked
};
brush_state brush_of[brushes::max] EWRAM_BSS;

COLD void clear_links() {
	for (uint16_t & b : link_at)
		b = no_link;
	for (int i = 0; i < max_links; i++)
		links[i].next = static_cast<uint16_t>(i + 1 < max_links ? i + 1 : no_link);
	free_link = 0;
	num_pieces = num_piece_verts = 0;
	memset(brush_of, 0, sizeof brush_of);
	memset(leaf_watch, 0, sizeof leaf_watch);
}

// A link of who's to leaf l, or null: there is one, or no room.
WARM link * add_link(int l, uint8_t who) {
	uint16_t & head = link_at[l % link_buckets];
	for (int k = head; k != no_link; k = links[k].next)
		if (links[k].leaf == l && links[k].who == who)
			return nullptr;
	const uint16_t k = free_link;
	if (k == no_link)
		return nullptr;
	free_link = links[k].next;
	links[k] = { static_cast<uint16_t>(l), head, 0, 0, who };
	head = k;
	leaf_watch[l >> 3] |= static_cast<uint8_t>(1 << (l & 7));
	return &links[k];
}

// who's link to leaf l, or if l is below 0, to every leaf it has one to.
WARM void drop_links(int l, uint8_t who) {
	for (int b = l < 0 ? 0 : l % link_buckets, end = l < 0 ? link_buckets : b + 1; b < end; b++)
		for (uint16_t * at = &link_at[b]; *at != no_link;) {
			const uint16_t k = *at;
			if (links[k].who != who || (l >= 0 && links[k].leaf != l)) {
				at = &links[k].next;
				continue;
			}
			const int from = links[k].leaf;
			*at = links[k].next;
			links[k].next = free_link;
			free_link = k;
			bool more = false;
			for (int i = link_at[b]; i != no_link && !more; i = links[i].next)
				more = links[i].leaf == from;
			if (!more)
				leaf_watch[from >> 3] &= static_cast<uint8_t>(~(1 << (from & 7)));
		}
}

// Which side of plane p entity b's box is on, 0 in front, or 2: both.
WARM_BRUSH_ARM int sides_of(const map::plane & p, const brushes::one & b) {
	for (int i = 0; i < 3; i++) // half of them are along an axis: the same without a multiply
		if (p.n[i] == 1 << 30) {
			constexpr int64_t eighth = 1 << 13;
			return static_cast<int64_t>(b.mins[i]) * 65536 - p.dist >= -eighth ? 0 : static_cast<int64_t>(b.maxs[i]) * 65536 - p.dist <= eighth ? 1 : 2;
		}
	int64_t in = 0, out = 0; // its corners farthest in front and behind, Q30
	for (int i = 0; i < 3; i++) {
		in += static_cast<int64_t>(p.n[i]) * (p.n[i] > 0 ? b.maxs[i] : b.mins[i]);
		out += static_cast<int64_t>(p.n[i]) * (p.n[i] > 0 ? b.mins[i] : b.maxs[i]);
	}
	const int64_t d = static_cast<int64_t>(p.dist) << 14, slack = 1 << 27; // an eighth of a unit
	return out - d >= -slack ? 0 : in - d <= slack ? 1 : 2;
}

// The planes that cut an entity to a leaf, where it has not moved: what is in front of each (n.p >= d) stays, or if turned
// what is behind. And the same as box_culled takes them.
struct cut_plane {
	int32_t n[3], d; // Q30, Q16
	int8_t axis; // n is 1 along it; below 0: along none
	bool turned;
};
constexpr int max_cuts = 16;
cut_plane cuts[max_cuts] EWRAM_BSS;
box_plane cut_boxes[max_cuts] EWRAM_BSS;

// Into cuts, those of entity who in leaf l; how many.
COLD int find_cuts(int who, int l) {
	const brushes::one & b = brushes::now.list[who];
	const int top = brush_of[who].top;
	int n = 0;
	if (top < 0)
		return 0;
	for (int below = ~l, p = static_cast<uint16_t>(leaves[l].parent); n < max_cuts; below = p, p = nodes[p].parent) {
		const map::plane & pl = planes[nodes[p].plane];
		if (sides_of(pl, b) == 2) {
			const int way = nodes[p].children[1] == below ? -1 : 1;
			cut_plane & c = cuts[n];
			box_plane & x = cut_boxes[n++];
			c.axis = -1;
			c.turned = way < 0;
			for (int i = 0; i < 3; i++) {
				if (pl.n[i] == 1 << 30)
					c.axis = static_cast<int8_t>(i);
				c.n[i] = pl.n[i];
				x.n[i] = way * pl.n[i] >> 16;
				x.far[i] = static_cast<uint8_t>(way * pl.n[i] > 0 ? 3 + i : i);
				x.near[i] = static_cast<uint8_t>(way * pl.n[i] > 0 ? i : 3 + i);
			}
			c.d = pl.dist - dot_q14(c.n, b.at, 30);
			x.d = -(way * c.d >> 2);
		}
		if (p == top)
			break;
	}
	return n;
}

// Face fi cut by the planes of cuts in mask: how many vertices are left, in cut_poly[cut_in]; all_of_it if none of them cuts it;
// or -1, nothing is.
constexpr int max_face_verts = max_poly - 6; // the converter's MAX_FACE_VERTS
int32_t cut_poly[2][max_face_verts + max_cuts][3] EWRAM_BSS;
int cut_in EWRAM_BSS;
WARM_BRUSH_ARM int cut_face(int fi, int mask) {
	const map::face & f = faces[fi];
	int n = f.numverts;
	bool any = false;
	cut_in = 0;
	for (int k = 0; k < n; k++)
		for (int i = 0; i < 3; i++)
			cut_poly[0][k][i] = verts[3 * faceverts[f.firstvert + k] + i];
	for (int c = 0; mask >> c; c++) {
		if (!(mask >> c & 1))
			continue;
		const cut_plane & pl = cuts[c];
		const int32_t(*const from)[3] = cut_poly[cut_in];
		int32_t d[max_face_verts + max_cuts];
		int out = 0;
		for (int k = 0; k < n; k++) {
			d[k] = (pl.axis < 0 ? dot_q14(pl.n, from[k], 30) : from[k][pl.axis]) - pl.d;
			d[k] = pl.turned ? -d[k] : d[k];
			out += d[k] < 0;
		}
		if (!out)
			continue;
		if (out == n)
			return -1;
		any = true;
		int32_t(*const to)[3] = cut_poly[cut_in ^= 1];
		int m = 0;
		for (int k = 0; k < n; k++) {
			const int j = k + 1 == n ? 0 : k + 1;
			if (d[k] >= 0) {
				for (int i = 0; i < 3; i++)
					to[m][i] = from[k][i];
				m++;
			}
			if ((d[k] >= 0) != (d[j] >= 0)) {
				// From the end in front of the plane, whichever side stays: both have the same point, to the last bit, or a
				// line of what is behind shows between them.
				const bool from_j = (d[k] < 0) != pl.turned;
				const int near = from_j ? j : k, far = from_j ? k : j;
				uint32_t num = static_cast<uint32_t>(pl.turned ? -d[near] : d[near]), den = num + static_cast<uint32_t>(pl.turned ? d[far] : -d[far]);
				while (den >> 16) {
					den >>= 1;
					num >>= 1;
				}
				const int32_t t = den ? static_cast<int32_t>((num << 15) / den) : 0;
				for (int i = 0; i < 3; i++)
					to[m][i] = from[near][i] + static_cast<int32_t>((static_cast<int64_t>(from[far][i] - from[near][i]) * t) >> 15);
				m++;
			}
		}
		n = m;
		if (n < 3)
			return -1;
	}
	return any ? n : all_of_it;
}

// n vertices at at, a piece of face fi: drawn as vertices 0 on, which are no other's this frame before or after.
constexpr uint16_t in_order[max_face_verts] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10 };
static_assert(max_face_verts == 11);
WARM_BRUSH void draw_piece(int fi, const int32_t (*at)[3], int n) {
	const int32_t * const all = verts;
	use_verts(at[0]);
	for (int k = 0; k < n; k++)
		vcache[k].frame = 0;
	draw_face(fi, in_order, n);
	for (int k = 0; k < n; k++)
		vcache[k].frame = 0;
	use_verts(all);
}

// A convex polygon of n vertices as a fan of as many of max_face_verts as it takes: calls each(its vertices, how many).
template <class Each> void in_fans(const int32_t (*poly)[3], int n, Each each) {
	if (n <= max_face_verts) {
		each(poly, n);
		return;
	}
	int32_t fan[max_face_verts][3];
	for (int first = 1; first + 1 < n; first += max_face_verts - 2) {
		const int count = n - first < max_face_verts - 1 ? n - first : max_face_verts - 1;
		memcpy(fan[0], poly[0], sizeof fan[0]);
		memcpy(fan[1], poly[first], count * sizeof fan[0]);
		each(fan, count + 1);
	}
}

// The pieces of entity who in leaf l, which link k is to, after the others of its: in the order of their faces.
COLD void add_pieces(int who, int l, link & k) {
	const brushes::one & b = brushes::now.list[who];
	brush_state & s = brush_of[who];
	const int num_cuts = find_cuts(who, l);
	k.first = s.num_pieces;
	const auto add = [&](int fi, const int32_t(*poly)[3], int n) {
		if (num_pieces == max_pieces) {
			brushes::now.left_out++;
			return;
		}
		piece & p = pieces[num_pieces++];
		s.num_pieces++;
		p = { static_cast<uint16_t>(fi), s.num_verts, static_cast<uint8_t>(n) };
		if (!poly)
			return;
		if (num_piece_verts + n > max_piece_verts) {
			p.n = to_cut;
			return;
		}
		memcpy(piece_verts[num_piece_verts], poly, n * sizeof piece_verts[0]);
		num_piece_verts += n;
		s.num_verts = static_cast<uint16_t>(s.num_verts + n);
	};
	// Down its part of the tree, leaving out what is wholly cut off. The nodes are numbered from the root down, the first child's before
	// the second's, and so are their faces.
	const int root = b.shape->node, last = nodes[root].firstface + b.shape->faces;
	for (int n = root; n < num_nodes && nodes[n].firstface < last; n++) {
		const map::node & nd = nodes[n];
		if (!nd.numfaces)
			continue;
		const int mask = num_cuts ? box_culled(cut_boxes, nd.mins, (1 << num_cuts) - 1) : 0;
		if (mask < 0)
			continue;
		for (int fi = nd.firstface; fi < nd.firstface + nd.numfaces; fi++) {
			const int left = mask ? cut_face(fi, mask) : all_of_it;
			if (left == all_of_it)
				add(fi, nullptr, all_of_it);
			else if (left > 0)
				in_fans(cut_poly[cut_in], left, [&](const int32_t(*poly)[3], int m) { add(fi, poly, m); });
		}
	}
	k.count = static_cast<uint16_t>(s.num_pieces - k.first);
}

COLD void link_under(int n, int who) {
	const brushes::one & b = brushes::now.list[who];
	while (n >= 0) {
		const map::node & nd = nodes[n];
		const int side = sides_of(planes[nd.plane], b);
		if (side == 2) {
			if (brush_of[who].top < 0)
				brush_of[who].top = static_cast<int16_t>(n);
			link_under(nd.children[0], who);
		}
		n = nd.children[side ? 1 : 0];
	}
	if (!~n) // in the solid
		return;
	if (!add_link(~n, static_cast<uint8_t>(who)))
		brushes::now.left_out++;
}

// Entity who's pieces, none yet, will go after everyone else's.
COLD void begin_pieces(int who) {
	brush_state & s = brush_of[who];
	s.piece = static_cast<uint16_t>(num_pieces);
	s.vert = static_cast<uint16_t>(num_piece_verts);
	s.num_pieces = s.num_verts = 0;
}

// Entity who cut to every leaf it is linked to, to keep.
COLD void keep_pieces(int who) {
	begin_pieces(who);
	for (const uint16_t head : link_at)
		for (int k = head; k != no_link; k = links[k].next)
			if (links[k].who == who)
				add_pieces(who, links[k].leaf, links[k]);
	brush_of[who].as = cut::kept;
}

// Those that have moved, or are new, linked where they are now, if they could be seen there: till then their old links
// do no harm, as hidden() tests the box where it is now. All are cut as the map loads, so that left_out tells whether
// there is room for them.
WARM_BRUSH void link_moved() {
	for (int i = 0; i < brushes::now.count; i++) {
		brushes::one & b = brushes::now.list[i];
		brush_state & s = brush_of[i];
		if (!b.moved && !s.stale && (s.as == cut::at_rest || s.as == cut::kept))
			continue; // most of them, most frames
		if (!b.shape->faces)
			continue;
		const bool loading = s.as == cut::never;
		s.stale = s.stale || b.moved || loading;
		b.moved = false;
		if (!s.stale) {
			if (s.as == cut::moving)
				s.as = cut::at_rest;
			continue;
		}
		if (!loading && (!b.shown || box_culled(box_planes, b.mins, view_planes()) < 0))
			continue;
		if (!loading)
			drop_links(-1, static_cast<uint8_t>(i));
		if (s.num_pieces) {
			const int piece_end = s.piece + s.num_pieces, vert_end = s.vert + s.num_verts;
			memmove(pieces + s.piece, pieces + piece_end, (num_pieces - piece_end) * sizeof pieces[0]);
			memmove(piece_verts + s.vert, piece_verts + vert_end, (num_piece_verts - vert_end) * sizeof piece_verts[0]);
			num_pieces -= s.num_pieces;
			num_piece_verts -= s.num_verts;
			for (brush_state & o : brush_of)
				if (o.piece > s.piece) {
					o.piece = static_cast<uint16_t>(o.piece - s.num_pieces);
					o.vert = static_cast<uint16_t>(o.vert - s.num_verts);
				}
		}
		s = { -1, 0, 0, 0, 0, cut::moving, false };
		link_under(0, i);
		if (loading)
			keep_pieces(i);
	}
}

// The camera from where it is to where it is from an entity moved to at, or (way -1) back.
WARM_BRUSH void stand_off(const int32_t at[3], int way) {
	if (!(at[0] | at[1] | at[2]))
		return;
	for (int i = 0; i < 3; i++)
		cam[i] -= way * at[i];
	place_camera();
}

// Entity who's part in the leaf that k links it to, front to back.
constexpr int model_depth = 64; // convert.py's MAX_MODEL_DEPTH
struct model_step {
	int16_t far; // the child on the far side
	uint16_t own, own_end; // the node's own pieces that face the camera
	uint16_t far_from, far_end; // and those under far
};
model_step model_steps[model_depth] EWRAM_BSS;
WARM_BRUSH void draw_brush(const link & k) {
	const brushes::one & b = brushes::now.list[k.who];
	const brush_state & s = brush_of[k.who];
	const piece * const mine = pieces + s.piece;
	brush_now = k.who;
	stand_off(b.at, 1);
	const auto draw = [&](const piece & p) {
		if (p.n == all_of_it)
			draw_face(p.face);
		else if (p.n != to_cut)
			draw_piece(p.face, piece_verts + s.vert + p.at, p.n);
		else {
			const int left = cut_face(p.face, (1 << find_cuts(k.who, k.leaf)) - 1);
			if (left > 0)
				in_fans(cut_poly[cut_in], left, [&](const int32_t(*poly)[3], int m) { draw_piece(p.face, poly, m); });
		}
	};
	int n = b.shape->node, from = k.first, end = k.first + k.count, depth = 0;
	if (b.shape->convex)
		for (n = -1; from < end && lines_left > 0; from++) {
			const map::face & f = faces[mine[from].face];
			if (side_of(planes[f.plane], cam) == f.side)
				draw(mine[from]);
		}
	for (;;) {
		while (from < end && n >= 0 && depth < model_depth) {
			const map::node & nd = nodes[n];
			const int side = side_of(planes[nd.plane], cam);
			// Its own, then those under its first child, then its second.
			int own_end = from;
			while (own_end < end && mine[own_end].face < nd.firstface + nd.numfaces)
				own_end++;
			int second = end;
			if (nd.children[1] >= 0)
				for (const int first = nodes[nd.children[1]].firstface; second > own_end && mine[second - 1].face >= first;)
					second--;
			model_step & at = model_steps[depth++];
			at = { nd.children[side ^ 1], static_cast<uint16_t>(from), static_cast<uint16_t>(own_end),
				static_cast<uint16_t>(side ? own_end : second), static_cast<uint16_t>(side ? second : end) };
			while (at.own < own_end && faces[mine[at.own].face].side != side)
				at.own++;
			from = side ? second : own_end;
			end = side ? end : second;
			n = nd.children[side];
		}
		if (!depth || lines_left <= 0)
			break;
		const model_step & at = model_steps[--depth];
		const int side = at.own < at.own_end ? faces[mine[at.own].face].side : 0;
		for (int i = at.own; i < at.own_end; i++) {
			const piece & p = mine[i];
			if (faces[p.face].side == side)
				draw(p);
		}
		n = at.far;
		from = at.far_from;
		end = at.far_end;
	}
	stand_off(b.at, -1);
}

WARM_BRUSH bool drawn_before(const brushes::one & a, const brushes::one & b) {
	const int32_t eye[3] = { cam[0] >> 16, cam[1] >> 16, cam[2] >> 16 };
	int32_t box[4][3];
	for (int i = 0; i < 3; i++) {
		box[0][i] = a.mins[i];
		box[1][i] = a.maxs[i];
		box[2][i] = b.mins[i];
		box[3][i] = b.maxs[i];
	}
	return brushes::before(eye, box[0], box[1], box[2], box[3]);
}

// The entities found to be out of view or behind what is drawn, a bit each: in every other leaf they are in too, this frame.
uint8_t brush_hidden[(brushes::max + 7) / 8] EWRAM_BSS;
WARM bool hidden(int who) {
	constexpr int worth_a_test = 5; // faces, for box_occluded
	uint8_t & bits = brush_hidden[who >> 3];
	const uint8_t bit = static_cast<uint8_t>(1 << (who & 7));
	const brushes::one & b = brushes::now.list[who];
	if (!(bits & bit) && (box_culled(box_planes, b.mins, view_planes()) < 0 || (b.shape->faces >= worth_a_test && box_occluded(b.mins, b.maxs))))
		bits |= bit;
	return bits & bit;
}

// The walk is at leaf l, which something is linked to: the entities in it, nearest first, and the sprites.
WARM void leaf_here(int l) {
	constexpr int most = 16;
	link * here[most];
	int n = 0;
	bool sprites = false;
	for (int k = link_at[l % link_buckets]; k != no_link; k = links[k].next) {
		if (links[k].leaf != l)
			continue;
		const uint8_t who = links[k].who;
		if (who == sprites_here) {
			sprites = leaf_reached != nullptr;
			continue;
		}
		if (brushes::now.list[who].shown && (links[k].count || brush_of[who].as != cut::kept) && n < most && !hidden(who))
			here[n++] = &links[k];
	}
	while (n && lines_left > 0) {
		int first = 0; // one that no other hides
		for (int k = 1; k < n; k++)
			if (!drawn_before(brushes::now.list[here[first]->who], brushes::now.list[here[k]->who]) &&
			    drawn_before(brushes::now.list[here[k]->who], brushes::now.list[here[first]->who]))
				first = k;
		brush_next = &brushes::now.list[here[first]->who];
		if (sprites)
			leaf_reached(l);
		const int who = here[first]->who;
		brush_state & s = brush_of[who];
		if (s.as == cut::at_rest)
			keep_pieces(who);
		const bool moving = s.as == cut::moving;
		if (moving) {
			begin_pieces(who);
			add_pieces(who, l, *here[first]);
		}
		draw_brush(*here[first]);
		if (moving) { // its next leaf's go in their place
			num_pieces = s.piece;
			num_piece_verts = s.vert;
			s.num_pieces = s.num_verts = 0;
		}
		here[first] = here[--n];
	}
	brush_next = nullptr;
	if (sprites)
		leaf_reached(l);
}

// Whether node n, which is due a test, is hidden: if not, it is due none for a while.
WARM bool node_hidden(int n) {
	if (box_occluded(nodes[n].mins, nodes[n].maxs)) {
		TALLY(nodes_occluded);
		return true;
	}
	occ_due[n >> 3] &= static_cast<uint8_t>(~(1 << (n & 7)));
	return false;
}

#ifdef __arm__
// The walk from the root, in ARM (walk_arm.s): what the C below does, in the same order.
WARM_ARM int node_side(int n) { return side_exactly(planes[nodes[n].plane], cam); }
extern "C" void walk_arm(walk_consts_t * consts, int planes_left);
COLD void walk_all(int planes_left) {
	walk_consts_t & w = walk_consts;
	for (int i = 0; i < 3; i++)
		w.cam_q4[i] = cam[i] >> 12;
	w.nodes = nodes;
	w.node_frame = node_frame;
	w.leaves = leaves;
	w.leaf_frame = leaf_frame;
	w.planes = planes;
	w.faces = faces;
	w.face_frame = face_frame;
	w.marks = marks;
	w.leaf_watch = leaf_watch;
	w.occ_due = occ_due;
	w.lines_left = &lines_left;
	w.leaf_here = leaf_here;
	w.node_hidden = node_hidden;
	w.node_side = node_side;
	w.vis_frame = vis_frame;
	w.frame = frame;
	walk_arm(&w, planes_left);
}
#else
void walk(int n, int planes_left) {
	if (lines_left <= 0)
		return;
	if (n < 0) {
		int l = ~n;
		if (leaf_frame[l] != vis_frame)
			return;
		const map::leaf & lf = leaves[l];
		if (planes_left && lf.nummarks > few_marks && box_culled(box_planes, lf.mins, planes_left) < 0)
			return;
		for (int i = 0; i < lf.nummarks; i++)
			face_frame[marks[lf.firstmark + i]] = frame;
		if (leaf_watch[l >> 3] & (1 << (l & 7)))
			leaf_here(l);
		return;
	}
	if (node_frame[n] != vis_frame)
		return;
	const map::node & nd = nodes[n];
	if (planes_left && (planes_left = box_culled(box_planes, nd.mins, planes_left)) < 0)
		return;
	if ((occ_due[n >> 3] & (1 << (n & 7))) && node_hidden(n))
		return;
	TALLY(nodes_walked);
	const int side = side_of(planes[nd.plane], cam);
	walk(nd.children[side], planes_left);
	if (lines_left <= 0)
		return;
	for (int i = 0; i < nd.numfaces; i++) {
		int fi = nd.firstface + i;
		if (face_frame[fi] != frame)
			continue;
		if (faces[fi].side != side)
			continue; // facing away
		TICK(prof_walk);
		draw_face(fi);
		if (lines_left <= 0)
			return;
	}
	walk(nd.children[side ^ 1], planes_left);
}
inline void walk_all(int planes_left) { walk(0, planes_left); }
#endif

// Paint what nothing covered in rows y0 to y1, in colour index: with fog, what is past the far
// plane, in the fog's colour; else black; with ground, the sky
// in the rows it can't reach, 0 ("undrawn", for the ground's pass) in the rest, then the sky above
// where it did reach. Two pixels a word where it can.
typedef uint32_t __attribute__((may_alias)) word_alias;
NOINLINE void fill_gaps(int y0, int y1, int index) {
#ifdef RENDER_WIDE // a byte a pixel
	for (int y = y0; y < y1; y++) {
		const scanline & L = lines[y];
		if (L.n != line_full)
			for (int i = 0; i < L.n; i++)
				memset(fb + y * width + L.s[i], index, L.e[i] - L.s[i]);
	}
#else
	const uint16_t c = static_cast<uint16_t>(index | index << 8);
	static uint32_t cc; // in memory, for the DMA to read
	cc = c | static_cast<uint32_t>(c) << 16;
	for (int y = y0; y < y1; y++) {
		const int first = y;
		scanline & L = lines[y];
		if (L.n == line_full)
			continue;
		for (int i = 0; i < L.n; i++) {
			uint16_t * p = fb + first * width + L.s[i];
			if (L.e[i] - L.s[i] == width) // a row wholly open: with those like it below, in one go
				while (y + 1 < y1 && lines[y + 1].n == 1 && lines[y + 1].e[0] - lines[y + 1].s[0] == width)
					y++;
			uint16_t * e = fb + y * width + L.e[i];
			if (p < e && (reinterpret_cast<uintptr_t>(p) & 2))
				*p++ = c;
			int words = static_cast<int>(e - p) >> 1;
#if defined(__arm__)
			if (words) {
				run_dma(dma::fill, &cc, p, static_cast<uint32_t>(words));
				p += 2 * words;
			}
#else
			for (; words; words--, p += 2)
				*reinterpret_cast<word_alias *>(p) = cc;
#endif
			if (p < e)
				*p = c;
		}
	}
#endif
}

// Paint the sky where nothing covered it in rows y0 to y1, on a map with ground: the panorama's rows of
// one colour, those by the horizon, as fill_gaps does.
IWRAM_DRAW void paint_sky(int y0, int y1) {
	for (; panorama && y0 < y1 && sky_v[y0] >= panorama->plain; y0++) {
		const scanline & L = lines[y0];
		if (L.n != line_full)
			for (int i = 0; i < L.n; i++)
				draw_sky(y0, L.s[i], L.e[i]);
	}
	fill_gaps(y0, y1, ground::sky_index());
}

// The faces in node n's subtree, counting a face once for each leaf that marks it: what an
// occlusion test there could save. Marks occ_worth.
COLD int count_faces(int n) {
	if (n < 0)
		return leaves[~n].nummarks;
	const map::node & nd = nodes[n];
	int count = nd.numfaces + count_faces(nd.children[0]) + count_faces(nd.children[1]);
	if (count >= OCC_MIN_FACES)
		occ_worth[n >> 3] |= 1 << (n & 7);
	return count;
}

// light_row: the fast_rows rows with the most faces copied to where they read fast, in order.
COLD void keep_light_rows(const uint8_t * rows) {
	int faces_at[map::light_levels] = {};
	for (int i = 0; i < num_faces; i++)
		faces_at[faces[i].light]++;
	int kept = 0;
	for (int l = 0; l < map::light_levels; l++) {
		int more = 0; // rows with a better claim
		for (int k = 0; k < map::light_levels; k++)
			more += faces_at[k] > faces_at[l] || (faces_at[k] == faces_at[l] && k < l);
		light_row[l] = rows + l * 256;
		if (more < fast_rows) {
			uint8_t * const to = fast_row(kept++);
			for (int i = 0; i < 256; i += 2) { // VRAM takes no single bytes
				const uint16_t two = static_cast<uint16_t>(light_row[l][i] | light_row[l][i + 1] << 8);
				memcpy(__builtin_assume_aligned(to + i, 2), &two, 2);
			}
			light_row[l] = to;
		}
	}
}

template <class T> const T * section(const uint8_t * blob, int s) {
	return reinterpret_cast<const T *>(blob + hdr->sec[s].offset);
}

} // namespace

#ifdef __arm__
COLD void texture_slots(uint8_t * at, int n) {
	num_slots = num_seen = n < max_slots ? n : max_slots;
	for (int i = 0; i < num_slots; i++)
		seen[i] = { at + i * texture_size, 0, -1 };
}
#endif

COLD bool init(const uint8_t * blob, uint8_t * tex_ram, uint32_t tex_ram_size) {
	hdr = reinterpret_cast<const map::header *>(blob);
	if (hdr->magic != map::blob_magic || hdr->version != map::blob_version)
		return false;
	planes = section<map::plane>(blob, map::sec_planes);
	nodes = section<map::node>(blob, map::sec_nodes);
	leaves = section<map::leaf>(blob, map::sec_leaves);
	marks = section<uint16_t>(blob, map::sec_marks);
	faces = section<map::face>(blob, map::sec_faces);
	faceverts = section<uint16_t>(blob, map::sec_faceverts);
	verts = section<int32_t>(blob, map::sec_verts);
	textures = section<map::texture>(blob, map::sec_textures);
	texdata = section<uint8_t>(blob, map::sec_texdata);
	vis = section<uint8_t>(blob, map::sec_vis);
	pal = section<uint16_t>(blob, map::sec_palette);
	cams = section<map::camera>(blob, map::sec_cameras);
	num_nodes = hdr->sec[map::sec_nodes].count;
	num_leaves = hdr->sec[map::sec_leaves].count;
	num_faces = hdr->sec[map::sec_faces].count;
	num_verts = hdr->sec[map::sec_verts].count;
	num_cams = hdr->sec[map::sec_cameras].count;
	if (num_nodes > max_nodes || num_leaves > max_leaves || num_faces > max_faces || num_verts > 65535 ||
	    hdr->sec[map::sec_textures].count > max_textures)
		return false;
#ifdef RENDER_LIGHT
	lightmaps = nullptr;
	if (hdr->sec[map::sec_lights].count == static_cast<uint32_t>(num_faces) && num_faces) {
		lightmaps = section<map::light_map>(blob, map::sec_lights);
		light_bytes = reinterpret_cast<const uint8_t *>(lightmaps + num_faces);
	}
#endif
	for (uint32_t i = 0; i < hdr->sec[map::sec_textures].count; i++)
		if (textures[i].w != 64 || textures[i].h != 64)
			return false;
	if (tex_ram && hdr->sec[map::sec_texdata].count <= tex_ram_size) {
		memcpy(tex_ram, texdata, hdr->sec[map::sec_texdata].count);
		texdata = tex_ram;
	}
#ifdef __arm__
	for (int i = 0; i < num_slots; i++)
		seen[i].t = -1; // the last map's
	num_seen = num_slots;
#endif
#ifndef RENDER_DEPTH
	find_flat_texels(static_cast<int>(hdr->sec[map::sec_textures].count));
	find_gone_depths();
#endif
	blends = section<uint8_t>(blob, map::sec_blends);
	brushes::find(blob);
	clear_links();
	num_kept = 0;
	vis_leaf = -1;
	vis_frame = 255; // the first marking clears the last map's
	memset(occ_worth, 0, sizeof(occ_worth));
	count_faces(0);
	memcpy(occ_due, occ_worth, sizeof occ_due);
	keep_light_rows(section<uint8_t>(blob, map::sec_colormap));
	panorama = hdr->sec[map::sec_sky].count ? section<map::sky>(blob, map::sec_sky) : nullptr;
	far_z = fog_start_z = INT32_MAX;
	fog_index = 0;
	if (hdr->sec[map::sec_fog].count) {
		const map::fog & fg = *section<map::fog>(blob, map::sec_fog);
		if (fg.bins > max_fog_bins || fg.levels != hdr->sec[map::sec_fogmaps].count)
			return false;
		fogmaps = section<uint8_t>(blob, map::sec_fogmaps);
		far_z = fg.end;
		fog_start_z = fg.start;
		fog_g = fg.g;
		fog_c = fg.c;
		fog_k = fg.k;
		fog_bins = fg.bins;
		fog_bin_bits = fg.bin_bits;
		fog_index = fg.index;
		fog_levels = fg.levels;
		memcpy(fog_bin_level, fg.level, fg.bins + 1);
	}
	if (!ground::init(hdr, blob))
		return false;
	memset(flat_sky, ground::sky_index(), sizeof flat_sky);
	memcpy(recip_tab, recip_rom, sizeof(recip_tab));
	for (int i = 1; i < seg_len; i++)
		inv_len[i] = (65536 + i / 2) / i;
	frame = 0;
	set_view(max_rows, 120);
	return true;
}

#ifdef RENDER_WIDE
COLD void set_view(int rows, int focal, int columns) {
	width = columns * rows <= max_cells && (columns == 120 || columns == 240) ? columns : 120;
#else
COLD void set_view(int rows, int focal) {
#endif
	vh = rows;
	fy = focal;
	cy = rows / 2;
	cb = rows - cy;
	ky = 240 / focal;
	ground::set_view(rows, focal);
	// Column x looks atan((x + 1/2) / (width / 2) - 1) aside: the panorama's column c that way, from the
	// view's left edge, is the last whose own left edge isn't past it.
	constexpr int step = 1024 / map::sky_columns, eighth = map::sky_columns / 8;
	static int made_for EWRAM_BSS; // the width: a view may only have other rows
	for (int x = 0, c = 0; width != made_for && x < width; x++) {
		const int32_t aside = 2 * x + 1 - width; // over width
		while (c < 2 * eighth - 1 && sinq((c + 1 - eighth) * step) * width <= aside * cosq((c + 1 - eighth) * step))
			c++;
		sky_col[x] = static_cast<uint8_t>(c);
	}
	made_for = width;
	sky_v_cy = INT32_MIN;
}

COLD int view_rows() { return vh; }
COLD void set_sky_time(uint32_t ticks) { sky_time = ticks; }
COLD const uint8_t * sky_row(int y) { return panorama ? panorama_row(y) : flat_sky; }
COLD const uint8_t * sky_columns() { return sky_col; }
COLD int point_leaf(const int32_t pos[3]) { return leaf_at(pos); }
WARM void watch_leaf(int l, bool on) {
	if (l <= 0 || l >= max_leaves)
		return;
	if (on)
		add_link(l, sprites_here);
	else
		drop_links(l, sprites_here);
}
COLD bool reached(const int32_t pos[3]) {
	if (!brush_next)
		return true;
	int32_t eye[3], at[3], lo[3], hi[3];
	for (int i = 0; i < 3; i++) {
		eye[i] = cam[i] >> 16;
		at[i] = pos[i] >> 16;
		lo[i] = brush_next->mins[i];
		hi[i] = brush_next->maxs[i];
	}
	return !brushes::before(eye, lo, hi, at, at);
}
// The first part of IWRAM is the drawing's (lines, span_arm.s and the others) only while a frame is drawn,
// till the last of its kept faces is: the rest of the time it is the physics' (gba.ld). DMA 3 brings
// the physics from the cartridge, then what they were over of the drawing's code; lines, first, need nothing put
// back: open_lines starts them afresh.
#ifdef __arm__
} // namespace renderer
extern "C" const uint8_t __load_start_iwram_draw[], __load_start_iwram_physics[];
extern "C" uint8_t __iwram_physics_start[], __iwram_physics_end[], __draw_code_start[], __draw_code_end[];
namespace renderer {
bool drawing_in EWRAM_BSS; // whose it is now
COLD void drawing_code(bool in) {
	if (in == drawing_in)
		return;
	drawing_in = in;
	const uint8_t * from = __load_start_iwram_physics;
	uint8_t * to = __iwram_physics_start, * end = __iwram_physics_end;
	if (in) {
		from = __load_start_iwram_draw + (__draw_code_start - to);
		to = __draw_code_start;
		end = end < __draw_code_end ? end : __draw_code_end;
	}
	if (to >= end)
		return;
	copy_words(from, to, static_cast<uint32_t>(end - to) >> 2);
}
#else
inline void drawing_code(bool) {}
#endif
WARM void through_later(bool on) { kept_wait = on; }
WARM int through_count() { return num_kept; }
WARM_BRUSH void draw_through(int left) {
	while (num_kept > left) {
		const kept_face & k = kept[--num_kept];
		const uint8_t * p = kept_runs + k.at;
		for (int y = k.y0; y < k.y1; y++) {
			scanline & L = lines[y];
			const int n = *p++;
			L.n = static_cast<uint8_t>(n ? n : line_full);
			for (int i = 0; i < n; i++) {
				L.s[i] = *p++;
				L.e[i] = *p++;
			}
		}
		const brushes::one & b = brushes::now.list[k.who];
		stand_off(b.at, 1);
		draw_face(k.face);
		stand_off(b.at, -1);
		for (int y = k.y0; y < k.y1; y++)
			lines[y].n = line_full;
	}
	if (!num_kept)
		drawing_code(false);
}
// In IWRAM, as the walk is.
bool open_mask(int x0, int x1, int y0, int y1, uint32_t * out) {
	uint32_t any = 0;
	for (int y = y0; y < y1; y++, out += mask_words) {
		const scanline & L = lines[y];
		for (int w = 0; w < mask_words; w++)
			out[w] = 0;
		if (L.n == line_full)
			continue;
		for (int i = 0; i < L.n; i++) {
			int a = L.s[i] > x0 ? L.s[i] : x0;
			const int b = L.e[i] < x1 ? L.e[i] : x1;
			while (a < b) { // bits [a, b), a word at a time
				const int w = a >> 5, end = (w + 1) << 5;
				uint32_t bits = ~0u << (a & 31);
				if (b < end)
					bits &= (1u << (b & 31)) - 1;
				out[w] |= bits;
				any |= bits;
				a = end;
			}
		}
	}
	return any;
}
COLD const uint16_t * palette() { return pal; }
COLD int num_cameras() { return num_cams; }
#ifdef RENDER_DEPTH
void keep_depth(bool on) { depth_wanted = on; }
#endif
#ifdef RENDER_LIGHT
void set_lighting(bool on) { light_on = on; }
bool has_lightmaps() { return lightmaps != nullptr; }
#endif

WARM_ARM void to_view(const int32_t p[3], int32_t v[3]) {
	int32_t q[3] = { p[0] >> 12, p[1] >> 12, p[2] >> 12 }; // as transform(): Q4 against Q14
	v[0] = ((q[0] * cR[0] + q[1] * cR[1] + q[2] * cR[2]) >> 2) - cam_view[0];
	v[1] = ((q[0] * cD[0] + q[1] * cD[1] + q[2] * cD[2]) >> 2) - cam_view[1];
	v[2] = ((q[0] * cF[0] + q[1] * cF[1] + q[2] * cF[2]) >> 2) - cam_view[2];
}
COLD int centre_row() { return cy; }
COLD int focal_rows() { return fy; }
COLD int fog_of(int32_t z) { return z >= fog_start_z && fog_levels ? fog_level_z(z) * 256 / fog_levels : 0; }
COLD uint16_t fog_colour() { return pal[fog_index]; }
WARM int32_t far_plane() { return far_z; }

COLD camera get_camera(int i) {
	const map::camera & c = cams[i];
	return camera { { c.pos[0], c.pos[1], c.pos[2] }, c.yaw, c.pitch };
}

// sky_v and sky_u, for a view that faces yaw, its pitch's sine and cosine sp and cp.
COLD static void aim_sky(int yaw, int32_t sp, int32_t cp) {
	const int turned = static_cast<int>((sky_time * static_cast<uint32_t>(panorama->drift)) >> 16);
	sky_u = (turned - (yaw * map::sky_columns >> 10) - map::sky_columns / 8) & (map::sky_columns - 1);
	if (cy == sky_v_cy && sp == sky_v_sp) // as most frames
		return;
	sky_v_cy = cy;
	sky_v_sp = sp;
	for (int y = 0; y < vh; y++) {
		// The way the row's middle faces, up and ahead, Q12 and 2 fy long.
		const int32_t over = 2 * (cy - y) - 1;
		const int32_t up = (2 * fy * sp + over * cp) >> 2, ahead = (2 * fy * cp - over * sp) >> 2;
		// Past overhead, down the other side.
		const int32_t whole = up + ((ahead < 0 ? -ahead : ahead) * map::sky_bend_halves >> 1);
		int v = 0;
		if (up > 0) {
			int sh;
			const int32_t r = recip_call(static_cast<uint32_t>(whole), &sh);
			v = static_cast<int>((static_cast<int64_t>(up * map::sky_rows) * r) >> sh);
		}
		sky_v[y] = static_cast<uint8_t>(v < map::sky_rows ? v : map::sky_rows - 1);
	}
}

COLD void aim(const camera & c) {
	view_yaw = c.yaw;
	for (int i = 0; i < 3; i++)
		cam[i] = c.pos[i];
	int32_t sy = sinq(c.yaw), cyaw = cosq(c.yaw), sp = sinq(c.pitch), cp = cosq(c.pitch);
	cy = vh / 2;
	if (ground::present()) { // the pitch as a shear: the horizon moves, the view stays level
		int shear = cp > 0 ? fy * sp / cp : vh;
		cy += shear < -vh ? -vh : shear > vh ? vh : shear;
		sp = 0;
		cp = 1 << 14;
#ifndef RENDER_DEPTH
		ground::look(cam, c.yaw, cy);
#endif
	}
	cb = vh - cy;
	cF[0] = -((sy * cp) >> 14);
	cF[1] = sp;
	cF[2] = -((cyaw * cp) >> 14);
	cR[0] = cyaw;
	cR[1] = 0;
	cR[2] = -sy;
	cD[0] = -((sy * sp) >> 14);
	cD[1] = -cp;
	cD[2] = -((cyaw * sp) >> 14);
	int32_t frustum[5][3]; // world-space inward normals of the side planes, then the far plane
	for (int i = 0; i < 3; i++) {
		frustum[0][i] = cF[i] + cR[i]; // left:   z + x >= 0
		frustum[1][i] = cF[i] - cR[i]; // right:  z - x >= 0
		frustum[2][i] = cy * cF[i] + fy * cD[i]; // top:    cy z + fy y >= 0
		frustum[3][i] = cb * cF[i] - fy * cD[i]; // bottom: cb z - fy y >= 0
		frustum[4][i] = -cF[i]; // far: far - z >= 0
		aR[i] = cR[i] < 0 ? -cR[i] : cR[i];
		aD[i] = cD[i] < 0 ? -cD[i] : cD[i];
		aF[i] = cF[i] < 0 ? -cF[i] : cF[i];
	}
	if (panorama)
		aim_sky(c.yaw, sp, cp); // after the horizon, cy
	place_camera();
	set_box_planes(frustum);
}

void render(const camera & c, pixel * target) {
	aim(c);
	render(target);
}

// Every row undrawn. In IWRAM.
NOINLINE void open_lines() {
	for (scanline * L = lines, * const end = lines + vh; L < end; L++) {
		L->n = 1;
		L->s[0] = 0;
		L->e[0] = width;
	}
	lines_left = vh;
}

WARM void render(pixel * target) {
	fb = target;
	stats = frame_stats {};
	if (++frame == 0) { // stamps wrapped: forget every old one
		memset(face_frame, 0, num_faces);
		for (view_vert & v : vcache)
			v.frame = 0;
		frame = 1;
	}
	prof_last = clock();
	ground::unwatch(); // the sprites' depths are this frame's (ground.h's watch)
#ifdef RENDER_DEPTH
	depth_on = ground::present() || depth_wanted;
	if (depth_on) // the sky keeps 0: nothing is farther
		memset(zbuf, 0, sizeof(uint16_t) * width * vh);
#else
	near_on = ground::present();
	if (near_on)
		memset(near_w, 0, (vh + 3) / 4 * near_stride);
	near_face.f = nullptr;
	far_w = 255;
#endif
	keep_textures();
	link_moved();
	memset(brush_hidden, 0, sizeof brush_hidden);
	num_kept = kept_used = 0;
	keeping = true;
	drawing_code(true);
	set_face_consts(); // after the frame's number, and aim()
	open_lines();
	for (int i = frame % occ_turns; i < max_nodes / 8; i += occ_turns)
		occ_due[i] = occ_worth[i];
	mark_visible(leaf_at(cam));
	TICK(prof_mark);
	walk_all(view_planes());
	TICK(prof_walk);
	// The rows above any the ground can reach are sky at once; the rest is undrawn, for the ground.
	const int sky_rows = ground::present() ? ground::reach(INT32_MAX) : 0;
	paint_sky(0, sky_rows);
	fill_gaps(sky_rows, vh, ground::present() ? 0 : fog_index);
	TICK(prof_fill);
#ifdef RENDER_DEPTH
	const bool ground_left = lines_left || depth_on; // with depth, ground can hide the BSP anywhere
#else
	const bool ground_left = lines_left || far_w < 255; // else the BSP has drawn every pixel, and near
#endif
	if (ground_left && ground::present()) {
		uint32_t t0 = clock();
		int top = ground::draw(fb, cam, view_yaw, cy, lines_left != 0);
		paint_sky(sky_rows, top);
		stats.ground_cycles = clock() - t0;
	}
	keeping = false;
	if (num_kept) // draw_through opens the rows of each
		for (int y = 0; y < vh; y++)
			lines[y].n = line_full;
	if (!kept_wait || !num_kept)
		draw_through(0);
	TICK(prof_ground);
}

} // namespace renderer

#ifdef __arm__
// What span_arm.s needs of the renderer's own. In IWRAM (.data).
struct span_globals_t {
	renderer::pixel ** fb;
	renderer::scanline * lines;
	uint8_t (*edges)[renderer::max_rows];
	const int32_t * recip; // recip_tab less 256 entries: 1/x by its top 10 bits
	const int32_t * inv_len; // and 16 entries
	int * lines_left;
	decltype(&renderer::draw_span_c) slow;
};

extern "C" span_globals_t span_globals;
span_globals_t span_globals = { &renderer::fb, renderer::lines, renderer::edges, renderer::recip_tab - 256, renderer::inv_len + 16,
	                            &renderer::lines_left, renderer::draw_span_c };

// Every offset and size that the .s files (render_arm.inc, and each one's own) have as a number.
namespace renderer {
#define AT(type, field, at) static_assert(offsetof(type, field) == at, "the .s files read it there")
AT(active_face, f, 0);
AT(active_face, mode, 5);
AT(active_face, au, 8);
AT(active_face, bu, 12);
AT(active_face, cu, 16);
AT(active_face, av, 20);
AT(active_face, bv, 24);
AT(active_face, cv, 28);
AT(active_face, duv, 32);
AT(active_face, qa, 36);
AT(active_face, qb, 40);
AT(active_face, qc, 44);
AT(active_face, ua, 48);
AT(active_face, ub, 52);
AT(active_face, uc, 56);
AT(active_face, va, 60);
AT(active_face, vb, 64);
AT(active_face, vc, 68);
AT(active_face, ushift, 72);
AT(active_face, vshift, 76);
AT(active_face, tex, 80);
AT(active_face, cmap, 84);
AT(face_consts_t, cache_tag, 0);
AT(face_consts_t, frame, 4);
AT(face_consts_t, own, 8);
AT(face_consts_t, verts, 16);
AT(face_consts_t, forward, 20);
AT(face_consts_t, right, 36);
AT(face_consts_t, down, 48);
AT(face_consts_t, fy, 64);
AT(face_consts_t, cy, 68);
AT(face_consts_t, cb, 72);
AT(face_consts_t, far_z, 76);
AT(face_consts_t, recip, 80);
AT(face_consts_t, fy_again, 84);
AT(face_consts_t, cy_16, 88);
AT(face_consts_t, vh, 92);
AT(face_consts_t, faces, 96);
AT(face_consts_t, faceverts, 100);
AT(face_consts_t, gone, 104);
AT(face_consts_t, sv, 108);
AT(face_consts_t, lines, 112);
AT(face_consts_t, edges, 116);
AT(face_consts_t, polys, 120);
AT(face_consts_t, pv, 124);
AT(face_consts_t, transform, 128);
AT(face_consts_t, show, 132);
AT(face_consts_t, shape, 136);
AT(face_consts_t, cam_at, 172);
AT(face_consts_t, ky, 184);
AT(face_consts_t, y0, 188);
AT(face_consts_t, planes, 192);
AT(face_consts_t, whole, 196);
AT(face_shape, xmin, 0);
AT(face_shape, ymin, 4);
AT(face_shape, xmax, 8);
AT(face_shape, ymax, 12);
AT(face_shape, ys, 16);
AT(face_shape, ye, 20);
AT(face_shape, y, 24);
AT(face_shape, first, 28);
AT(face_shape, n, 32);
AT(view_vert, x, 0);
AT(view_vert, y, 4);
AT(view_vert, z, 8);
AT(view_vert, out, 12);
AT(view_vert, frame, 13);
AT(view_vert, id, 14);
AT(view_vert, sx, 16);
AT(view_vert, sy, 20);
AT(walk_consts_t, box, 0);
AT(walk_consts_t, cam_q4, 120);
AT(walk_consts_t, nodes, 132);
AT(walk_consts_t, node_frame, 136);
AT(walk_consts_t, leaves, 140);
AT(walk_consts_t, leaf_frame, 144);
AT(walk_consts_t, planes, 148);
AT(walk_consts_t, face_frame, 152);
AT(walk_consts_t, frame, 156);
AT(walk_consts_t, faces, 160);
AT(walk_consts_t, marks, 164);
AT(walk_consts_t, leaf_watch, 168);
AT(walk_consts_t, occ_due, 172);
AT(walk_consts_t, lines_left, 176);
AT(walk_consts_t, leaf_here, 180);
AT(walk_consts_t, node_hidden, 184);
AT(walk_consts_t, node_side, 188);
AT(walk_consts_t, vis_frame, 192);
AT(walk_consts_t, cur, 196);
AT(walk_consts_t, sp, 200);
AT(span_globals_t, fb, 0);
AT(span_globals_t, lines, 4);
AT(span_globals_t, edges, 8);
AT(span_globals_t, recip, 12);
AT(span_globals_t, inv_len, 16);
AT(span_globals_t, lines_left, 20);
AT(span_globals_t, slow, 24);
AT(box_plane, n, 0);
AT(box_plane, d, 12);
AT(map::node, plane, 0);
AT(map::node, children, 2);
AT(map::node, mins, 6);
AT(map::node, maxs, 12);
AT(map::node, firstface, 18);
AT(map::node, numfaces, 20);
AT(map::leaf, mins, 4);
AT(map::leaf, maxs, 10);
AT(map::leaf, firstmark, 16);
AT(map::leaf, nummarks, 18);
AT(map::face, plane, 0);
AT(map::face, side, 2);
AT(map::face, firstvert, 4);
AT(map::face, numverts, 6);
AT(map::face, flags, 10);
AT(map::face, s, 12);
AT(map::face, soff, 24);
AT(map::face, t, 28);
AT(map::face, toff, 40);
AT(map::plane, n, 0);
AT(map::plane, dist, 12);
AT(scanline, n, 0);
#undef AT
static_assert(sizeof(scanline) == 25 && sizeof(view_vert) == 24 && sizeof(view_pos) == 12 && sizeof(screen_pos) == 8 &&
              sizeof(box_plane) == 24 && sizeof(map::face) == 44 && sizeof(map::node) == 24 && sizeof(map::leaf) == 24 &&
              sizeof(map::plane) == 16);
static_assert(max_rows == 160 && width == 120 && max_gaps == 12 && line_full == 0xFF && max_poly == 17 && vcache_size == 4096 &&
              near_z == 4 << 16 && gone_bits == 4 && mode_persp == 0 && mode_affine == 1 && map::face_through == 0xF2 &&
              box_slack == 1 << 15 && few_marks == 3 && side_close == 8 << 16);
} // namespace renderer
#endif
