// Where the GBA keeps things (gba/gba.ld): 32 KB of fast memory, IWRAM, which the renderer's hot code
// and tables get; the hardware sprites' 16 KB of video memory, nearly as fast for code, which has what else
// runs each frame (sprite_ram.ld); the slow EWRAM; and the cartridge, slowest. Elsewhere these say nothing.
#pragma once

#if defined(__arm__)
#define EWRAM_BSS __attribute__((section(".ewram_bss")))
// For an inline variable or function (COLD_INLINE, PHYSICS_INLINE), by a name no other has: two in one section are one group to the linker, and
// where it has another file's copy of the first, the second goes with it, unsaid.
#define EWRAM_INLINE(name) __attribute__((section(".ewram_bss.inline." #name)))
#define IWRAM_DATA __attribute__((section(".iwram_data")))
#define IWRAM_ROWS __attribute__((section(".iwram_rows"))) // only while the renderer draws (gba.ld)
#define IWRAM_DRAW __attribute__((target("arm"), section(".iwram_draw"), noinline)) // the same, as IWRAM_ROWS
#define IWRAM_CODE __attribute__((target("arm"), section(".iwram"), noinline)) // ARM, in Thumb files too
#define SMALL __attribute__((optimize("Os"))) // where IWRAM is wanted more than the time
// Run each frame: the sprites' video memory, if sprite_ram.ld has it. Thumb, for its 16-bit bus; or ARM, where there are
// 64-bit products.
#define WARM __attribute__((target("thumb"), section(".warm"), noinline))
#define WARM_ARM __attribute__((target("arm"), section(".warm"), noinline))
#define WARM_BRUSH __attribute__((target("thumb"), section(".warm.brush"), noinline)) // the same, for brushes that move
#define WARM_BRUSH_ARM __attribute__((target("arm"), section(".warm.brush"), noinline))
#define COLD __attribute__((section(".rom_text"), noinline)) // run once a frame or less: ROM
#define COLD_INLINE(name) __attribute__((section(".rom_text.inline." #name), noinline)) // the same, for an inline function
// An inline function that a tick runs a lot of: IWRAM, while nothing is drawn (gba.ld).
#define PHYSICS_INLINE(name) __attribute__((section(".iwram_physics.inline." #name), noinline))
#else
#define EWRAM_BSS
#define EWRAM_INLINE(name)
#define IWRAM_DATA
#define IWRAM_ROWS
#define IWRAM_CODE __attribute__((noinline))
#define IWRAM_DRAW __attribute__((noinline))
#define SMALL
#define WARM
#define WARM_ARM
#define WARM_BRUSH
#define WARM_BRUSH_ARM
#define COLD
#define COLD_INLINE(name)
#define PHYSICS_INLINE(name)
#endif
