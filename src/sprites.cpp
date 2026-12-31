// See sprites.h. A sprite's cell is cell x cell square pixels covering span map units up and
// across, the thing's origin on its middle column, `below` rows above its bottom. It is projected as the
// renderer projects (half the view's columns / z across, fy / z rows down), and
// those columns and rows are mapped onto the screen as the frame was, so a sprite lands where the
// renderer would have drawn it but in the screen's finer pixels. Its depth and fog are its feet's;
// each screen pixel is tested against the depth of the renderer pixel under it.
#include "sprites.h"

#include <string.h>

#include "angle.h"
#include "render.h"
#include "sections.h"
#include "space.h"

namespace sprites {
namespace {

constexpr uint32_t magic = 0x53505232; // "SPR2"

struct header {
	uint32_t magic, version;
	uint16_t sheets, dirs, columns, cell, anims;
	uint16_t below; // rows of the cell under the thing's origin
	uint16_t flags, pad;
	int32_t span; // Q16 map units; on the screen, the square's side over the view's height (0: 1)
};
struct anim_info {
	uint8_t first, count;
	uint16_t ms;
};
struct sheet {
	char name[12];
	uint32_t frames; // offset of dirs x columns frame offsets
	uint16_t colours[16]; // RGB565; 0 is never drawn
};

// The blobs added, each a set of sheets. A sheet's number is its set's, times 16, and its own.
constexpr int max_sets = 32, per_set = 16; // max_sets: loop.cpp's max_loaded
const header * sets_[max_sets];
int num_sets = 0;
uint32_t generation_ = 0;

const anim_info * anims_of(const header * h) { return reinterpret_cast<const anim_info *>(h + 1); }
const sheet * sheets_of(const header * h) { return reinterpret_cast<const sheet *>(anims_of(h) + h->anims); }
// Sheet s's set, or null if there is no sheet s.
const header * set_of(int s) {
	if (s < 0 || s / per_set >= num_sets)
		return nullptr;
	const header * h = sets_[s / per_set];
	return s % per_set < h->sheets ? h : nullptr;
}

// a + b, each channel held at its brightest, on RGB565.
inline uint16_t add(uint16_t a, uint16_t b) {
	const uint32_t r = (a >> 11) + (b >> 11), g = ((a >> 5) & 63) + ((b >> 5) & 63), bl = (a & 31) + (b & 31);
	return static_cast<uint16_t>((r > 31 ? 31 : r) << 11 | (g > 63 ? 63 : g) << 5 | (bl > 31 ? 31 : bl));
}

// a + (b - a) t / 256, on RGB565.
uint16_t mix(uint16_t a, uint16_t b, int t) {
	const int r = (a >> 11) + (((b >> 11) - (a >> 11)) * t >> 8);
	const int g = ((a >> 5) & 63) + ((((b >> 5) & 63) - ((a >> 5) & 63)) * t >> 8);
	const int bl = (a & 31) + (((b & 31) - (a & 31)) * t >> 8);
	return static_cast<uint16_t>(r << 11 | g << 5 | bl);
}

// The renderer's fog colour (RGB555, red low) as RGB565.
uint16_t fog_565() {
	const uint16_t fc = renderer::fog_colour();
	return static_cast<uint16_t>((fc & 31) << 11 | ((fc >> 5) & 31) << 6 | ((fc >> 9) & 1) << 5 | (fc >> 10));
}

} // namespace

bool add(const uint8_t * blob, int anims) {
	const header * h = reinterpret_cast<const header *>(blob);
	if (!blob || h->magic != magic || h->version != 5 || (h->dirs != dirs && h->dirs != 1) || h->anims != anims ||
	    h->sheets > per_set || num_sets == max_sets)
		return false;
	sets_[num_sets++] = h;
	return true;
}

void clear() {
	num_sets = 0;
	generation_++;
}
uint32_t generation() { return generation_; }

int sheet_of(const char * name) {
	for (int k = 0; k < num_sets; k++)
		for (int i = 0; i < sets_[k]->sheets; i++)
			if (strncmp(sheets_of(sets_[k])[i].name, name, sizeof sheet::name) == 0)
				return k * per_set + i;
	return -1;
}

int column_of(int s, int a, uint32_t ms, bool once) {
	const header * h = set_of(s);
	if (!h)
		return 0;
	const anim_info & i = anims_of(h)[a];
	const uint32_t c = ms / i.ms;
	return i.first + static_cast<int>(!once ? c % i.count : c < i.count ? c : i.count - 1u);
}

int column_through(int s, int a, uint32_t done, uint32_t whole) {
	const header * h = set_of(s);
	if (!h)
		return 0;
	const anim_info & i = anims_of(h)[a];
	const uint32_t c = whole ? static_cast<uint32_t>(uint64_t(done) * i.count / whole) : 0;
	return i.first + static_cast<int>(c < i.count ? c : i.count - 1u);
}

int dir_of(int yaw, const int32_t pos[3], const int32_t eye[3]) {
	const int to_eye = yaw_of(static_cast<int64_t>(eye[0]) - pos[0], static_cast<int64_t>(eye[2]) - pos[2]);
	return ((to_eye - yaw + 64) & 1023) >> 7; // the nearest of 8, row k from k eighths round
}

bool info_of(int s, sheet_info & out) {
	const header * h = set_of(s);
	if (!h)
		return false;
	out = sheet_info { h->cell, h->below, h->flags, sheets_of(h)[s % per_set].colours, h->span };
	return true;
}

const uint8_t * frame_of(int s, int c, int d) {
	const header * h = set_of(s);
	if (!h || c < 0 || c >= h->columns)
		return nullptr;
	const uint8_t * const blob = reinterpret_cast<const uint8_t *>(h);
	const uint32_t * table = reinterpret_cast<const uint32_t *>(blob + sheets_of(h)[s % per_set].frames);
	return blob + table[(h->dirs == 1 ? 0 : d & 7) * h->columns + c];
}

// p in view space (to_view): false nearer than sprites are drawn, or past the far plane.
static bool at_depth(const int32_t p[3], int32_t v[3]) {
	renderer::to_view(p, v);
	return v[2] >= renderer::near_plane * 4 && v[2] < renderer::far_plane();
}

bool place(const screen & to, int s, const int32_t feet[3], placed & out) {
	const header * h = set_of(s);
	if (!h || (h->flags & flag_screen))
		return false;
	int32_t v[3];
	if (!at_depth(feet, v))
		return false;
	const int32_t z = v[2];
	// The feet and the cell's size, in Q16 screen pixels: the renderer's projection, then the
	// frame's scaling onto the screen. One division, 1/z (2^48 / z, under 2^28), the rest by it:
	// a 64-bit division is slow on these CPUs (1400 cycles on the GBA's). It is div16's 2^46 / z
	// and then the last two bits by hand, which div16's fast case (angle.h) can do.
	const int fy = renderer::focal_rows();
	int64_t r = div16(int64_t(1) << 30, z) * 4;
	for (int64_t rest = ((int64_t(1) << 46) - r / 4 * z) * 4; rest >= z; rest -= z)
		r++;
	auto over_z = [r](int64_t x) { return x * r >> 32; }; // Q16 x / z, for |x| under 2^35
	const int64_t half = renderer::width / 2; // the horizontal focal length, columns
	const int64_t fx = (half << 16) + half * over_z(v[0]); // renderer columns
	const int64_t fr = (int64_t(renderer::centre_row()) << 16) + fy * over_z(v[1]);
	const int64_t sx = (int64_t(to.x0) << 16) + fx * to.xscale2 / 2, sy = (int64_t(to.y0) << 16) + fr * to.yscale2 / 2;
	const int64_t size = over_z(h->span); // the cell's size, in Q16 focal lengths
	const int64_t cw = half * size * to.xscale2 / 2, ch = fy * size * to.yscale2 / 2;
	if (cw < (1 << 16) || ch < (1 << 16))
		return false; // too far to show
	const int64_t below = ch * ((h->below << 16) / h->cell) >> 16; // the rows under the origin
	out = placed { sx - cw / 2, sy + below - ch, cw, ch, z };
	return true;
}

bool in_view(int s, const int32_t feet[3]) {
	const header * h = set_of(s);
	if (!h)
		return false;
	int32_t v[3];
	if (!at_depth(feet, v))
		return false;
	const int32_t z = v[2];
	// The view is 90 degrees wide: its sides are where |x| is z. 4 units more, for rounding.
	return (v[0] < 0 ? -v[0] : v[0]) - h->span / 2 <= z + (4 << 16);
}

bool place_spot(const screen & to, const int32_t pos[3], int32_t radius, placed & out) {
	int32_t v[3];
	if (!at_depth(pos, v))
		return false;
	const int32_t z = v[2];
	const int64_t half = renderer::width / 2, fy = renderer::focal_rows();
	auto over_z = [z](int64_t x) { return x >= 0 ? div16(x, z) : -div16(-x, z); }; // Q16 x / z
	const int64_t fx = (half << 16) + over_z(half * v[0]); // renderer columns, Q16
	const int64_t fr = (int64_t(renderer::centre_row()) << 16) + over_z(fy * v[1]);
	const int64_t sx = (int64_t(to.x0) << 16) + fx * to.xscale2 / 2, sy = (int64_t(to.y0) << 16) + fr * to.yscale2 / 2;
	int64_t r = over_z(half * radius) * to.xscale2 / 2; // Q16 screen pixels
	r = r < (1 << 16) ? (1 << 16) : r > (60 << 16) ? (60 << 16) : r;
	out = placed { sx - r, sy - r, 2 * r, 2 * r, z };
	return true;
}

bool place_beam(const screen & to, const int32_t a[3], const int32_t b[3], int32_t radius, placed & out, quad & q) {
	constexpr int32_t nearest = renderer::near_plane * 4;
	int32_t v[2][3];
	renderer::to_view(a, v[0]);
	renderer::to_view(b, v[1]);
	if (v[0][2] < nearest && v[1][2] < nearest)
		return false;
	for (int i = 0; i < 2; i++) // from where it comes into view
		if (int32_t * p = v[i], * o = v[1 - i]; p[2] < nearest) {
			const int64_t t = div16(nearest - p[2], o[2] - p[2]);
			for (int k = 0; k < 2; k++)
				p[k] += static_cast<int32_t>((int64_t(o[k]) - p[k]) * t >> 16);
			p[2] = nearest;
		}
	// Each end on the screen, and how wide it is there, down the screen.
	const int64_t half = renderer::width / 2, fy = renderer::focal_rows();
	int64_t x[2], y[2], wide[2];
	for (int i = 0; i < 2; i++) {
		const int64_t r = div16(int64_t(1) << 24, v[i][2]); // Q24 1 / z, z in map units
		auto over_z = [r](int64_t m) { return m * r >> 32; }; // Q8
		x[i] = to.x0 * 256 + ((half << 8) + over_z(half * v[i][0])) * to.xscale2 / 2;
		y[i] = to.y0 * 256 + ((int64_t(renderer::centre_row()) << 8) + over_z(fy * v[i][1])) * to.yscale2 / 2;
		wide[i] = over_z(fy * radius) * to.yscale2 / 2;
		wide[i] = wide[i] < 128 ? 128 : wide[i]; // a row, or it would come and go
		if (x[i] > 1 << 22 || x[i] < -(1 << 22) || y[i] > 1 << 22 || y[i] < -(1 << 22))
			return false;
	}
	// Across it, as it looks: a pixel need not be as wide as it is tall, so along it is measured in rows.
	const int64_t tall = fy * to.yscale2, broad = half * to.xscale2;
	const int64_t dx = (x[1] - x[0]) * div16(tall, broad) >> 16, dy = y[1] - y[0], thin = div16(broad, tall);
	const int64_t len = space::isqrt(dx * dx + dy * dy);
	for (int i = 0; i < 2; i++) {
		const int64_t part = len ? div16(wide[i], len) : 0; // no 64-bit division here, nor per row: they are slow (place())
		const int64_t nx = (-dy * part >> 16) * thin >> 16, ny = len ? dx * part >> 16 : wide[i];
		q.x[3 * i] = static_cast<int32_t>(x[i] + nx), q.y[3 * i] = static_cast<int32_t>(y[i] + ny);
		q.x[1 + i] = static_cast<int32_t>(x[i] - nx), q.y[1 + i] = static_cast<int32_t>(y[i] - ny);
	}
	int32_t x0 = q.x[0], x1 = x0, y0 = q.y[0], y1 = y0;
	for (int i = 1; i < 4; i++) {
		x0 = q.x[i] < x0 ? q.x[i] : x0, x1 = q.x[i] > x1 ? q.x[i] : x1;
		y0 = q.y[i] < y0 ? q.y[i] : y0, y1 = q.y[i] > y1 ? q.y[i] : y1;
	}
	out = placed { int64_t(x0) << 8, int64_t(y0) << 8, int64_t(x1 - x0 + 256) << 8, int64_t(y1 - y0) << 8, v[0][2] / 2 + v[1][2] / 2 };
	return true;
}

void quad::rows(int y0, int y1, uint8_t * xa, uint8_t * xb) const {
	const int n = y1 - y0;
	memset(xa, 255, n);
	memset(xb, 0, n);
	for (int i = 0; i < 4; i++) { // each side, down the rows whose middles it passes
		const int k = (i + 1) & 3, top = y[i] < y[k] ? i : k, end = i ^ k ^ top;
		int r = (y[top] + 127) >> 8, to = (y[end] + 127) >> 8;
		r = r > y0 ? r : y0;
		to = to < y1 ? to : y1;
		if (r >= to)
			continue;
		const int32_t dx = x[end] - x[top];
		const int64_t size = div16(dx < 0 ? -dx : dx, y[end] - y[top]), slope = dx < 0 ? -size : size;
		// Q12 columns from here: 32 bits hold any there are, and each row is an addition.
		int32_t at = static_cast<int32_t>((int64_t(x[top]) << 4) + (slope * (r * 256 + 128 - y[top]) >> 12)) + 2048;
		const int32_t step = static_cast<int32_t>(slope >> 4);
		for (r -= y0, to -= y0; r < to; r++, at += step) {
			const int c = at >> 12;
			const uint8_t in = static_cast<uint8_t>(c < 0 ? 0 : c > renderer::width ? renderer::width : c);
			xa[r] = in < xa[r] ? in : xa[r];
			xb[r] = in > xb[r] ? in : xb[r];
		}
	}
	for (int r = 0; r < n; r++)
		if (xa[r] == xb[r] && xb[r] && xb[r] < renderer::width)
			xb[r]++;
}

// laid::row_y.
IWRAM_CODE static void lay_rows(laid & l, int cell) {
	int16_t * out = l.row_y, * const end = out + cell + 1;
	int32_t v = l.v0, row = 0; // the row out is for, Q16
	int y = l.ya;
	for (const int32_t sv = l.sv; y < l.yb; y++, v += sv)
		for (; row <= v; row += 1 << 16) {
			*out++ = static_cast<int16_t>(y);
			if (out == end)
				return;
		}
	while (out < end)
		*out++ = static_cast<int16_t>(y);
}

bool lay(const uint8_t * f, int cell, const placed & at, int vx0, int vx1, int vy0, int vy1, laid & out) {
	const int x0 = f[0], w = f[1]; // the columns with pixels; then each one's runs
	if (!w)
		return false;
	const int64_t du = div16(int64_t(cell) << 16, at.cw), dv = div16(int64_t(cell) << 16, at.ch); // Q16 a pixel
	int xa = static_cast<int>((at.left + div16(int64_t(x0) << 16, du) + 0xFFFF) >> 16);
	int xb = static_cast<int>((at.left + div16(int64_t(x0 + w) << 16, du) + 0xFFFF) >> 16);
	xa = xa < vx0 ? vx0 : xa;
	xb = xb > vx1 ? vx1 : xb;
	// The rows whose centres are in the cell.
	int ya = static_cast<int>((at.top - 0x8000 + 0xFFFF) >> 16), yb = static_cast<int>((at.top + at.ch - 0x8000 + 0xFFFF) >> 16);
	ya = ya < vy0 ? vy0 : ya;
	yb = yb > vy1 ? vy1 : yb;
	if (xa >= xb || ya >= yb)
		return false;
	// Where each screen column and row centre falls in the cell: computed once, then stepped in 32
	// bits, which floors to the same column and row as computing each anew.
	out.f = f;
	out.x0 = x0;
	out.w = w;
	out.xa = xa;
	out.xb = xb;
	out.ya = ya;
	out.yb = yb;
	out.su = static_cast<int32_t>(du);
	out.sv = static_cast<int32_t>(dv);
	out.v0 = static_cast<int32_t>((((int64_t(ya) << 16) + 0x8000 - at.top) * dv) >> 16);
	out.u0 = static_cast<int32_t>((((int64_t(xa) << 16) + 0x8000 - at.left) * du) >> 16);
	lay_rows(out, cell);
	return true;
}

void draw(const screen & to, int s, int c, int d, const int32_t feet[3]) {
	const header * h = set_of(s);
	if (!h)
		return;
	// The frame's own pixels: the sprite stays inside them.
	const int rows = renderer::view_rows();
	const int vx0 = to.x0, vx1 = to.x0 + renderer::width * to.xscale2 / 2;
	const int vy0 = to.y0, vy1 = to.y0 + rows * to.yscale2 / 2;
	const bool on_screen = h->flags & flag_screen;
	placed at;
	if (on_screen) { // a square at the view's bottom right, its span (Q16) times the view's height, 0 for
		             // as tall as it (taller reaches further left, and above the view): nearer than all
		const int64_t tall = int64_t(vy1 - vy0) << 16;
		const int64_t side = h->span > 0 ? tall * h->span >> 16 : tall;
		at = placed { (int64_t(vx1) << 16) - side, (int64_t(vy1) << 16) - side, side, side, renderer::near_plane };
	} else if (!place(to, s, feet, at)) {
		return;
	}
	const uint8_t * f = frame_of(s, c, d);
	if (!f)
		return;
	const sheet & sh = sheets_of(h)[s % per_set];
	const bool added = h->flags & flag_add;

	// Its colours, through the fog.
	uint16_t colours[16];
	const int fog = on_screen ? 0 : renderer::fog_of(at.z);
	const uint16_t fog565 = fog_565();
	for (int i = 0; i < 16; i++) // a fire's light fades in the fog, toward nothing
		colours[i] = !fog ? sh.colours[i] : added ? mix(sh.colours[i], 0, fog) : mix(sh.colours[i], fog565, fog);

	struct plot_565 {
		const screen & to;
		const uint16_t * colours;
		bool added;
		int vx0, vy0;
		uint16_t * out;
#ifdef RENDER_DEPTH
		uint16_t depth;
		const uint16_t * zcol;
		uint8_t row_of[256]; // the renderer row under each screen row of the frame, as blit() maps them
#endif
		void column(int x) {
			out = to.px + x;
#ifdef RENDER_DEPTH
			zcol = renderer::zbuf + (x - vx0) * 2 / to.xscale2;
#endif
		}
		void pixel(int y, int i) {
#ifdef RENDER_DEPTH
			if (zcol[row_of[y - vy0] * renderer::width] >= depth)
				return;
#endif
			uint16_t & o = out[y * to.stride];
			o = added ? add(o, colours[i]) : colours[i];
		}
	} plot { to, colours, added, vx0, vy0, nullptr
#ifdef RENDER_DEPTH
		, 0, nullptr, {}
#endif
	};
#ifdef RENDER_DEPTH
	const int64_t dz = on_screen ? 65535 : (int64_t(renderer::depth_k) << 16) / at.z; // under the HUD's text alone
	plot.depth = static_cast<uint16_t>(dz > 65535 ? 65535 : dz);
	for (int y = vy0; y < vy1 && y - vy0 < 256; y++)
		plot.row_of[y - vy0] = static_cast<uint8_t>((y - vy0) * 2 / to.yscale2);
#endif
	laid l;
	if (lay(f, h->cell, at, vx0, vx1, vy0, vy1, l))
		raster(l, plot);
}

void spot(const screen & to, const int32_t pos[3], int32_t radius, uint16_t colour, bool glow, int level) {
	int32_t v[3];
	if (!at_depth(pos, v))
		return;
	const int32_t z = v[2];
	const int rows = renderer::view_rows(), fy = renderer::focal_rows();
	const int64_t half = renderer::width / 2;
	const int64_t fx = (half << 16) + (half * v[0] << 16) / z;
	const int64_t fr = (int64_t(renderer::centre_row()) << 16) + (int64_t(fy) * v[1] << 16) / z;
	const int cx = static_cast<int>((to.x0 * 2 * 65536LL + fx * to.xscale2) >> 17);
	const int cy = static_cast<int>((to.y0 * 2 * 65536LL + fr * to.yscale2) >> 17);
	int r = static_cast<int>((half * radius / z) * to.xscale2 / 2);
	r = r < 1 ? 1 : r > 60 ? 60 : r;
	const int fog = renderer::fog_of(z);
	const uint16_t fog565 = fog_565();
	uint16_t c = !fog ? colour : glow ? mix(colour, 0, fog) : mix(colour, fog565, fog);
	if (glow && level < 256)
		c = mix(0, c, level);
	const int vx0 = to.x0, vx1 = to.x0 + renderer::width * to.xscale2 / 2;
	const int vy0 = to.y0, vy1 = to.y0 + rows * to.yscale2 / 2;
#ifdef RENDER_DEPTH
	// Tested at its near side, so a burst on a wall shows whole.
	const int32_t zn = z - radius > renderer::near_plane * 4 ? z - radius : renderer::near_plane * 4;
	const int64_t dz = (int64_t(renderer::depth_k) << 16) / zn;
	const uint16_t depth = static_cast<uint16_t>(dz > 65535 ? 65535 : dz);
#endif
	for (int y = cy - r + 1; y < cy + r; y++) {
		if (y < vy0 || y >= vy1)
			continue;
		const int dy = y - cy;
		int w = 0;
		while ((w + 1) * (w + 1) + dy * dy < r * r)
			w++;
		for (int x = cx - w; x <= cx + w; x++) {
			if (x < vx0 || x >= vx1)
				continue;
#ifdef RENDER_DEPTH
			if (renderer::zbuf[((y - vy0) * 2 / to.yscale2) * renderer::width + (x - vx0) * 2 / to.xscale2] >= depth)
				continue;
#endif
			uint16_t & o = to.px[y * to.stride + x];
			o = glow ? add(o, c) : c;
		}
	}
}

} // namespace sprites
