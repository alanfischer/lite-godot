/* GBA memory map. IWRAM (32 KB, 32-bit, no wait states) is the renderer's: its hot code (render.o, ARM,
   and every .iwram section) and the variables of render.o and ground.o that they don't put in
   EWRAM themselves. Its first part takes turns: the physics has it while nothing is drawn (physics.ld).
   Every other variable (the game's, the walk's, the sprites', the libraries')
   goes to EWRAM (256 KB, 16-bit), and the rest of the code and data stays in the cartridge. */
OUTPUT_FORMAT("elf32-littlearm")
OUTPUT_ARCH(arm)
ENTRY(_start)

MEMORY {
    rom   (rx)  : ORIGIN = 0x08000000, LENGTH = 32M
    iwram (rwx) : ORIGIN = 0x03000000, LENGTH = 0x6F00   /* the rest: 4 KB stack, BIOS area */
    ewram (rwx) : ORIGIN = 0x02000000, LENGTH = 256K
    sprite_ram (rwx) : ORIGIN = 0x06014000, LENGTH = 16K /* the hardware's sprites', which we have none of */
}

SECTIONS {
    /* The first part of IWRAM holds one of two things (render.cpp's swap_in): .iwram_draw, the renderer's
       code and rows, inside renderer::render() and draw_through(); .iwram_physics, the traces the player
       and the creatures move and see by, everywhere else. Neither may call the other. */
    OVERLAY 0x03000000 : NOCROSSREFS AT (__swap_lma) {
        .iwram_draw {
            *(.iwram_rows) /* first: what the physics leaves here needs no putting back */
            __draw_code_start = .;
            *(.iwram.span_arm .iwram.face_arm .iwram.texture_arm .iwram.walk_arm .iwram_draw)
            . = ALIGN(4);
            __draw_code_end = .;
        }
        .iwram_physics {
            __iwram_physics_start = .;
            INCLUDE physics.ld
            *(.iwram_physics.inline.*)
            . = ALIGN(4);
            __iwram_physics_end = .;
        }
    } > iwram
    /* Code that runs each frame and IWRAM has no room for, in video memory: a 16-bit bus, with no wait states. It
       takes no single bytes written, so code alone. */
    .sprite_ram : AT(__sprite_ram_lma) {
        __sprite_ram_start = .;
        INCLUDE sprite_ram.ld
        . = ALIGN(4);
        __sprite_ram_end = .;
    } > sprite_ram
    .text : {
        KEEP(*(.crt0))
        *(.rom_text .rom_text.* .warm .warm.*)
        *(EXCLUDE_FILE(*render.o *hull_walk.o) .text EXCLUDE_FILE(*render.o *hull_walk.o) .text.*)
        *(.glue_7 .glue_7t .v4_bx .vfp11_veneer)
        . = ALIGN(4);
    } > rom
    .rodata : { *(.rodata .rodata.*) . = ALIGN(4); } > rom
    .ARM.exidx : { __exidx_start = .; *(.ARM.exidx*) __exidx_end = .; } > rom
    .init_array : {
        __init_array_start = .;
        KEEP(*(SORT(.init_array.*)))
        KEEP(*(.init_array))
        __init_array_end = .;
    } > rom
    . = ALIGN(4);
    __swap_lma = .;
    __iwram_lma = __swap_lma + SIZEOF(.iwram_draw) + SIZEOF(.iwram_physics);

    .iwram : AT(__iwram_lma) {
        __iwram_start = .;
        *render.o(.text .text.*)
        *(.iwram .iwram.* .iwram_data)
        *render.o(.data .data.*)
        *ground.o(.data .data.*)
        . = ALIGN(4);
        __iwram_end = .;
    } > iwram
    .bss (NOLOAD) : {
        __bss_start = .;
        *render.o(.bss .bss.* COMMON)
        *ground.o(.bss .bss.* COMMON)
        . = ALIGN(4);
        __bss_end = .;
    } > iwram

    __ewram_lma = __iwram_lma + SIZEOF(.iwram);
    .ewram : AT(__ewram_lma) {
        __ewram_start = .;
        *(.ewram .ewram.*)
        *(.data .data.*)
        . = ALIGN(4);
        __ewram_end = .;
    } > ewram
    __sprite_ram_lma = __ewram_lma + SIZEOF(.ewram);
    .ewram_bss (NOLOAD) : {
        __ewram_bss_start = .;
        *(.ewram_bss .ewram_bss.*)
        *(.bss .bss.* COMMON)
        . = ALIGN(4);
        __ewram_bss_end = .;
        __end__ = .;
        end = .;
    } > ewram

    /DISCARD/ : { *(.comment) *(.ARM.attributes) }
}
