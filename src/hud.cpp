#include "hud.h"

#include <string.h>

#include "render.h"
#include "sections.h"

namespace hud {
namespace {

// 3x5 glyphs, 15 bits, top row in the high bits, left column the high bit of each row.
constexpr uint16_t digits[10] = { 0x7B6F, 0x2C97, 0x73E7, 0x73CF, 0x5BC9, 0x79CF, 0x79EF, 0x7249, 0x7BEF, 0x7BCF };
constexpr uint16_t letters[26] = { 0x2BED, 0x6BAE, 0x3923, 0x6B6E, 0x79A7, 0x79A4, 0x396B, 0x5BED, 0x7497,
	                               0x126A, 0x5BAD, 0x4927, 0x5FED, 0x6B6D, 0x2B6A, 0x6BA4, 0x2B73, 0x6BAD,
	                               0x388E, 0x7492, 0x5B6F, 0x5B6A, 0x5BFD, 0x5AAD, 0x5A92, 0x72A7 };
constexpr char upper(char c) { return static_cast<char>(c >= 'a' && c <= 'z' ? c - 'a' + 'A' : c); }
constexpr uint16_t glyph(char c) {
	c = upper(c);
	if (c >= '0' && c <= '9')
		return digits[c - '0'];
	if (c >= 'A' && c <= 'Z')
		return letters[c - 'A'];
	switch (c) {
	case '.':
		return 0x0002;
	case ',':
		return 0x0014;
	case '\'':
		return 0x2400;
	case '!':
		return 0x2482;
	case '?':
		return 0x7282;
	case ':':
		return 0x0410;
	case '%':
		return 0x52A5;
	case '/':
		return 0x12A4;
	case '-':
		return 0x01C0;
	case '=':
		return 0x0E38;
	default:
		return 0;
	}
}

// The text grid's pixel x, y: as many columns as make one of the grid's.
void dot(renderer::pixel * fb, int x, int y, uint8_t c, uint16_t * over) {
	if (x < 0 || x >= columns || y < 0 || y + 1 >= renderer::max_rows)
		return;
	const renderer::pixel v = renderer::pixel_of(c);
#ifdef RENDER_WIDE
	const int k = renderer::width / columns;
	for (int i = y * renderer::width + x * k, e = i + k; i < e; i++) {
		fb[i] = fb[i + renderer::width] = v;
		if (over)
			over[i] = over[i + renderer::width] = 0xFFFF;
	}
#else // one column to the grid's
	fb[y * renderer::width + x] = v;
	fb[(y + 1) * renderer::width + x] = v;
	if (over)
		over[y * renderer::width + x] = over[(y + 1) * renderer::width + x] = 0xFFFF;
#endif
}

#ifndef RENDER_WIDE
// The frame's pixels each glyph sets, as bytes from its top left, two to a word: first the lit ones, each of its own two
// rows tall, then its shadow's, a pixel right and down, where it isn't lit. An odd last one is there twice.
struct strokes {
	uint32_t at[23] = {};
	uint8_t lit = 0, all = 0; // words
};
constexpr strokes strokes_of(uint32_t g) {
	bool on[11][4] = {};
	for (int row = 0; row < 5; row++)
		for (int col = 0; col < 3; col++)
			if (g & (1u << (14 - row * 3 - col)))
				on[row * 2][col] = on[row * 2 + 1][col] = true;
	strokes s;
	int n = 0; // halves of a word
	auto add = [&](int x, int y) {
		const uint32_t at = static_cast<uint32_t>(y * renderer::width + x) * sizeof(renderer::pixel);
		s.at[n >> 1] = n & 1 ? (s.at[n >> 1] & 0xFFFF) | at << 16 : at | at << 16;
		n++;
	};
	for (int y = 0; y < 11; y++)
		for (int x = 0; x < 4; x++)
			if (on[y][x])
				add(x, y);
	n = (n + 1) & ~1;
	s.lit = static_cast<uint8_t>(n / 2);
	for (int y = 1; y < 11; y++)
		for (int x = 1; x < 4; x++)
			if (on[y - 1][x - 1] && !on[y][x])
				add(x, y);
	s.all = static_cast<uint8_t>((n + 1) / 2);
	return s;
}
constexpr int first_glyph = ' ', num_glyphs = '_' - first_glyph;
struct stroke_table {
	strokes of[num_glyphs];
};
constexpr stroke_table all_strokes() {
	stroke_table t;
	for (int i = 0; i < num_glyphs; i++)
		t.of[i] = strokes_of(glyph(static_cast<char>(first_glyph + i)));
	return t;
}
constexpr stroke_table table = all_strokes();

IWRAM_CODE void draw_strokes(renderer::pixel * p, const strokes & s, uint32_t c) {
	const uint32_t * at = s.at;
	const uint32_t * const lit = at + s.lit, * const all = at + s.all;
	auto put = [p](uint32_t to, uint32_t colour) { renderer::put(*reinterpret_cast<renderer::pixel *>(reinterpret_cast<uint8_t *>(p) + to), colour); };
	for (; at < lit; at++) {
		const uint32_t two = *at;
		put(two & 0xFFFF, c);
		put(two >> 16, c);
	}
	for (; at < all; at++) {
		const uint32_t two = *at;
		put(two & 0xFFFF, black);
		put(two >> 16, black);
	}
}

// A glyph wholly on the grid.
void whole_glyph(renderer::pixel * p, char ch, uint8_t c) {
	const int i = upper(ch) - first_glyph;
	if (i > 0 && i < num_glyphs)
		draw_strokes(p, table.of[i], c);
}
#endif

} // namespace

int text(renderer::pixel * fb, int x, int y, const char * s, uint8_t colour, uint16_t * over) {
	for (; *s; s++, x += 4) {
#ifndef RENDER_WIDE
		if (!over && x >= 0 && x + 4 <= columns && y >= 0 && y + 11 <= renderer::max_rows) {
			whole_glyph(fb + y * renderer::width + x, *s, colour);
			continue;
		}
#endif
		const uint16_t g = glyph(*s);
		for (int row = 0; row < 5; row++)
			for (int col = 0; col < 3; col++)
				if (g & (1 << (14 - row * 3 - col))) {
					dot(fb, x + col + 1, y + row * 2 + 1, black, over);
					dot(fb, x + col, y + row * 2, colour, over);
				}
	}
	return x;
}

void centred(renderer::pixel * fb, int y, const char * s, uint16_t * over) {
	text(fb, (columns - static_cast<int>(strlen(s)) * 4) / 2, y, s, white, over);
}

char * utoa(uint32_t v, char * buf) {
	char tmp[12];
	int n = 0;
	do {
		tmp[n++] = static_cast<char>('0' + v % 10);
		v /= 10;
	} while (v);
	for (int i = 0; i < n; i++)
		buf[i] = tmp[n - 1 - i];
	buf[n] = 0;
	return buf;
}

char * itoa(int32_t v, char * buf) {
	buf[0] = '-';
	utoa(v < 0 ? 0u - static_cast<uint32_t>(v) : static_cast<uint32_t>(v), buf + (v < 0));
	return buf;
}

char * hex(uint64_t v, char * buf) {
	for (int i = 0; i < 16; i++)
		buf[i] = "0123456789abcdef"[v >> (60 - 4 * i) & 15];
	buf[16] = 0;
	return buf;
}

char * tenths(uint32_t v, char * buf) {
	char * p = buf;
	utoa(v / 10, p);
	while (*p)
		p++;
	*p++ = '.';
	*p++ = static_cast<char>('0' + v % 10);
	*p = 0;
	return buf;
}

char * cat(char * dst, const char * src) {
	while (*src)
		*dst++ = *src++;
	*dst = 0;
	return dst;
}

} // namespace hud
