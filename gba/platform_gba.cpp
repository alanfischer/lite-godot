// The GBA's side of platform.h, and main(). The renderer draws straight into mode 4's hidden page
// (each of its cells is two mode-4 pixels), which present() shows at the next vertical blank. The
// sprites are drawn into it too, before the HUD (sprites_gba.h). The music and the voices
// play from the cartridge (sound_gba.h). The game's data is in the cartridge, read in place.
//
// What is a game's here is in its game_gba.h, in namespace game_gba: start() (its maps; false if one is
// rejected), frame() (false to stop), and walking_help and flying_help (platform.h's help). For a
// check or a demo of its own it has check_gba.h or demo_gba.h, built with GBA_CHECK or GBA_DEMO.
//
// Keys:
//   D-pad up/down     forward / back          L / R          strafe
//   D-pad left/right  turn                    A              jump (flying: up)
//   Select + up/down  look up / down          B              swing or fire what is held (flying: down)
//   Select + L / R    change the view (Select first)   Start  fly from here / walk from here
//   Select + A        the map's next camera   Select + left/right  the item before / after
//   Select + B        use what is looked at, in a game that has it
//   Select + Start    the game's menu, if it has one
//   In the credits, A or B goes on; on the black after them, any button starts the game again.
#include <stdint.h>
#include <string.h>

#include "game_gba.h"
#include "gba.h"
#include "hud.h"
#include "platform.h"
#include "render.h"
#include "resources.h"
#include "sound_gba.h"
#include "sprites_gba.h"
#include "walk.h"

extern "C" const uint8_t resource_pack[]; // the game's, little-endian (resources.h)
extern "C" char __ewram_bss_end[];

