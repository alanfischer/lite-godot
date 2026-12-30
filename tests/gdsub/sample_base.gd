@abstract
extends "sample_host.gd"
## What sample.gd is made from: a script of the subset that another extends.

const BASE_STEPS := 4

var friend: Node3D = null


## Each build's own: sample_body.gd's in Godot, the host's in C++.
@abstract func whose() -> int


func stride() -> int:
	return 1


func climb(k: int) -> int:
	return stride() * k * BASE_STEPS


func deeper(k: int) -> int:
	return climb(k) + 1


## Overridden by nobody and called by nobody: in the C++ all the same.
func unused() -> void:
	pass
