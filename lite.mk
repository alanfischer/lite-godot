# What every compile on lite-godot shares, for a game's Makefile: `include $(LITE)/lite.mk`.
#
# Godot's axes, y up, in hop-godot's and pmove-godot's headers too (their default is a BSP's, z up).
# A build that forgets one stops at a static_assert. Without make, define both the same way.
AXES := -DHOPBSP_UP=1 -DPMOVE_UP=1
