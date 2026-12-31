// Sprites, a game's creatures and props, prerendered from its own scenes and packed by
// tools/sprites.py, which describes the data. A sprite stands on a point (the thing's origin), seen
// from one of eight directions, scaled with distance and faded into the map's fog. With RENDER_DEPTH (the fx-CG50's build) each
// pixel is tested against the frame's depth, so walls, hills and the HUD's text hide it (draw(), at
// the screen's resolution over the scaled-up frame). The GBA masks them by the renderer's walk
// instead (`gba/sprites_gba.cpp`), with place() and lay(). A fire is a billboard, the same
// from every side, whose light is added to what is behind it.
#pragma once
#include <stdint.h>

#include "angle.h"

namespace sprites {

constexpr int dirs = 8;
// The animations a sheet can have are the game's own list, numbered from 0 in the order its build
// gives sprites.py (--anims). A sheet without one plays its first.

// One sprite of a frame, as the game hands it to the platform (platform.h's sprites_ahead): column
// column of sheet sheet, seen from direction dir, its origin at feet (Q16 map units). Or, with
// sheet -1, a spot (spot()): a crossbow bolt, a rock, a burst, at feet.
constexpr int spot_sheet = -1;
// With beam_sheet, a stretch of a beam from its feet to the next item's, which goes on with it or is beam_end: a white core in
// the light of its colour, radius to either side of its middle.
constexpr int beam_sheet = -2, beam_end = -3;
struct item {
	int16_t sheet, column;
	uint8_t dir;
	bool glow; // a spot's light, added to what is behind
	int16_t level; // a glow's, 256 whole
	uint16_t colour; // a spot's, RGB565
	int32_t radius; // a spot's, Q16 map units
	int32_t feet[3];
};

// Where the renderer's frame is on an RGB565 screen: as the calculator's blit scales it.
struct screen {
	uint16_t * px;
	int stride; // pixels a row
	int x0, y0; // the frame's top left
	int xscale2; // screen pixels a renderer column, times two (3: 240 columns over 360 pixels)
	int yscale2; // screen pixels a renderer row, times two: row r covers r yscale2 / 2 on
};

// Adds blob, sprites.py's output (one or more sheets), read in place where it stays: on the
// calculator, an entry of the resource pack (resources.h). False if it isn't one, if it wasn't
// packed for a list of anims animations, or if there are too many.
bool add(const uint8_t * blob, int anims);
void clear();
// How often clear() has been called: a sheet's number may be another's since.
uint32_t generation();
// The sheet named name ("Bob"), or -1.
int sheet_of(const char * name);
// The column of sheet s's anim a that shows ms into it: looping, or played once (its last column
// from its end on).
int column_of(int s, int a, uint32_t ms, bool once = false);
// The column of sheet s's anim a that shows done of whole into it, played once over whole, however
// long the sheet says it is (a held weapon's swing, as long as the game's swing).
int column_through(int s, int a, uint32_t done, uint32_t whole);
// Which direction a sprite facing yaw is seen from, by a camera at eye (1024 to a turn).
int dir_of(int yaw, const int32_t pos[3], const int32_t eye[3]);
// Draws column c of sheet s, seen from direction d, its origin at feet (Q16 map units), over the
// renderer's last frame where it lies on s. Draw the farthest first. Not a sheet packed for OBJ
// hardware (flag_obj): those are the platform's to draw. A sheet on the screen (flag_screen) goes
// where it says, whatever feet and d are: draw it last.
void draw(const screen & to, int s, int c, int d, const int32_t feet[3]);
// A round spot of radius (Q16 map units, a pixel at least) at pos, in colour (RGB565), into the
// fog and hidden behind what is nearer as a sprite is; glow adds its light to what is behind,
// scaled by level (256 whole). A crossbow bolt, and its burst.
void spot(const screen & to, const int32_t pos[3], int32_t radius, uint16_t colour, bool glow = false, int level = 256);

// For a platform that draws the sprites its own way (the GBA, into its paletted frame).
constexpr uint16_t flag_add = 1; // a fire: its light is added to what is behind it
// On the screen rather than in the world: a held weapon, its cell the square at the right end of
// the view, as tall as it. draw() puts it there (behind the HUD's text alone); place() refuses it.
constexpr uint16_t flag_screen = 2;
struct sheet_info {
	int cell, below; // the cell's pixels across and up, and those under the origin
	uint16_t flags;
	const uint16_t * colours; // 16, RGB565; 0 is never drawn
	int32_t span; // Q16 map units a cell covers; on the screen, times the view's height, 0 for as tall as it
};
bool info_of(int s, sheet_info & out);
// Column c of sheet s seen from direction d (as sprites.py lays a frame out), or null.
const uint8_t * frame_of(int s, int c, int d);
// Where sheet s's cell lands for a thing at feet, in Q16 screen pixels: its top left, and its size
// across and down. False if it isn't shown: behind, beyond the far plane, or under a pixel.
struct placed {
	int64_t left, top, cw, ch;
	int32_t z; // Q16 view z, for renderer::fog_of
};
bool place(const screen & to, int s, const int32_t feet[3], placed & out);
// Whether a thing at feet can be in the frame's view (renderer::aim's), its cell as wide as sheet
// s's: false only where place() would refuse it or put it past the view's sides. Cheap, for a game's
// things to be passed over before they are sorted and turned (draw_list.h).
bool in_view(int s, const int32_t feet[3]);
// The square around a spot (an item with sheet spot_sheet) of radius at pos, as place()'s, for a
// platform that draws spots its own way: its centre is the square's, its radius half its side.
bool place_spot(const screen & to, const int32_t pos[3], int32_t radius, placed & out);
// The box around a stretch of a beam from a to b, as place()'s, z that of its middle; and its corners, Q8 screen pixels: two at a's
// end, then two at b's, the other way about.
struct quad {
	int32_t x[4], y[4];
	// Which pixels of each of rows [y0, y1) it covers, of the renderer's columns: [xa[y - y0], xb[y - y0]), one at least of
	// each row it passes through the middle of, unless it is off the side.
	void rows(int y0, int y1, uint8_t * xa, uint8_t * xb) const;
};
bool place_beam(const screen & to, const int32_t a[3], const int32_t b[3], int32_t radius, placed & out, quad & q);

// Where a frame of a cell cell pixels across, placed at at, falls on the screen inside columns
// [vx0, vx1) and rows [vy0, vy1). A screen pixel takes the frame pixel under its centre. Four
// divisions a sprite (div16); the rest steps in 32 bits.
struct laid {
	const uint8_t * f; // frame_of's
	int x0, w; // the cell's columns with pixels
	int xa, xb, ya, yb; // the screen's columns and rows
	int32_t su, sv; // the cell's pixels a screen column and row, Q16
	int32_t u0, v0; // where screen column xa's and row ya's centres fall in the cell, Q16
	// For each of the cell's rows, the first screen row (of ya to yb) at or under its top: a run of
	// the cell's rows [a, b) covers the screen's [row_y[a], row_y[b]).
	int16_t row_y[257];
};
bool lay(const uint8_t * f, int cell, const placed & at, int vx0, int vx1, int vy0, int vy1, laid & out);

// The pixels of a frame laid out: for each screen column, plot.column(x), then for each of its rows
// the frame covers, plot.pixel(y, i), i the sheet's colour (1 to 15).
template <class Plot> void raster(const laid & l, Plot & plot) {
	const uint16_t * col_off = reinterpret_cast<const uint16_t *>(l.f + 2);
	int32_t uq = l.u0;
	for (int x = l.xa; x < l.xb; x++, uq += l.su) {
		const int u = (uq >> 16) - l.x0;
		if (u < 0 || u >= l.w)
			continue;
		plot.column(x);
		// A column's runs: a row, a count, that many colours two to a byte.
		for (const uint8_t * run = l.f + col_off[u]; run[0] != 0xFF; run += 2 + (run[1] + 1) / 2) {
			int y = l.row_y[run[0]];
			const int ye = l.row_y[run[0] + run[1]];
			int32_t v = l.v0 + (y - l.ya) * l.sv - (run[0] << 16);
			for (; y < ye; y++, v += l.sv) {
				const int k = v >> 16;
				plot.pixel(y, (k & 1) ? run[2 + (k >> 1)] & 15 : run[2 + (k >> 1)] >> 4);
			}
		}
	}
}

} // namespace sprites
