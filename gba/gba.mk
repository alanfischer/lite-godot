# A game on the GBA: how the engine, its GBA side and the game become a ROM. The game's Makefile sets
# what is below, includes this, and adds its own data. Wanderyn's gba/ is an example.
#
#   LITE       where lite-godot is
#   GAME       the game's folder: game.cpp (app.h's functions), player_config.h, and game_gba.h, what
#              platform_gba.cpp needs of a game
#   MAPS       its maps' blobs (convert.py's), for the renderer's limits
#   TEX_RAM    bytes of EWRAM for a map's textures, if they fit (by default 80 KB): 0 for a game whose don't
#   GAME_ARCH  the game's code: -mthumb, or -marm if that is faster (below)
#   HOP_GODOT, HOP, PMOVE   where hop-godot, hop and pmove-godot are (by default beside lite-godot)
#
# $(eval $(call gba_rom,name,TITLE,FLAGS,CODE)) makes $(B)/name.gba, platform_gba.cpp compiled with
# FLAGS (none for the game itself); CODE is the four letters a real cart's header has (gbafix).
# The game assembles its data, the maps and resource_pack (resources.h), into $(B)/gamedata.o.
#
# Needs arm-none-eabi-gcc with its libstdc++ headers (devkitARM's, or a distribution's:
# gcc-arm-none-eabi and libstdc++-arm-none-eabi-newlib on Debian and Ubuntu), python3 with numpy and
# Pillow, a host C++ compiler, and to run a ROM headless ($(B)/mgba_run) libmgba's headers and library
# (libmgba-dev). For a real cart, have devkitPro's gbafix on PATH: it writes the logo hardware checks.

CROSS    ?= arm-none-eabi-
CC       := $(CROSS)gcc
CXX      := $(CROSS)g++
OBJCOPY  := $(CROSS)objcopy
HOSTCXX  ?= g++
HOSTCC   ?= gcc
PYTHON   ?= python3
GBAFIX   := $(shell command -v gbafix 2>/dev/null)

include $(LITE)/lite.mk
NE       := $(LITE)/src
NT       := $(LITE)/tools
NP       := $(LITE)/pc
NG       := $(LITE)/gba

# The walk's physics, header only: hop (hop::lite), hop-godot's BSP and heightfield traces, and
# pmove-godot's player move.
HOP_GODOT ?= $(LITE)/../hop-godot
TEX_RAM   ?= 81920
HOP       ?= $(HOP_GODOT)/extern/hop
PMOVE     ?= $(LITE)/../pmove-godot

B   := build
INC := $(AXES) -Isrc -I$(NG) -I$(NE) -I$(GAME) -I$(B) -I$(HOP)/include -I$(HOP_GODOT)/src -I$(PMOVE)/src

ARCH     := -mcpu=arm7tdmi -mtune=arm7tdmi -mthumb-interwork
# hop's fixed16 divide goes to the ARM routine in IWRAM (fixed16_gba.s), the same bits as hop's own:
# in every object, so that each sees hop the same way.
CXXFLAGS := $(ARCH) -O2 -g -std=c++20 -fno-exceptions -fno-rtti -fno-threadsafe-statics \
            -ffunction-sections -fdata-sections -Wall -Wextra -Wno-unused-parameter \
            -include $(NG)/fixed16_gba.h -DHOP_FIXED16_DIV_RAW=gba_div16 $(INC)
CXXFLAGS += $(if $(CART_TIMING),-DCART_TIMING=$(CART_TIMING)) # gba.h
# The game's src/physics.ld, or this one's: what gba.ld has take turns in IWRAM with the renderer.
PHYSICS_LD := $(firstword $(wildcard src/physics.ld) $(NG)/physics.ld)
# The same, for what runs from the hardware sprites' video memory.
SPRITE_RAM_LD := $(firstword $(wildcard src/sprite_ram.ld) $(NG)/sprite_ram.ld)
LDFLAGS  := $(ARCH) -mthumb -nostartfiles -L src -L $(NG) -T $(NG)/gba.ld -Wl,--gc-sections -Wl,--no-warn-rwx-segments \
            -Wl,--print-memory-usage -specs=nosys.specs

# walk.o before game.o: the templates both instantiate (pmove's tick, hop::lite's traces) are kept
# from the first object that has them, and walk.o's are its -O3 ARM ones.
OBJS := $(B)/crt0.o $(B)/hull_walk.o $(B)/walk.o $(B)/game.o $(B)/loop.o $(B)/render.o $(B)/ground.o $(B)/ground_arm.o \
        $(B)/span_arm.o $(B)/face_arm.o $(B)/texture_arm.o $(B)/walk_arm.o $(B)/hud.o $(B)/sprites.o $(B)/sprites_gba.o $(B)/sound_gba.o $(B)/fixed16_gba.o $(B)/fixed16_gba_s.o $(B)/gamedata.o

all:

$(B):
	mkdir -p $@

$(B)/tables.h: $(NT)/gen_tables.py | $(B)
	$(PYTHON) $< $@

# For convert.py --ground: the floor each hull walks on.
$(B)/grow_ground: $(NT)/grow_ground.cpp $(NE)/map.h | $(B)
	$(HOSTCXX) -O2 -std=c++17 -Wall -Wextra $(AXES) -I$(HOP)/include -I$(HOP_GODOT)/src -I$(NE) $< -o $@

