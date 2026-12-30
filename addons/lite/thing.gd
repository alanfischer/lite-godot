extends RigidBody3D
## Something lying, thrown or in flight, as a game's shared scripts see it: a weapon to pick up, a shot. The host for
## those, as actor.gd is for whoever moves by themselves: a shared script extends it by its path, and is the node's own
## script in Godot, and through gdsub the C++ over src/thing.h, this file's twin.
##
## The script defines tick(), called each physics tick. How the thing falls or flies is physics's, and what starts and
## stops it the script leaves abstract for each build to bring. Others are the actors: whoever has actor.gd.

var _others: Array[Node] = []


func _physics_process(delta: float) -> void:
	tick(delta)


## The script's.
func tick(_dt: float) -> void:
	pass


## Where it is.
func place() -> Vector3:
	return global_position


# Who there is.

## Whether someone is still there, and alive (actor.gd's).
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


## Whether something can hit them: there, alive and solid. One in hiding isn't.
func in_open(who: Node3D) -> bool:
	return here(who) and who.get("solid") != false


## by, whoever it is the doing of, may be gone by now.
func hurt(who: Node3D, amount: float, by) -> void:
	if who.has_method(&"take_damage"):
		who.take_damage(amount, by if is_instance_valid(by) else null)
