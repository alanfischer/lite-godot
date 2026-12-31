// See sprites_gba.h.
#include "sprites_gba.h"

#include <string.h>

#include "gba.h"
#include "ground.h"
#include "render.h"

namespace gba_sprites {

uint32_t mask_cycles, draw_cycles;

namespace {

constexpr int max_shown = 100; // of what the game gives (app::sprites): the rest are left out
using renderer::mask_words; // a mask's row: a bit a column
constexpr int pool_words = 3072; // the frame's masks, 12 KB: 6 sprites the height of the screen
constexpr int fog_steps = 8;
constexpr int cached_sheets = 16;

const uint16_t * pal; // the map's colours, BGR555
int view_lines = 160; // of the screen, that the view fills

// The frame's sprites, the farthest first, and what the walk left open of each.
struct shown {
	const sprites::item * it; // the game's, which stay till the frame is drawn
	int leaf; // -1: on the screen (a held weapon), in no leaf
	sprites::placed at; // set when its leaf is reached
	int16_t x0, x1, y0, y1; // its cell on the frame, in columns and rows, clipped
	int mask; // its rows' first word in pool, or -1: not reached, not drawn
	// After its mask in pool: for each of its columns, the top row of the ground nearer than it
	// (ground.h's watch). From there down the ground hides it.
	const uint8_t * tops;
	int16_t through; // how many of the faces it can be seen through are nearer (renderer::through_count)
};
shown list[max_shown];
int count;
// A beam's corners, which its tops come after in pool.
const sprites::quad * corners_of(const shown & s) {
	return reinterpret_cast<const sprites::quad *>(s.tops) - 1;
}
uint32_t pool[pool_words];
int pool_used;

// The leaf each sprite's point is in, by where it is: the props stay put, and the tree is slow to
// walk from the cartridge (150 us). Direct-mapped; emptied with each new map (set_palette).
struct spot {
	int32_t pos[3];
	int leaf; // -1: empty
};
constexpr int spots = 64;
spot spot_of[spots];

int leaf_at(const int32_t feet[3], int32_t up) {
	const int32_t p[3] = { feet[0], feet[1] + up, feet[2] };
	return renderer::point_leaf(p);
}

int leaf_of(const int32_t feet[3]) {
	// Things stand on round numbers, so the low bits of where they are are the same for most: all the bits, to the top.
	const uint32_t h = (static_cast<uint32_t>(feet[0] + feet[1] * 31 + feet[2] * 17) >> 16) * 0x9E3779B1u;
	static_assert(spots == 64);
	spot & s = spot_of[h >> 26];
	if (s.leaf < 0 || s.pos[0] != feet[0] || s.pos[1] != feet[1] || s.pos[2] != feet[2]) {
		int l = leaf_at(feet, 16 << 16); // off the floor
		if (l == 0)
			l = leaf_at(feet, 48 << 16); // a thing sunk in the floor, or on a ledge's edge
		s = spot { { feet[0], feet[1], feet[2] }, l };
	}
	return s.leaf;
}

// The map's colour nearest r, g, b (5 bits each).
IWRAM_CODE int nearest(int r, int g, int b) {
	int best = 0, best_d = INT32_MAX;
	const uint16_t * const colours = pal;
	for (int i = 0; i < 256; i++) {
		const int c = colours[i];
		const int dr = (c & 31) - r, dg = ((c >> 5) & 31) - g, db = ((c >> 10) & 31) - b;
		const int d = 3 * dr * dr + 4 * dg * dg + 2 * db * db;
		if (d < best_d)
			best_d = d, best = i;
	}
	return best;
}

// RGB565 to 5 bits a channel.
inline void rgb_of(uint16_t c, int & r, int & g, int & b) {
	r = c >> 11;
	g = (c >> 6) & 31;
	b = c & 31;
}

// A sheet's colours as the map's, faded step / fog_steps into the fog: matching them is slow,
// so they are kept for the first sheets seen (sheet numbers aren't small: sprites.h gives
// each pack entry its own 16); out is used for the rest.
int slot_sheet[cached_sheets]; // -1: free
uint8_t index_of[cached_sheets][fog_steps + 1][16];
uint16_t made[cached_sheets]; // bit step: index_of[slot][step] is made
uint32_t of_sheets; // sprites::generation() when they were

COLD void forget_colours() {
	of_sheets = sprites::generation();
	for (int & s : slot_sheet)
		s = -1;
}

const uint8_t * colours_of(int sheet, int step, const sprites::sheet_info & info, uint8_t * out) {
	int slot = 0;
	while (slot < cached_sheets && slot_sheet[slot] != sheet && slot_sheet[slot] >= 0)
		slot++;
	const bool cached = slot < cached_sheets;
	if (cached) {
		if (slot_sheet[slot] < 0) {
			slot_sheet[slot] = sheet;
			made[slot] = 0;
		}
		if (made[slot] >> step & 1)
			return index_of[slot][step];
		out = index_of[slot][step];
	}
	const uint16_t fc = renderer::fog_colour();
	const int t = step * 256 / fog_steps;
	for (int i = 1; i < 16; i++) {
		int r, g, b;
		rgb_of(info.colours[i], r, g, b);
		r += ((fc & 31) - r) * t >> 8;
		g += (((fc >> 5) & 31) - g) * t >> 8;
		b += (((fc >> 10) & 31) - b) * t >> 8;
		out[i] = static_cast<uint8_t>(nearest(r, g, b));
	}
	if (cached)
		made[slot] |= static_cast<uint16_t>(1 << step);
	return out;
}

// A colour plus light, matched to the map's: through a table of 16 levels a channel, each entry
// matched the first time it is wanted.
uint8_t sum_index[4096];
uint32_t sum_made[4096 / 32];

int lit(uint16_t under, int r, int g, int b) {
	r += under & 31;
	g += (under >> 5) & 31;
	b += (under >> 10) & 31;
	r = (r > 31 ? 31 : r) >> 1;
	g = (g > 31 ? 31 : g) >> 1;
	b = (b > 31 ? 31 : b) >> 1;
	const int key = r << 8 | g << 4 | b;
	if (!(sum_made[key >> 5] >> (key & 31) & 1)) {
		sum_index[key] = static_cast<uint8_t>(nearest(2 * r + 1, 2 * g + 1, 2 * b + 1));
		sum_made[key >> 5] |= 1u << (key & 31);
	}
	return sum_index[key];
}

// What only beams need is in functions of its own, in the cartridge: a game may have what is round them in faster memory
// (sprite_ram.ld), and no beams.

// The middle of a beam's stretch, which stands for it: the leaf it is in is the beam's.
struct middle {
	int32_t at[3];
	explicit middle(const sprites::item * it) {
		for (int i = 0; i < 3; i++)
			at[i] = it[0].feet[i] / 2 + it[1].feet[i] / 2;
	}
};
COLD int beam_leaf(const sprites::item * it) { return leaf_at(middle(it).at, 0); }
COLD bool beam_reached(const sprites::item * it) { return renderer::reached(middle(it).at); }

// The walk has reached leaf l: what it has left undrawn of each sprite there's cell is where the
// sprite can show.
void reached(int l) {
	const uint32_t t0 = gba::cycles();
	const int rows = renderer::view_rows();
	const sprites::screen to { nullptr, 0, 0, 0, 2, 2 }; // the frame's own columns and rows
	for (int k = 0; k < count; k++) {
		shown & s = list[k];
		if (s.leaf != l || s.mask >= 0)
			continue;
		const bool beam = s.it->sheet == sprites::beam_sheet;
		if (!(beam ? beam_reached(s.it) : renderer::reached(s.it->feet)))
			continue;
		sprites::quad q;
		if (!(beam                                     ? sprites::place_beam(to, s.it[0].feet, s.it[1].feet, s.it->radius, s.at, q)
		        : s.it->sheet == sprites::spot_sheet ? sprites::place_spot(to, s.it->feet, s.it->radius, s.at)
		                                             : sprites::place(to, s.it->sheet, s.it->feet, s.at)))
			continue;
		const int64_t x0 = s.at.left >> 16, x1 = (s.at.left + s.at.cw + 0xFFFF) >> 16;
		const int64_t y0 = s.at.top >> 16, y1 = (s.at.top + s.at.ch + 0xFFFF) >> 16;
		s.x0 = static_cast<int16_t>(x0 < 0 ? 0 : x0 > renderer::width ? renderer::width : x0);
		s.x1 = static_cast<int16_t>(x1 > renderer::width ? renderer::width : x1 < 0 ? 0 : x1);
		s.y0 = static_cast<int16_t>(y0 < 0 ? 0 : y0 > rows ? rows : y0);
		s.y1 = static_cast<int16_t>(y1 > rows ? rows : y1 < 0 ? 0 : y1);
		const int words = (s.y1 - s.y0) * mask_words, top_words = (s.x1 - s.x0 + 3) / 4;
		const int quad_words = beam ? sizeof(sprites::quad) / 4 : 0;
		if (s.x0 >= s.x1 || s.y0 >= s.y1 || pool_used + words + quad_words + top_words > pool_words)
			continue;
		if (!renderer::open_mask(s.x0, s.x1, s.y0, s.y1, pool + pool_used))
			continue; // hidden whole
		s.mask = pool_used;
		s.through = static_cast<int16_t>(renderer::through_count());
		uint8_t * const tops = reinterpret_cast<uint8_t *>(pool + s.mask + words + quad_words);
		if (beam)
			memcpy(pool + s.mask + words, &q, sizeof q);
		s.tops = tops;
		pool_used += words + quad_words + top_words;
		renderer::ground::watch(s.at.z, tops, s.x0, s.x1);
	}
	mask_cycles += gba::cycles() - t0;
}

void unwatch() {
	for (int k = 0; k < count; k++)
		if (list[k].leaf >= 0)
			renderer::watch_leaf(list[k].leaf, false);
	count = 0;
}

// Plotting into the frame, where the mask is open: a spot's colour, or its or a fire's light
// added to what is there.
struct plot_base {
	uint16_t * fb;
	const uint32_t * mask;
	int y0;
	const uint8_t * tops; // shown's, from column x0
	int x0;
	// This column's:
	uint16_t * col = nullptr;
	int word = 0;
	uint32_t bit = 0;
	int top = 0;
	void column(int x) {
		col = fb + x;
		word = x >> 5;
		bit = 1u << (x & 31);
		top = tops[x - x0];
	}
	bool open_at(int y) const { return y < top && (mask[(y - y0) * mask_words + word] & bit); }
};

// A sheet's frame in the map's colours, through the mask: sprites::raster's columns and runs, written
// out, in ARM in IWRAM. stride 0 with one row of mask, all ones, is no mask.
struct masked {
	uint16_t * fb;
	const uint32_t * mask; // row y0's
	int stride; // the mask's words a row
	int y0;
	const uint8_t * tops; // column 0's: shown's
	const uint8_t * index;
};
IWRAM_CODE void draw_columns(
    const sprites::laid & l, const masked & m) {
	const uint16_t * const col_off = reinterpret_cast<const uint16_t *>(l.f + 2);
	uint8_t index[16]; // on the stack, in IWRAM
	for (int i = 0; i < 16; i++)
		index[i] = m.index[i];
	const int32_t sv = l.sv;
	const int stride = m.stride;
	int32_t uq = l.u0;
	for (int x = l.xa; x < l.xb; x++, uq += l.su) {
		const int u = (uq >> 16) - l.x0;
		if (static_cast<unsigned>(u) >= static_cast<unsigned>(l.w))
			continue;
		const int top = m.tops[x];
		const uint32_t bit = 1u << (x & 31);
		for (const uint8_t * run = l.f + col_off[u];;) {
			const int first = *run++;
			if (first == 0xFF)
				break;
			const int count = *run++;
			const uint8_t * const colours = run;
			run += (count + 1) >> 1;
			int y = l.row_y[first], n = l.row_y[first + count];
			if (y >= top)
				break; // the ground hides the rest of the column
			n = (n < top ? n : top) - y;
			if (n <= 0)
				continue;
			int32_t v = l.v0 + (y - l.ya) * sv - (first << 16);
			const uint32_t * open = m.mask + (y - m.y0) * stride + (x >> 5);
			uint16_t * p = m.fb + y * renderer::width + x;
			do {
				if (*open & bit) {
					const uint32_t two = colours[v >> 17];
					renderer::put(*p, index[v & 0x10000 ? two & 15 : two >> 4]);
				}
				v += sv;
				open += stride;
				p += renderer::width;
			} while (--n);
		}
	}
}

// Row y of a glow, columns [xa, xb): its light added to what the mask has open. Like pixels side by side are
// looked up once.
IWRAM_CODE void light_row(const plot_base & at, int y, int xa, int xb, int r, int g, int b) {
	const uint16_t * const colours = pal;
	const uint32_t * const mask = at.mask + (y - at.y0) * mask_words;
	const uint8_t * const tops = at.tops - at.x0;
	uint16_t * const row = at.fb + y * renderer::width;
	uint32_t last = 256;
	uint16_t sum = 0;
	for (int x = xa; x < xb; x++) {
		if (y >= tops[x] || !(mask[x >> 5] >> (x & 31) & 1))
			continue;
		const uint32_t under = row[x] & 0xFF;
		if (under != last) {
			last = under;
			sum = renderer::pixel_of(static_cast<uint32_t>(lit(colours[under], r, g, b)));
		}
		row[x] = sum;
	}
}

// A round spot (a bolt, a rock, a burst), its centre and radius place_spot's square's: each row's
// span in the circle, through the mask, in one colour or (a glow) its light added.
void draw_spot(const plot_base & base, const sprites::placed & at, int x0, int x1, int y0, int y1, int index, int r, int g,
    int b, bool glow) {
	const int cx = static_cast<int>((at.left + at.cw / 2) >> 16), cy = static_cast<int>((at.top + at.ch / 2) >> 16);
	const int rad = static_cast<int>(at.cw >> 17) > 1 ? static_cast<int>(at.cw >> 17) : 1;
	plot_base p = base;
	int w = 0; // the row's half width: the last's, a little more or less
	for (int y = y0; y < y1; y++) {
		const int dy = y - cy;
		while (w && w * w + dy * dy >= rad * rad)
			w--;
		while ((w + 1) * (w + 1) + dy * dy < rad * rad)
			w++;
		if (dy * dy >= rad * rad)
			continue;
		const int xa = cx - w > x0 ? cx - w : x0, xb = cx + w + 1 < x1 ? cx + w + 1 : x1;
		if (glow) {
			light_row(base, y, xa, xb, r, g, b);
			continue;
		}
		for (int x = xa; x < xb; x++) {
			p.column(x);
			if (p.open_at(y))
				p.col[y * renderer::width] = renderer::pixel_of(static_cast<uint32_t>(index));
		}
	}
}

// A stretch of a beam: its light, and along the middle its core's, 3/8 as wide.
COLD void draw_beam(const plot_base & base, const shown & s, int r, int g, int b, int white) {
	uint8_t xa[renderer::max_rows], xb[renderer::max_rows];
	corners_of(s)->rows(s.y0, s.y1, xa, xb);
	for (int y = s.y0; y < s.y1; y++) {
		const int from = xa[y - s.y0], to = xb[y - s.y0];
		if (from >= to)
			continue;
		const int side = (to - from) * 5 >> 4;
		auto light = [&](int x0, int x1, int cr, int cg, int cb) {
			x0 = x0 > s.x0 ? x0 : s.x0;
			x1 = x1 < s.x1 ? x1 : s.x1;
			if (x0 < x1)
				light_row(base, y, x0, x1, cr, cg, cb);
		};
		if (side) {
			light(from, from + side, r, g, b);
			light(to - side, to, r, g, b);
		}
		light(from + side, to - side, white, white, white);
	}
}

// A sheet on the screen in the square at the view's bottom right, its span (Q16) times as tall as the view,
// as the calculator draws it (sprites.cpp's draw): square on the screen, so as many columns across as the
// screen's lines down over two (a column is two pixels wide). A taller one reaches further left, and above
// the view; one wider than the view, made for a wider one, has its middle at the view's.
void draw_on_screen(uint16_t * fb, const sprites::item & it) {
	sprites::sheet_info info;
	const uint8_t * f = sprites::frame_of(it.sheet, it.column, it.dir);
	if (!f || !sprites::info_of(it.sheet, info))
		return;
	const int rows = renderer::view_rows();
	const int64_t reach = info.span > 0 ? info.span : 1 << 16;
	const int64_t across = view_lines / 2 * reach, tall = rows * reach;
	const int64_t left = (int64_t(renderer::width) << 16) - across;
	const sprites::placed at { left < 0 ? left / 2 : left, (int64_t(rows) << 16) - tall, across, tall,
		renderer::near_plane };
	uint8_t scratch[16];
	static const uint32_t all[mask_words] = { ~0u, ~0u, ~0u, ~0u }; // nearer than everything, so with no mask
	uint8_t tops[renderer::width];
	for (uint8_t & t : tops)
		t = static_cast<uint8_t>(rows);
	const masked m { fb, all, 0, 0, tops, colours_of(it.sheet, 0, info, scratch) };
	sprites::laid l;
	if (sprites::lay(f, info.cell, at, 0, renderer::width, 0, rows, l))
		draw_columns(l, m);
}

struct plot_light : plot_base {
	int r[16], g[16], b[16];
	void pixel(int y, int i) {
		if (!open_at(y))
			return;
		uint16_t & p = col[y * renderer::width];
		p = renderer::pixel_of(static_cast<uint32_t>(lit(pal[p & 0xFF], r[i], g[i], b[i])));
	}
};

} // namespace

void ahead(const sprites::item * items, int n) {
	unwatch();
	pool_used = 0;
	renderer::leaf_reached = reached;
	renderer::through_later(true); // draw() has them, among the sprites
	if (of_sheets != sprites::generation())
		forget_colours();
	for (int i = 0; i < n && count < max_shown; i++) {
		sprites::sheet_info info;
		if (items[i].sheet == sprites::beam_end)
			continue;
		if (items[i].sheet >= 0 && sprites::info_of(items[i].sheet, info) &&
		    (info.flags & sprites::flag_screen)) {
			list[count++] = shown { &items[i], -1, {}, 0, 0, 0, 0, -1, nullptr, 0 };
			continue;
		}
		const int leaf = items[i].sheet == sprites::beam_sheet ? beam_leaf(items + i) : leaf_of(items[i].feet);
		if (leaf <= 0)
			continue;
		list[count++] = shown { &items[i], leaf, {}, 0, 0, 0, 0, -1, nullptr, 0 };
		renderer::watch_leaf(leaf, true);
	}
}

void draw(uint16_t * fb) {
	const uint32_t t0 = gba::cycles();
	for (int k = 0; k < count; k++) { // the farthest first
		const shown & s = list[k];
		if (s.leaf < 0) { // the game gives it last
			renderer::draw_through(0);
			draw_on_screen(fb, *s.it);
			continue;
		}
		if (s.mask >= 0)
			renderer::draw_through(s.through);
		if (s.it->sheet < 0) { // a spot, or a beam
			const bool beam = s.it->sheet == sprites::beam_sheet;
			if (s.mask < 0)
				continue;
			// Its colour into the fog: a glow's light fades toward nothing, scaled by its level.
			const int fog = renderer::fog_of(s.at.z);
			const uint16_t fc = renderer::fog_colour();
			int r, g, b;
			rgb_of(s.it->colour, r, g, b);
			const int keep = (256 - fog) * s.it->level >> 8;
			if (s.it->glow || beam) {
				r = r * keep >> 8;
				g = g * keep >> 8;
				b = b * keep >> 8;
			} else {
				r += ((fc & 31) - r) * fog >> 8;
				g += (((fc >> 5) & 31) - g) * fog >> 8;
				b += (((fc >> 10) & 31) - b) * fog >> 8;
			}
			const plot_base base { fb, pool + s.mask, s.y0, s.tops, s.x0 };
			if (beam)
				draw_beam(base, s, r, g, b, 31 * keep >> 8);
			else
				draw_spot(base, s.at, s.x0, s.x1, s.y0, s.y1, s.it->glow ? 0 : nearest(r, g, b), r, g, b, s.it->glow);
			continue;
		}
		sprites::sheet_info info;
		const uint8_t * f = sprites::frame_of(s.it->sheet, s.it->column, s.it->dir);
		if (s.mask < 0 || !f || !sprites::info_of(s.it->sheet, info))
			continue;
		const int step = (renderer::fog_of(s.at.z) * fog_steps + 128) >> 8;
		sprites::laid l;
		if (!sprites::lay(f, info.cell, s.at, s.x0, s.x1, s.y0, s.y1, l))
			continue;
		if (info.flags & sprites::flag_add) {
			plot_light p { { fb, pool + s.mask, s.y0, s.tops, s.x0 }, {}, {}, {} };
			const int keep = 256 - step * 256 / fog_steps; // a fire's light fades in the fog
			for (int i = 0; i < 16; i++) {
				rgb_of(info.colours[i], p.r[i], p.g[i], p.b[i]);
				p.r[i] = p.r[i] * keep >> 8;
				p.g[i] = p.g[i] * keep >> 8;
				p.b[i] = p.b[i] * keep >> 8;
			}
			sprites::raster(l, p);
		} else {
			uint8_t scratch[16];
			draw_columns(l, { fb, pool + s.mask, mask_words, s.y0, s.tops - s.x0, colours_of(s.it->sheet, step, info, scratch) });
		}
	}
	renderer::draw_through(0);
	unwatch();
	draw_cycles += gba::cycles() - t0;
}

void set_view_lines(int lines) { view_lines = lines; }

void set_palette(const uint16_t * colours) {
	pal = colours;
	forget_colours();
	for (uint32_t & m : sum_made)
		m = 0;
	for (spot & s : spot_of)
		s.leaf = -1;
}

} // namespace gba_sprites
