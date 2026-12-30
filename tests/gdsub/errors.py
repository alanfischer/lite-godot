#!/usr/bin/env python3
"""gdsub.py on scripts outside its subset: each must fail, naming the line and what is wrong.
../run.sh runs it."""
import os
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
GDSUB = os.path.join(HERE, "..", "..", "tools", "gdsub.py")

HOST = '''extends RefCounted
var asked = 2
func say(who: int, line: int) -> void:
	pass
func near(metres: float) -> bool:
	return false
'''

# (the script after its extends line, the line that is wrong, what the error must say)
CASES = [
    ("func run() -> void:\n\tvar v := Vector3.ONE\n", 3, "Vector3.ONE is not in the subset"),
    ("func run() -> void:\n\tvar v := Vector3(1, 0.0, 0.0)\n", 3, "three floats"),
    ("func run(v: Vector3) -> void:\n\tvar h := v.w\n", 3, "a Vector3's w is not in the subset"),
    ("func run(v: Vector3) -> void:\n\tv.y = 1.0\n", 3, ""),
    ("func run(v: Vector3) -> void:\n\tvar w := v * 2\n", 3, "write the int as a float"),
    ("func run(v: Vector3) -> void:\n\tvar w := v * v\n", 3, "no * for Vector3 and Vector3"),
    ("func run(v: Vector3) -> void:\n\tvar w := v.cross(v)\n", 3, "cross() is not in the subset"),
    ("func run(v: Vector3) -> void:\n\tvar d := v.distance_to(1.0)\n", 3, "takes a Vector3, not float"),
    ("func run(v: Vector3) -> void:\n\tif v == v:\n\t\tpass\n", 3, "can't compare Vector3"),
    ("func run() -> void:\n\tvar q := Basis.IDENTITY\n", 3, "Basis isn't declared"),
    ("func run(x) -> void:\n\tpass\n", 2, "give x a type"),
    ("func run() -> void:\n\tvar a := [1, 2]\n", 3, "'[' is not in the subset"),
    ("func run() -> void:\n\tawait say(1, 2)\n", 3, "'await' is not in the subset"),
    ("const A := 1.5\nconst B := A * A\n", 3, "a float * a float is not in the subset yet"),
    ("enum A { X, Y }\nenum B { Y, Z }\n", 3, "would be the same name in C++"),
    ("func run() -> void:\n\tshout(1)\n", 3, "shout() isn't a function of the script or its host"),
    ('func run() -> void:\n\tsay(1, "two")\n', 3, "strings are not in the subset"),
    ("signal hit\n", 2, "'signal' is not in the subset"),
    ("func run() -> void:\n\tsay(1, true)\n", 3, "say()'s line is int, not bool"),
    ("func run() -> void:\n\tif near(2):\n\t\tpass\n", 3, "near()'s metres is float, not int"),
    ("func run(x: int) -> void:\n\tmatch x:\n\t\tvar y:\n\t\t\tpass\n", 4, "binding patterns are not in the subset"),
    ("func run() -> void:\n\tvar d := {}\n", 3, "'{' is not in the subset"),
    ("func run() -> void:\n\tvar x: int = 1\n\tx = 1.5\n", 4, "x is int, not float"),
    ("func f() -> int:\n\treturn true\n", 3, "return a int, not a bool"),
    ("var hp := 10:\n\tset(v):\n\t\thp = v\n", 2, "setters and getters"),
    ("func run() -> void:\n\tif 1:\n\t\tpass\n", 3, "a condition must be a bool"),
    ("func run() -> void:\n\tvar who := null\n", 3, "give who a type"),
    ("func run(who: Node3D) -> void:\n\tif who < null:\n\t\tpass\n", 3, "can't compare Node3D with null"),
    ("func run(who: Node3D) -> void:\n\tvar at := who.position\n", 3, "only an enum's values"),
    ("func run(who: Node3D) -> void:\n\tsay(who, 1)\n", 3, "say()'s who is int, not Node3D"),
    ("func run() -> void:\n\tsuper.run()\n", 3, "no script this one extends has a run() to call"),
    ("func run() -> void:\n\tasked = 1\n", 3, "asked needs its type written out"),
    ("func run() -> void:\n\tfor x in [1, 2]:\n\t\tpass\n", 3, "for goes over a range() only"),
]


# (the base script, the script on it, the script and line that are wrong, what the error must say)
CHAINS = [
    ("var hp := 1\n", "var hp := 2\n", "script.gd:2:", "base.gd has a hp already"),
    ("enum A { X }\n", "enum B { X }\n", "script.gd:2:", "would be the same name in C++"),
    ("func f(x: int) -> void:\n\tpass\n", "func f(x: float) -> void:\n\tpass\n", "script.gd:2:", "f overrides base.gd's"),
    ("@abstract func f() -> void\n", "func f() -> void:\n\tsuper.f()\n", "script.gd:3:", "no script this one extends has a f()"),
    ("func f() -> void:\n\tvar a := []\n", "func g() -> void:\n\tpass\n", "base.gd:3:", "'[' is not in the subset"),
    ("@abstract func say(who: int, line: int) -> void\n", "func g() -> void:\n\tpass\n", "base.gd:2:", "the host has a say() already"),
]

