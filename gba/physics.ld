/* What of the physics runs from IWRAM (gba.ld), for a game with no src/physics.ld of its own: the traces against
   a map. All of it is copied there each frame, at 7 cycles a word on a slow cart, so only what a frame runs a lot of. */
*hull_walk.o(.text .text.*)
*(.text.*10lite_levelIN*11trace_solidE*)
