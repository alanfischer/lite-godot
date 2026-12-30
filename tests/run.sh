#!/usr/bin/env bash
# lite-godot's own tests: ./tests/run.sh
#
#   - gdsub.py: gdsub/sample.gd, every construct of its subset, prints the same in C++ as in Godot
#     (GODOT=path, or godot on the path; without one, it only has to compile and run), and
#     gdsub/errors.py, scripts outside the subset, are each refused;
#   - a map's entities, packed by convert.py (entities.py; needs numpy and Pillow, as the converter
#     does), read back by a game (entities.cpp);
#   - its triggers, found by the tree the converter makes of them (triggers.py) and as they are moved (triggers.cpp);
#   - a panorama of the sky, made by the converter (sky.py), and which of it each pixel shows (sky.cpp);
#   - the engine and the PC tools compile with nothing of a game's but a player_config.h. They walk
#     with hop-godot and pmove-godot: beside this checkout, as in a game's extern/, or where
#     HOP_GODOT, HOP (hop itself, by default the one in hop-godot) and PMOVE_GODOT say.
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
root="$(cd "$here/.." && pwd)"
hop_godot="${HOP_GODOT:-$root/../hop-godot}"
hop="${HOP:-$hop_godot/extern/hop}"
pmove="${PMOVE_GODOT:-$root/../pmove-godot}"
out="$(mktemp -d)"
trap 'rm -rf "$out"' EXIT
cxx="${CXX:-g++}"
export PYTHONDONTWRITEBYTECODE=1
fails=0
fail() {
    echo "FAIL: $1"
    fails=$((fails + 1))
}

for d in "$hop_godot/src" "$hop/include" "$pmove/src"; do
    [ -d "$d" ] || { echo "missing: $d (set HOP_GODOT, HOP and PMOVE_GODOT)"; exit 1; }
done
python3 "$root/tools/gen_tables.py" "$out/tables.h"
printf '#pragma once\n#include <pmove.h>\ninline constexpr pmove::config player_config() { return {}; }\n' > "$out/player_config.h"
for f in "$root"/src/*.h; do echo "#include \"$(basename "$f")\""; done > "$out/headers.cpp"
jobs=()
# As the GBA has it, and as a machine with room for more (render.h, ground.cpp).
for as in "" "-DRENDER_DEPTH -DRENDER_WIDE -DRENDER_LIGHT -DGROUND_SMOOTH"; do
    for f in "$root"/src/*.cpp "$root"/pc/walk_hash.cpp "$out/headers.cpp"; do
        # shellcheck disable=SC2086
        "$cxx" -std=c++20 -DHOPBSP_UP=1 -DPMOVE_UP=1 $as -fsyntax-only -Wall -Wextra -Wno-unused-parameter \
            -I"$root/src" -I"$out" -I"$hop/include" -I"$hop_godot/src" -I"$pmove/src" "$f" &
        jobs+=($!)
    done
done
"$cxx" -std=c++17 -fsyntax-only -Wall -Wextra -I"$root/src" -I"$out" "$root/pc/main.cpp" &
jobs+=($!)
"$cxx" -std=c++17 -DHOPBSP_UP=1 -DPMOVE_UP=1 -fsyntax-only -Wall -Wextra -I"$root/src" -I"$hop/include" -I"$hop_godot/src" \
    "$root/tools/grow_ground.cpp" &
jobs+=($!)
alone=1
for job in "${jobs[@]}"; do
    wait "$job" || alone=0
done
if [ "$alone" = 1 ]; then echo "engine: compiles without a game"; else fail "the engine doesn't compile without a game"; fi

python3 "$here/entities.py" "$out/entities.bin"
"$cxx" -std=c++17 -O1 -Wall -Wextra -Werror -pedantic -I"$root/src" "$here/entities.cpp" -o "$out/entities"
"$out/entities" "$out/entities.bin" || fail "entities.cpp"
python3 "$here/triggers.py" "$out/triggers.bin"
"$cxx" -std=c++17 -O1 -Wall -Wextra -Werror -pedantic -I"$root/src" "$here/triggers.cpp" -o "$out/triggers"
"$out/triggers" "$out/triggers.bin" || fail "triggers.cpp"
python3 "$here/sky.py" "$out/sky.bin" || fail "sky.py"
for as in "" "-DRENDER_DEPTH -DRENDER_WIDE -DRENDER_LIGHT -DGROUND_SMOOTH"; do
    # shellcheck disable=SC2086
    "$cxx" -std=c++20 -O1 -Wall -Wextra -Wno-unused-parameter $as -I"$root/src" -I"$out" "$here/sky.cpp" "$root/src/render.cpp" "$root/src/ground.cpp" \
        -o "$out/sky"
    "$out/sky" "$out/sky.bin" || fail "sky.cpp $as"
done
python3 "$here/gdsub/errors.py" || fail "gdsub/errors.py"
python3 "$root/tools/gdsub.py" "$here/gdsub/sample.gd" "$out/sample_gen.h" --namespace sample
"$cxx" -std=c++17 -O1 -Wall -Wextra -Werror -pedantic -I"$out" "$here/gdsub/sample.cpp" -o "$out/sample"
"$out/sample" > "$out/sample.cpp.txt"
godot="${GODOT:-$(command -v godot || command -v godot4 || true)}"
if [ -n "$godot" ]; then
    # Outside any project, so nothing but the scripts named loads.
    mkdir -p "$out/empty"
    (cd "$out/empty" && "$godot" --headless --script "$here/gdsub/run_sample.gd" -- "$here/gdsub/sample_body.gd" 2>&1 |
        grep -v '^Godot Engine\|^$' || true) > "$out/sample.gd.txt"
    if cmp -s "$out/sample.cpp.txt" "$out/sample.gd.txt"; then
        echo "gdsub: the sample says the same in C++ and in Godot"
    else
        fail "gdsub/sample.gd (C++ against GDScript)"
        diff "$out/sample.gd.txt" "$out/sample.cpp.txt" | head -n 8 || true
    fi
else
    echo "gdsub: the sample runs in C++ (no Godot to compare: GODOT=path)"
fi

if [ "$fails" -gt 0 ]; then
    echo "lite-godot: $fails failed"
    exit 1
fi