FORWARD = {
    "own.gd": """@abstract
extends RefCounted
var left := 1.5
func think(dt: float) -> void:
	left -= dt
	if left <= 0.0:
		ring(2)
@abstract func ring(times: int) -> void
@abstract func unasked() -> void
""",
    "game/host.gd": """extends "../own.gd"
enum Way { UP, DOWN = 4 }
enum Other { LEFT }
var way: Way = Way.UP
var open: bool = true
var much: float = randf()
var label := "none"
func near(metres := 2.0) -> bool:
	call_deferred.bind(func(): shut(); shut()).call()
	return label.is_empty()
func shut(way := Way.UP, _by: Host.Kind = null) -> void:
	pass
""",
    "on_host.gd": """extends "game/host.gd"
func work() -> void:
	if open and not near(1.0):
		way = Way.DOWN
""",
    "unsaid.gd": """extends "game/host.gd"
func work() -> void:
	much = 1.0
""",
}
# (the script, [(what the C++ has, or hasn't)])
FORWARDED = [
    ("own.gd", [("void ring(int32_t times) { body->ring(times); }", True), ("unasked", False),
                ("using rules = Own<host<Body>>;", True)]),
    ("on_host.gd", [("Way way = Way::UP;", True), ("bool open = true;", True), ("DOWN = 4", True), ("Other", False), ("much", False),
                    ("bool near(real metres) { return body->near(metres); }", True), ("shut", False), ("ring", False)]),
]


def main():
    failed = 0
    with tempfile.TemporaryDirectory() as d:
        with open(os.path.join(d, "host.gd"), "w") as f:
            f.write(HOST)
        for body, line, want in CASES:
            script = os.path.join(d, "script.gd")
            with open(script, "w") as f:
                f.write('extends "host.gd"\n' + body)
            r = subprocess.run([sys.executable, GDSUB, script, os.path.join(d, "out.h"), "--namespace", "t"],
                               capture_output=True, text=True)
            where = f"script.gd:{line}:"
            if r.returncode == 0 or want not in r.stderr or where not in r.stderr:
                failed += 1
                print(f"FAIL: {body!r}\n  wanted {where} ... {want}\n  got: {r.stderr.strip() or 'no error'}")
        for base, body, where, want in CHAINS:
            for name, on, text in (("base.gd", "host.gd", base), ("script.gd", "base.gd", body)):
                with open(os.path.join(d, name), "w") as f:
                    f.write(f'extends "{on}"\n' + text)
            r = subprocess.run([sys.executable, GDSUB, os.path.join(d, "script.gd"), os.path.join(d, "out.h"), "--namespace", "t"],
                               capture_output=True, text=True)
            if r.returncode == 0 or want not in r.stderr or where not in r.stderr:
                failed += 1
                print(f"FAIL: {body!r} on {base!r}\n  wanted {where} ... {want}\n  got: {r.stderr.strip() or 'no error'}")
        with open(os.path.join(d, "plain.gd"), "w") as f:
            f.write("func run() -> void:\n\tpass\n")
        r = subprocess.run([sys.executable, GDSUB, os.path.join(d, "plain.gd"), os.path.join(d, "out.h"),
                            "--namespace", "t"], capture_output=True, text=True)
        if r.returncode == 0 or "or a host script by its path" not in r.stderr:
            failed += 1
            print(f"FAIL: a script with no host\n  got: {r.stderr.strip() or 'no error'}")
        with open(os.path.join(d, "plain.gd"), "w") as f:  # constants alone need none
            f.write("enum A { X }\nconst SPEED := 1.5\n")
        r = subprocess.run([sys.executable, GDSUB, os.path.join(d, "plain.gd"), os.path.join(d, "out.h"),
                            "--namespace", "t"], capture_output=True, text=True)
        if r.returncode != 0 or "SPEED = Host::lit(1.5)" not in open(os.path.join(d, "out.h")).read():
            failed += 1
            print(f"FAIL: a script of constants alone\n  got: {r.stderr.strip() or 'no constant'}")
        # --forward: a script that is its own host, and one whose host, in another folder, is on scripts of its own.
        os.mkdir(os.path.join(d, "game"))
        for name, text in FORWARD.items():
            with open(os.path.join(d, name), "w") as f:
                f.write(text)
        for name, want in FORWARDED:
            r = subprocess.run([sys.executable, GDSUB, os.path.join(d, name), os.path.join(d, "out.h"),
                                "--namespace", "t", "--forward"], capture_output=True, text=True)
            out = open(os.path.join(d, "out.h")).read()
            for line, there in want:
                if r.returncode != 0 or (line in out) != there:
                    failed += 1
                    print(f"FAIL: --forward of {name}\n  {'no' if there else 'has'} {line!r}\n  got: {r.stderr.strip() or 'no error'}")
        r = subprocess.run([sys.executable, GDSUB, os.path.join(d, "unsaid.gd"), os.path.join(d, "out.h"),
                            "--namespace", "t", "--forward"], capture_output=True, text=True)
        if r.returncode == 0 or "say what much starts as" not in r.stderr:
            failed += 1
            print(f"FAIL: --forward of a host's variable that starts as who knows what\n  got: {r.stderr.strip() or 'no error'}")
    if failed:
        sys.exit(f"gdsub errors: {failed} of {len(CASES) + len(CHAINS) + 1} wrong")
    print(f"gdsub errors: {len(CASES) + len(CHAINS) + 1} scripts outside the subset, each refused where it steps out")


main()
