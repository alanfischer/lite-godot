extends PmoveCharacter3D
## Someone in the world, as a game's shared scripts see and move them: the one host they need. A creature's
## script extends this by its path (extends "res://addons/lite/actor.gd"), and is then the node's own
## script in Godot, and through gdsub (tools/gdsub.py) the C++ of a machine that can't run Godot, where
## src/actor.h is this file's twin: every function and variable here that a script can reach (whose name has no _
## before it) is there by the same name, doing the same.
##
## The script defines tick(), called each physics tick, and from it calls move(). It reads and writes
## the node's own global_position (its feet), velocity and visible, and reads on_floor.
##
## What it looks and sounds like is not for the shared script: that is a script that extends it, for Godot
## alone, which names its animations (_anim_name) and defines what the shared one leaves abstract.

@export_group("Actor")
## The capsule it is given if its scene has no CollisionShape3D.
@export var hull_radius: float = 0.3
@export var hull_height: float = 1.5
## What it is while solid, and what it meets.
@export_flags_3d_physics var body_layer: int = 2
@export_flags_3d_physics var body_mask: int = 3
## What a clear_line() is stopped by.
@export_flags_3d_physics var world_mask: int = 1

## Met by the world and by others, and moved by move().
var solid: bool = true:
	set(on):
		solid = on
		collision_layer = body_layer if on else 0
		collision_mask = body_mask if on else 0
## Nothing pulls it down.
var weightless: bool = false

var animation_player: AnimationPlayer = null

## How fast everyone who isn't weightless falls: the project's gravity, unless the game says otherwise.
static var gravity: float = ProjectSettings.get_setting("physics/3d/default_gravity")

var _others: Array[Node] = []


func _ready() -> void:
	add_to_group(&"actors")
	var players := find_children("*", "AnimationPlayer", true, false)
	if not players.is_empty():
		animation_player = players[0]
	_make_hull()
	solid = solid
	config = _movement()
	read_input = false
	super()


func _physics_process(delta: float) -> void:
	tick(delta)


## The script's.
func tick(_dt: float) -> void:
	pass


# How it moves.

## On for dt at the velocity asked for: across the ground pmove walks it that way at that speed, so
## stepping, sliding and falling are pmove's; a whole velocity (a leap, a dive) lands as it is.
func move(dt: float) -> void:
	if not solid:
		return
	config.gravity = 0.0 if weightless else gravity
	var wish := flat(velocity)
	var speed := wish.length()
	if speed < 0.01:
		move_input = Vector2.ZERO
	else:
		config.max_speed = speed
		var local := Basis(Vector3.UP, rotation.y).inverse() * (wish / speed)
		move_input = Vector2(local.x, local.z)
	super._physics_process(dt)


## Its last move was stopped by a wall.
func on_wall() -> bool:
	return is_on_wall()


## How many its last move met, the world among them, and number i.
func touched() -> int:
	return get_slide_collision_count()


func touched_at(i: int) -> Node3D:
	return get_slide_collision(i).get_collider() as Node3D


## Turns to face along way, closing rate times what is left of the turn each second.
func turn_toward(way: Vector3, rate: float, dt: float) -> void:
	if flat(way).length() >= 0.01:
		rotation.y = lerp_angle(rotation.y, atan2(way.x, way.z), rate * dt)


## The way it faces, a metre long. Models face their +Z.
func facing() -> Vector3:
	return flat(global_basis.z).normalized()


# Who else there is.

## Whether someone is still there, and alive. Ask it of whoever a script has kept since the last
## tick before asking anything else of them: they may be gone.
func here(who) -> bool:
	return is_instance_valid(who) and who.get("is_dead") != true


func player() -> Node3D:
	return get_tree().get_first_node_in_group(&"player")


func place_of(who: Node3D) -> Vector3:
	return who.global_position


## How many actors there are, and number i, which holds till others() is asked again.
func others() -> int:
	_others = get_tree().get_nodes_in_group(&"actors")
	return _others.size()


func other(i: int) -> Node3D:
	return _others[i] as Node3D


## Their own kind(), -1 for what has none.
func kind_of(who: Node3D) -> int:
	return who.kind() if who and who.has_method(&"kind") else -1


## Whether whoever touches them now is hurt: their own attacking().
func attacks(who: Node3D) -> bool:
	return who != null and who.has_method(&"attacking") and who.attacking()


func hurt(who: Node3D, amount: float) -> void:
	if who.has_method(&"take_damage"):
		who.take_damage(amount, self)


## Nothing of the world between two places; whoever stands there doesn't count.
func clear_line(from: Vector3, to: Vector3) -> bool:
	var query := PhysicsRayQueryParameters3D.create(from, to, world_mask, [get_rid()])
	return get_world_3d().direct_space_state.intersect_ray(query).is_empty()


# How it looks.

## Loops an animation, by the script's own number for it.
func animate(anim: int) -> void:
	play_animation(_anim_name(anim))


## Plays one from its start, once.
func animate_once(anim: int) -> void:
	var anim_name := _anim_name(anim)
	if animation_player == null:
		return
	animation_player.stop()
	if animation_player.has_animation(anim_name):
		_set_loop(anim_name, false)
		animation_player.play(anim_name)


## The animation played once has ended.
func animation_over() -> bool:
	return animation_player != null and not animation_player.is_playing()


## Seconds into the animation.
func animation_time() -> float:
	return animation_player.current_animation_position if animation_player and animation_player.is_playing() else 0.0


## Gone from the world for good.
func leave() -> void:
	queue_free()


# Sums a script can't do for itself, or that a small machine has a quicker way to do.

## v across the ground alone.
func flat(v: Vector3) -> Vector3:
	return Vector3(v.x, 0.0, v.z)


func random(from: float, to: float) -> float:
	return randf_range(from, to)


# Godot's side alone.

## What its model calls the script's animation anim.
func _anim_name(_anim: int) -> String:
	return ""


func play_animation(anim_name: String, loop: bool = true) -> void:
	if animation_player == null or not animation_player.has_animation(anim_name):
		return
	_set_loop(anim_name, loop)
	if animation_player.current_animation != anim_name:
		animation_player.play(anim_name, 0.3)


## Only as it changes: setting it, even to what it was, has every player of the model make its tracks anew.
func _set_loop(anim_name: String, loop: bool) -> void:
	var mode := Animation.LOOP_LINEAR if loop else Animation.LOOP_NONE
	var anim := animation_player.get_animation(anim_name)
	if anim.loop_mode != mode:
		anim.loop_mode = mode


func _make_hull() -> void:
	if has_node(^"CollisionShape3D"):
		return
	var collision := CollisionShape3D.new()
	var capsule := CapsuleShape3D.new()
	capsule.radius = hull_radius
	capsule.height = hull_height
	collision.shape = capsule
	collision.position.y = hull_height / 2.0
	add_child(collision)


## pmove resizes the hull to stand_height, so it has to match the capsule. Nobody here crouches,
## so the crouched one is the same.
func _movement() -> MovementConfig:
	var cfg := MovementConfig.new()
	for child in get_children():
		if child is CollisionShape3D:
			if child.shape is CapsuleShape3D:
				cfg.stand_height = child.shape.height
			break
	cfg.crouch_height = cfg.stand_height
	return cfg