namespace {

enum key_bits {
	key_a = 1,
	key_b = 2,
	key_select = 4,
	key_start = 8,
	key_right = 16,
	key_left = 32,
	key_up = 64,
	key_down = 128,
	key_r = 256,
	key_l = 512
};

[[maybe_unused]] uint16_t keys() { return static_cast<uint16_t>(~REG_KEYINPUT & 0x3FF); }

// Mode 4. The renderer draws into a buffer not on the screen; queue() has the vertical blank's
// interrupt show it (gba::screens) and goes on to the next at once, with no wait for the blank,
// where there is a buffer free. In the half-rows view there are three, so there always is: two in a page, one below the
// other (gba::second_half; the lower is shown by BG2's reference row), and with HUD_STRIP the strip below both; and one at the
// top of the other page, whose bottom has textures. The other views, and the pictures, fill a page, so there are two, and
// the one queued has to be shown before the other can be drawn over: hidden() waits for that, not queue(), so that the
// world's ticks, which come first, have the time.
int buffers = 2; // 2 or 3
int drawing = 1; // the buffer drawn into, or -1 till hidden() finds the next
uint16_t * page(int p) { return reinterpret_cast<uint16_t *>(0x06000000 + p * 0xA000); }
uint16_t * buffer(int b) { return buffers == 3 ? page(b >> 1) + (b & 1) * gba::second_half * renderer::width : page(b); }
// The buffer to draw: one neither on the screen nor queued, once there is one.
uint16_t * hidden() {
	while (drawing < 0) {
		REG_IME = 0;
		const int shown = gba::screens.shown, queued = gba::screens.queued;
		REG_IME = 1;
		for (int b = 0; b < buffers && drawing < 0; b++)
			if (b != shown && b != queued)
				drawing = b;
	}
	return buffer(drawing);
}
uint16_t dispcnt_of(int b) { return static_cast<uint16_t>(4 | 0x400 | ((buffers == 3 ? b >> 1 : b) ? 0x10 : 0)); } // mode 4, BG2
int32_t bg2y_of(int b) { return buffers == 3 && (b & 1) ? gba::second_half << 8 : 0; }
// How far down the frame a line of the screen is, Q8: its rows, half the lines or fewer, over all of them.
uint16_t row_step() {
	const int rows = renderer::view_rows();
	return static_cast<uint16_t>(buffers == 3 ? (rows * 256 + gba::half_rows) / (2 * gba::half_rows) : 0x100);
}
uint16_t display() { return dispcnt_of(gba::screens.shown); }
void wait_vblank() {
	while (REG_VCOUNT >= 160) {
	}
	while (REG_VCOUNT < 160) {
	}
}
// The buffer drawn shown at the next vertical blank, in place of one queued and not yet shown.
void queue() {
	if (drawing < 0)
		return; // nothing drawn since the last
#ifdef HUD_STRIP
	if (gba::screens.strip) // the view's last line runs on into the strip's first
		memset(buffer(drawing) + renderer::view_rows() * renderer::width, 0, 2 * renderer::width);
#endif
	REG_IME = 0;
	gba::screens.dispcnt = dispcnt_of(drawing);
	gba::screens.bg2y = bg2y_of(drawing);
	gba::screens.bg2pd = row_step();
	gba::screens.queued = static_cast<int8_t>(drawing);
	REG_IME = 1;
	drawing = -1;
}
// The buffer drawn, on the screen when this returns.
[[maybe_unused]] void flip() {
	queue();
	while (gba::screens.queued >= 0) {
	}
}
// n buffers, the first on the screen now (the interrupt's queue emptied), the second to draw.
void use_buffers(int n) {
	while (gba::screens.queued >= 0) {
	}
	wait_vblank(); // the switch below between frames
	buffers = n;
	renderer::texture_slots(reinterpret_cast<uint8_t *>(page(1) + 80 * renderer::width), n == 3 ? 4 : 0);
	REG_IME = 0;
	gba::screens.shown = 0;
	gba::screens.strip = false; // show_view's to say
	gba::screens.dispcnt = dispcnt_of(0);
	gba::screens.bg2y = bg2y_of(0);
	REG_DISPCNT = dispcnt_of(0);
	REG_BG2Y = bg2y_of(0);
	REG_IME = 1;
	drawing = 1;
}

// The views, the default first: half the rows, shown twice each, is the one that keeps Wanderyn's
// island at 15 fps or more almost everywhere.
constexpr platform::view views[] = {
#ifdef HUD_STRIP
	{ 64, 60, 120, "HALF", { 51, 43 } }, // 120 x 64, each row shown twice or in slow frames more, and the strip
#else
	{ 80, 60, 120, "HALF", { 64, 53 } }, // 120 x 80, each row shown twice; in slow frames fewer, more than twice
#endif
	{ 128, 120, 120, "BAR" }, // 120 x 128, a 32-row bar below: black, or the strip
	{ 160, 120, 120, "FULL" }, // the whole screen
};
constexpr int num_views = sizeof views / sizeof views[0];

// Textures copied out of the cartridge, if they fit: EWRAM's 16-bit
// bus with no wait states, against the cartridge's waits.
uint8_t tex_ram[TEX_RAM + 4] EWRAM_BSS;

#ifdef HUD_STRIP
// The letters the strip has, drawn again only where they change: it is on the screen as they are.
struct strip_line {
	alignas(4) char letters[(platform::strip_columns + 3) & ~3]; // whole words: quicker to compare
};
strip_line strip_has[platform::strip_lines] EWRAM_BSS;
uint16_t * strip_at(int line, int column) {
	return page(0) + (gba::strip_row + 3 + 13 * line) * renderer::width + 4 * column;
}
#endif

} // namespace

#ifdef GBA_CHECK
#include "check_gba.h"
#endif
#ifdef GBA_DEMO
#include "demo_gba.h"
#endif