HDRS := $(wildcard src/*.h) $(NG)/*.h $(NE)/*.h $(GAME)/*.h $(B)/tables.h

# The renderer's arrays with an entry for each face, node and leaf: as big as the ROM's maps need.
$(B)/map_limits.h: $(NT)/map_limits.py $(MAPS)
	$(PYTHON) $< $(MAPS) -o $@
$(B)/render.o: $(B)/map_limits.h
$(B)/render.o: CXXFLAGS += -DMAP_LIMITS='"map_limits.h"'

# The renderer and the ground are ARM code: the renderer runs from IWRAM's 32-bit bus, and the
# ground's hot loops are in IWRAM (.iwram), the rest in the cartridge.
$(B)/render.o $(B)/ground.o: $(B)/%.o: $(NE)/%.cpp $(HDRS)
	$(CXX) $(CXXFLAGS) -marm -fno-tree-loop-distribute-patterns -c $< -o $@

# The walk (pmove and hop::lite) is ARM code too, at -O3, run from the cartridge: faster there than
# Thumb, for all the 32-bit bus it lacks.
$(B)/walk.o: $(NE)/walk.cpp $(HDRS)
	$(CXX) $(CXXFLAGS) -marm -O3 -c $< -o $@

# The hull walk the traces share, in IWRAM (hull_walk.cpp, gba.ld).
$(B)/hull_walk.o: $(NG)/hull_walk.cpp $(HDRS)
	$(CXX) $(CXXFLAGS) -marm -Os -c $< -o $@

# The game is Thumb, which the cartridge's 16-bit bus is quicker with; or ARM (GAME_ARCH := -marm), if it has many 32 x 32 -> 64
# products (each fixed16 one, and each divide by a constant), which in Thumb are library calls.
GAME_ARCH ?= -mthumb
$(B)/game.o: $(GAME)/game.cpp $(HDRS)
	$(CXX) $(CXXFLAGS) $(GAME_ARCH) -c $< -o $@

# Everything else is Thumb, in the cartridge.
$(B)/hud.o $(B)/sprites.o $(B)/loop.o: $(B)/%.o: $(NE)/%.cpp $(HDRS)
	$(CXX) $(CXXFLAGS) -mthumb -c $< -o $@
$(B)/sprites_gba.o $(B)/sound_gba.o $(B)/fixed16_gba.o: $(B)/%.o: $(NG)/%.cpp $(HDRS)
	$(CXX) $(CXXFLAGS) -mthumb -c $< -o $@
$(B)/crt0.o $(B)/ground_arm.o $(B)/span_arm.o $(B)/face_arm.o $(B)/texture_arm.o $(B)/walk_arm.o: $(B)/%.o: $(NG)/%.s $(NG)/render_arm.inc | $(B)
	$(CC) $(ARCH) -Wa,-I$(NG) -c $< -o $@
$(B)/fixed16_gba_s.o: $(NG)/fixed16_gba.s | $(B)
	$(CC) $(ARCH) -c $< -o $@

define gba_rom
$(B)/platform_$(1).o: $(NG)/platform_gba.cpp $$(HDRS)
	$$(CXX) $$(CXXFLAGS) -mthumb -DTEX_RAM=$(TEX_RAM) $(3) -c $$< -o $$@
$(B)/$(1).elf: $$(OBJS) $(B)/platform_$(1).o $(NG)/gba.ld $(PHYSICS_LD) $(SPRITE_RAM_LD)
	$$(CXX) $$(LDFLAGS) $$(OBJS) $(B)/platform_$(1).o -lstdc++ -lc -lgcc -o $$@ -Wl,-Map,$(B)/$(1).map
$(B)/$(1).gba: $(B)/$(1).elf $(NG)/gbaheader.py
	$$(OBJCOPY) -O binary $$< $$@
	$$(PYTHON) $(NG)/gbaheader.py $$@ $(2)
	$$(if $$(GBAFIX),$$(GBAFIX) -t$(2) $(if $(4),-c$(4)) $$@)
	@$$(CROSS)size $$<
endef

# libmgba: where the system has it, or Homebrew's (on a Mac).
BREW       := $(shell brew --prefix 2>/dev/null)
MGBA_FLAGS ?= $(if $(wildcard $(BREW)/include/mgba),-I$(BREW)/include -L$(BREW)/lib)
$(B)/mgba_run: $(NG)/mgba_run.c | $(B)
	$(HOSTCC) -O2 -Wall $(MGBA_FLAGS) $< -o $@ -lmgba

# On the PC: the walk's check, and the renderer.
$(B)/walk_hash: $(NP)/walk_hash.cpp $(NE)/walk.cpp $(NE)/*.h $(GAME)/player_config.h $(B)/tables.h
	$(HOSTCXX) -O2 -std=c++20 -Wall -Wextra -Wno-unused-parameter $(AXES) -I$(NE) -I$(GAME) -I$(B) -I$(HOP)/include -I$(HOP_GODOT)/src \
		-I$(PMOVE)/src $(NP)/walk_hash.cpp $(NE)/walk.cpp -o $@
$(B)/native: $(NE)/render.cpp $(NE)/ground.cpp $(NE)/hud.cpp $(NP)/main.cpp $(NE)/*.h $(B)/tables.h
	$(HOSTCXX) -O2 -g -std=c++20 -Wall -I$(NE) -I$(B) \
		$(NE)/render.cpp $(NE)/ground.cpp $(NE)/hud.cpp $(NP)/main.cpp -o $@

clean:
	rm -rf $(B)

.PHONY: all clean
