// A software BSP renderer for the GBA: a front-to-back BSP walk over the PVS (with frustum and
// occlusion culling), a per-scanline list of undrawn runs so no pixel is drawn twice, and
// textured spans: affine for faces whose depth hardly varies, otherwise exact every 16 pixels
// and linear between. Integer only, so the PC build draws the same pixels as the GBA.
#pragma once
#include <stdint.h>

namespace renderer {

constexpr int max_rows = 160; // the most rows a view can have
#ifdef RENDER_WIDE
// The fx-CG50's build: a view of 120 or 240 columns (set_view), each pixel one byte, a palette
// index. The horizontal field of view is 90 degrees either way: a column is half as wide at 240.
constexpr int max_width = 240;
constexpr int max_cells = 240 * 148; // the most pixels a view can have: 240 x 148, or 120 x 160
extern int width; // this view's columns
typedef uint8_t pixel;
#else
// One view width: 120 logical pixels, each written as a pair on the GBA's 240-wide mode 4, so a
// pixel is a 16-bit cell holding its palette index twice.
constexpr int max_width = 120;
constexpr int width = 120;
constexpr int max_cells = width * max_rows;
typedef uint16_t pixel;
#endif
// A pixel of palette index c.
inline pixel pixel_of(uint32_t c) { return static_cast<pixel>(sizeof(pixel) == 1 ? c : c | c << 8); }
// at = pixel_of(c), in a frame. The GBA's is in mode 4's VRAM, where a byte written goes to both halves
// of its pair: an instruction less.
inline void put(pixel & at, uint32_t c) {
#if defined(__arm__)
	*reinterpret_cast<volatile uint8_t *>(&at) = static_cast<uint8_t>(c);
#else
	at = pixel_of(c);
#endif
}

struct camera {
	int32_t pos[3]; // Q16 map units
	int yaw, pitch; // 1024 to a turn; pitch up is positive. On a map with ground, pitch moves
	                // the horizon (a shear) rather than turning the view: see ground.cpp.
};

// Profile buckets: where a frame's cycles go, when profile is on.
enum profile_bucket {
	prof_mark, // finding the camera's leaf, marking the PVS
	prof_walk, // the BSP walk itself: node tests, frustum culls, face marking
	prof_face, // a face's vertices: transform, clip, project
	prof_edge, // walking its edges into per-row bounds
	prof_cover, // finding the rows' undrawn runs; and on the GBA the two above, which are one there (face_arm.s)
	prof_setup, // texture gradients, once per face that draws
	prof_span, // filling pixels
	prof_fill, // blacking out anything nothing covered
	prof_ground, // the ground and sky, on a map with ground
	prof_count
};

// Counters for the last frame. spans, segments and pixels (and the cycle buckets) are only
// counted when profile is on, in a build with RENDER_PROFILE. Elsewhere the
// checks are compiled out: at run time they cost the hot paths about 5%.
struct frame_stats {
	uint32_t nodes_walked, nodes_occluded;
	uint32_t faces_tried, faces_drawn, faces_affine;
	uint32_t spans, segments, pixels;
	uint32_t ground_cycles; // the ground and sky's pass, timed with clock() in every build
	uint32_t cycles[prof_count];
};

extern frame_stats stats;
#ifdef RENDER_PROFILE
constexpr bool profile_built = true;
#else
constexpr bool profile_built = false;
#endif
extern bool profile; // fill stats.cycles, timed with clock(): only if profile_built
extern uint32_t (*clock)(); // a cycle counter, set by the platform

// blob: the converter's output. tex_ram: where to copy the textures (fast RAM on the GBA), if
// they fit in tex_ram_size bytes; with nullptr, or if they don't, they are read in place.
bool init(const uint8_t * blob, uint8_t * tex_ram = nullptr, uint32_t tex_ram_size = 0);
// The view: how many rows to draw (from the top of fb), the vertical focal length in rows, and
// (with RENDER_WIDE) how many columns, 120 or 240, at most max_cells in all. 160 rows at 120 is
// the GBA's full screen with square pixels; 128 at 120 leaves a 32-row status bar; 80 at 60 is
// half the rows, for the display to show each one twice. Defaults to 160 at 120, 120 columns.
#ifdef RENDER_WIDE
void set_view(int rows, int focal, int columns = 120);
#else
void set_view(int rows, int focal);
#endif
#ifdef __arm__
// Room for n textures (4 KB each, 4 at most) at at, which reads faster than the cartridge and which nothing else writes
// to till the next call: the renderer keeps the ones it draws most there.
void texture_slots(uint8_t * at, int n);
#endif
int view_rows();
// How long the world has run, in its ticks, for a panorama that drifts (map::sky): the next aim's.
void set_sky_time(uint32_t ticks);
// fb: width x rows pixels, row after row; on the GBA, in mode 4's VRAM (put).
void render(const camera & cam, pixel * fb);
// The same in two steps, for what wants the frame's view (to_view) before it is drawn: aim, then
// render. set_view and init undo an aim.
void aim(const camera & cam);
void render(pixel * fb);
// Which leaf a point is in (0 is the solid outside).
int point_leaf(const int32_t pos[3]);
// For sprites drawn into the frame without a depth buffer (the GBA's): mark the leaves (point_leaf's)
// they stand in before render(). The walk goes front to back, and as it reaches each marked leaf
// it calls leaf_reached(l), if set; open_mask then gives what nothing nearer has drawn of columns
// [x0, x1) of rows [y0, y1): a bit a column, mask_words words a row; false if none is open. A leaf the
// walk doesn't reach (out of view, or hidden whole) is never called for. Where brush entities
// (brushes.h) are in the leaf too, it is called before each of them, and again after the last: a sprite takes
// its mask the first time that reached(where it is) says nothing still to be drawn there hides it.
void watch_leaf(int l, bool on);
extern void (*leaf_reached)(int l);
bool reached(const int32_t pos[3]);
// The faces of brush entities that what is behind shows through (map::face_through) are drawn once all of that
// has been, the farthest first. render() does it last of all, unless later: then whoever draws sprites into the
// frame does it among them. through_count(), asked as a sprite's leaf is reached, is how many of the faces are nearer
// than it, and draw_through(n) draws the farthest of those left till n are.
void through_later(bool on);
int through_count();
void draw_through(int left);
constexpr int mask_words = (max_width + 31) / 32;
bool open_mask(int x0, int x1, int y0, int y1, uint32_t * out);

#ifdef RENDER_DEPTH
// Depth testing between the BSP and the ground (the fx-CG50's build; the GBA's is coarser, below).
// On a map with ground, each pixel the BSP draws also gets its depth in zbuf, as depth_k / z
// (z in map units, so nearer is larger), and the ground draws over a BSP pixel it is nearer
// than: hills hide buildings behind them, and the ground hides faces below it. With ground (or
// keep_depth), every pixel's depth is this frame's: 0 (farthest) where only sky is, so that sprites can be tested against it.
constexpr int32_t depth_k = 65535 * 4; // 65535 at the near plane, 4 units
extern uint16_t zbuf[max_cells];
// Depth on a map without ground too, for sprites drawn over it.
void keep_depth(bool on);
#else
// Without RENDER_DEPTH (the GBA), on a map with ground, how near the BSP's pixels are: a byte for
// each cell of 4 x 4 pixels, near_k / z in map units rounded up, at most 255, for the last face
// drawn there, on the rows where the ground could be nearer than it; else 0. The ground draws over
// the BSP's pixels in a cell it is nearer than by a grid cell or so (never where it is 0), and
// hills hide the buildings behind them. What is within near_k / 254 units (96) always shows.
constexpr int32_t near_k = 24576;
constexpr int near_stride = 32; // cells a row: 30, and two spare for a cheap index
static_assert(near_stride * 4 >= max_width);
extern uint8_t near_w[(max_rows + 3) / 4 * near_stride];
extern uint8_t far_w; // this frame's least (farthest) in near_w, 255 with nothing there
#endif

#ifdef RENDER_LIGHT
// Lightmaps (the fx-CG50's build, on a map converted with --lightmaps): light that varies across
// each face, instead of its one level. On unless turned off; has_lightmaps: the map has them.
void set_lighting(bool on);
bool has_lightmaps();
#endif

// The last aim's view, for what is drawn over it (sprites.h): a point in view space (Q16
// map units: x right, y down, z forward), the centre row and the vertical focal length. And the
// map's fog: how much of it lies before view depth z (Q16), 0 to 256, its colour (BGR555), and
// where it ends (Q16 view z).
void to_view(const int32_t p[3], int32_t v[3]);
int centre_row();
int focal_rows();
int fog_of(int32_t z);
uint16_t fog_colour();
int32_t far_plane();
constexpr int32_t near_plane = 4 << 16; // Q16 view z

// For the ground's pass: a view row's sky, and which of it each view column shows.
const uint8_t * sky_row(int y);
const uint8_t * sky_columns();

const uint16_t * palette(); // 256 BGR555 colours
int num_cameras();
camera get_camera(int i);

} // namespace renderer