namespace platform {

uint16_t * frame() { return hidden(); }

void set_palette(const uint16_t * colours) {
	for (int i = 0; i < 256; i++)
		PALETTE[i] = colours[i];
	gba_sprites::set_palette(colours);
	REG_DISPCNT = display();
}

int num_views() { return ::num_views; }
const view & view_of(int v) { return views[v]; }

void show_view(int v) {
	const bool half = views[v].rows <= gba::half_rows;
	const int lines = half ? 2 * views[v].rows : views[v].rows; // of the screen
	use_buffers(half ? 3 : 2);
	REG_BG2PA = 0x100;
	gba::screens.bg2pd = row_step();
	REG_BG2PD = row_step();
	gba_sprites::set_view_lines(lines);
	// Whatever the view leaves below it is the status bar: black on both pages.
	const int from = half ? renderer::max_rows : views[v].rows;
	for (int p = 0; p < 2; p++) {
		uint16_t * fb = page(p);
		for (int i = from * renderer::width; i < renderer::max_rows * renderer::width; i++)
			fb[i] = 0;
	}
#ifdef HUD_STRIP
	if (lines <= gba::strip_line) {
		memset(strip_has, ' ', sizeof strip_has);
		if (half) { // the strip, and the black row below what is on the screen till the first frame is
			memset(page(0) + gba::strip_row * renderer::width, 0, static_cast<size_t>(renderer::max_rows - gba::strip_row) * 2 * renderer::width);
			memset(buffer(0) + views[v].rows * renderer::width, 0, 2 * renderer::width);
		}
		gba::screens.strip = true;
	}
#endif
}

#ifdef HUD_STRIP
bool has_strip() { return gba::screens.strip; }
void strip_text(int line, const char * s, const char * corner) {
	strip_line now;
	char * const row = now.letters, * const had = strip_has[line].letters;
	memset(row, ' ', sizeof now);
	const int n = static_cast<int>(strlen(s)), m = static_cast<int>(strlen(corner));
	const int from = n < strip_columns ? (strip_columns - n) / 2 : 0;
	memcpy(row + from, s, static_cast<size_t>(n < strip_columns ? n : strip_columns));
	if (!n || m < from)
		memcpy(row, corner, static_cast<size_t>(m));
	if (!memcmp(row, had, sizeof now))
		return;
	for (int c = 0; c < strip_columns; c++) {
		if (row[c] == had[c])
			continue;
		had[c] = row[c];
		uint16_t * const at = strip_at(line, c);
		for (int y = 0; y < 11; y++)
			for (int x = 0; x < 4; x++)
				at[y * renderer::width + x] = 0;
		const char letter[2] = { row[c], 0 };
		hud::text(at, 0, 0, letter);
	}
}
#endif

void sprites_ahead(const sprites::item * items, int n) { gba_sprites::ahead(items, n); }
void frame_drawn() { gba_sprites::draw(hidden()); }
#if !defined(GBA_CHECK) && !defined(GBA_DEMO)
void present() { queue(); }
#endif

uint32_t actions() {
#ifdef GBA_DEMO
	return demo::actions();
#endif
	const uint16_t k = keys();
	uint32_t a = 0;
	// L or R held since before Select is a strafe, and Select for something else: not a change of view.
	static uint16_t strafing;
	strafing = k & (k & key_select ? strafing : key_l | key_r);
#ifdef GBA_CHECK
	if (k & check::quit)
		return act_quit;
#endif
	if (k & key_select) { // Select chords: looking, the views, the next camera
		if (k & key_up)
			a |= act_look_up;
		if (k & key_down)
			a |= act_look_down;
		if (k & key_left)
			a |= act_item_prev;
		if (k & key_right)
			a |= act_item_next;
		if (k & ~strafing & key_l)
			a |= act_view_prev;
		if (k & ~strafing & key_r)
			a |= act_view_next;
		if (k & key_a)
			a |= act_next_camera;
		if (k & key_b)
			a |= act_use;
		if (k & key_start)
			a |= act_menu;
		return a;
	}
	if (k & key_up)
		a |= act_forward;
	if (k & key_down)
		a |= act_back;
	if (k & key_left)
		a |= act_turn_left;
	if (k & key_right)
		a |= act_turn_right;
	if (k & key_l)
		a |= act_strafe_left;
	if (k & key_r)
		a |= act_strafe_right;
	if (k & key_a)
		a |= act_rise;
	if (k & key_b)
		a |= act_attack | act_sink; // walking, the one; flying, the other
	if (k & key_start)
		a |= act_fly;
	return a;
}

const char * help(int line, bool flying) {
	return line >= 0 && line < 4 ? (flying ? game_gba::flying_help : game_gba::walking_help)[line] : nullptr;
}

#ifndef GBA_CHECK
// Timers 2 and 3 count CPU cycles, 2^24 a second.
uint32_t ticks() { return gba::cycles(); }
#endif
uint32_t ticks_to_us(uint32_t t) { return static_cast<uint32_t>((static_cast<uint64_t>(t) * 15625) >> 18); }

uint8_t * texture_ram(uint32_t & size) {
	size = TEX_RAM;
	return tex_ram;
}

// The pack is in the cartridge, its entries read where they are: nothing to free.
const uint8_t * resource_index() { return resource_pack; }
const uint8_t * load_resource(const resources::entry & e) { return resource_pack + e.offset; }
void free_resource(const uint8_t *) {}

void play_music(const char * name) { gba_sound::play_music(name); }
void play_voice(const char * name) { gba_sound::play_voice(name); }

// One clock, 16.78 MHz.
void fast_clock(bool) {}
int clock_mhz() { return 0; }

// The picture (packed to fit 240 x 160) on the whole screen at full rows, its 16 colours the
// palette's first, black (17th) around it. With no picture the page is colour 0, black in the maps'
// palettes too, so that it stays black while a map loads after it.
void show_picture(const resources::image * im, int level) {
	const uint8_t black = im ? 16 : 0;
	if (buffers != 2 || gba::screens.strip)
		use_buffers(2); // a whole page
	PALETTE[black] = 0;
	uint16_t * const fb = hidden();
	for (int i = 0; i < 240 * 160 / 2; i++)
		fb[i] = black * 0x101;
	if (im && im->w <= 240 && im->h <= 160) {
		for (int i = 0; i < 16; i++) { // RGB565 to BGR555, times level
			const uint16_t c = im->colours[i];
			const int r = ((c >> 11) * level) >> 8, g = (((c >> 6) & 31) * level) >> 8, b = ((c & 31) * level) >> 8;
			PALETTE[i] = static_cast<uint16_t>(r | g << 5 | b << 10);
		}
		const int x0 = (240 - im->w) / 4 * 2, y0 = (160 - im->h) / 2; // even: two pixels a cell
		const uint8_t * px = im->pixels();
		for (int y = 0; y < im->h; y++) {
			uint16_t * row = fb + ((y0 + y) * 240 + x0) / 2;
			for (int x = 0; x < im->w; x += 2, px++)
				row[x / 2] = static_cast<uint16_t>((*px >> 4) | (*px & 15) << 8);
		}
	}
	REG_BG2PD = 0x100;
	present();
}

uint32_t free_ram() { return 0x02040000u - reinterpret_cast<uint32_t>(__ewram_bss_end); }

} // namespace platform

extern "C" int main();

int main() {
	gba::set_cart_timing();
	gba::start_log();
	gba::start_cycle_counter();
	gba_sound::init();
	renderer::clock = [] { return gba::cycles(); };
#ifdef GBA_CHECK
	check::walk_hashes();
#endif
	if (!game_gba::start()) {
		gba::log("a map or hull blob was rejected");
		for (;;) {
		}
	}
	while (game_gba::frame()) {
	}
#ifdef GBA_CHECK
	check::log_sprite_time();
#endif
#ifdef GBA_DEMO
	demo::log_end();
#endif
	gba::log("CHECK DONE"); // the check's script quits; the game itself never does
	for (;;) {
	}
}
