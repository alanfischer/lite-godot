#!/usr/bin/env python3
"""Convert a GoldSrc map (BSP v30 + WAD3) into the blob the GBA renderer reads in place from ROM.

    convert.py map.bsp textures.wad -o map.bin

More than one WAD may follow the map: a texture comes from the first that has it.

What goes in, and how it changes on the way:

  geometry   planes, nodes, leaves and vertices as the BSP has them (the tree is what the
             renderer walks). Faces on the same node with the same texture and facing are merged
             where they share an edge and stay convex: GoldSrc cuts them small for its lightmaps.
             Each face's surfedges become a plain vertex-index list. Positions become Q16.16 map
             units, normals Q30.
  textures   resampled from the full-size WAD image to at most 64 texels a side (box filter),
             mapped onto one global 256-colour palette shared by every texture, and tiled up
             to exactly 64 x 64 (the GBA's texel fetch assumes it).
  light      one level per face, 0..31: the average of its lightmap (style 0, and with --style those
             the map's scripts turn on, a sun they dim for one), area-weighted over
             merged faces. Faces whose texture name starts with '~' (stained glass) are full
             bright. Unlit faces get a dim floor.
  colormap   32 rows of 256 bytes: row l maps a palette colour to its nearest colour at light l.
  lightmaps  with --lightmaps (the fx-CG50's maps): each face's lightmap too, for light that varies
             across it. A merged face's is its parts' on one grid (they share a texinfo, so
             their luxels line up), gaps filled from their neighbours. A luxel is a byte, its
             light level (the curve below, not rounded) times 8; with --lightmaps 2, the mean of
             each 2 x 2 luxels, a quarter of the bytes. Per face: where its bytes start, its
             luxels across and down, and its grid in the face's own texel coordinates (u0, v0:
             where luxel 0 is; su, sv: luxels a texel, all Q16). No lightmap (w 0) on full
             bright faces and faces the BSP has none for: they keep their one level.
  fog        with --fog START END: fog in the sky's colour, from none at START map units ahead
             to all fog at END, where the renderer's far plane cuts the view. 16 more
             colormaps, each the 32 rows seen through more fog (in ROM: 128 KB), and the
             palette is fitted to fogged texels as well.
  visibility the PVS, decompressed to one bit row per leaf, so the GBA never runs the RLE.
  sky        faces textured "sky" are drawn in one flat colour, full bright: the average of the
             map's skybox (worldspawn's skyname, from --sky), or a grey-blue without one. Their
             texture becomes that colour, and they are flagged so the GBA always draws them with
             its cheap affine spans, which are exact on a flat texture.
  panorama   with --panorama: a picture of the sky all the way round (tools/sky.py), drawn in place
             of that one colour: the map's skybox, or without one, clouds on a blue that goes from the
             sky's colour at the horizon to --sky-top overhead. Some of the palette is kept for it.
             --sky-drift turns it slowly, so its clouds drift.
  ground     with --ground: a terrain mesh (tools/ground.py), drawn by its own column
             renderer into what the BSP leaves undrawn. Its colours join the palette; index 0
             is then kept for "undrawn" (nothing else maps to it), the sky's faces are dropped
             (the ground's pass paints the sky), and the cameras stand on its land.
  cameras    a fixed set of sample viewpoints for the benchmark: the player start, then
             eye-height spots: random ones on floors in empty leaves, or with --waypoints,
             the game's baked bot waypoints (places a player can reach: an open map's random
             floors are mostly mountain tops). Each has a random yaw. Seeded, so the same map
             always gives the same samples.
  brushes    the pieces of the map that are entities (doors, banners, ladders): each keeps its faces, on
             its own vertices, and its own part of the tree, so that the renderer can draw it wherever
             it has moved to. Left out are the faces nobody sees: those of triggers and ladders, those
             in a tool's texture, and an entity's with a rendermode and no renderamt. A "{" texture is
             see-through where it is palette colour 255: those texels are index 0.
  blends     for each way a rendermode mixes a brush with what is behind it, a 256 x 256 table: the
             colour of row its colour, column the one behind.
  triggers   the entities called "trigger_" that are a piece of the map, in a tree by where they are, for a
             game to find those someone is in without going through them all (map::trigger_node).
  entities   all of the map's, each with all its keys, for the game to read (map::entities): where it
             stands (its origin, Q16 map units), its yaw (1024 to a turn) and its BSP model worked
             out, and the keys as they are written. Maps repeat themselves (a TFC map's goals and
             doors each have some 40 keys, nearly all "0"), so each string is kept once.

The layout is described by `HEADER` below and mirrored by src/map.h. Every array starts on a
4-byte boundary. Little-endian throughout, as the ARM7 is.
"""

import argparse
import math
import random
import struct
import sys

import numpy as np
from PIL import Image

import ground as ground_mod
import sky as sky_mod
from axes import ANGLES, q16, turned, turned_box, turned_yaw

LUMPS = ["entities", "planes", "textures", "vertexes", "visibility", "nodes", "texinfo",
         "faces", "lighting", "clipnodes", "leafs", "marksurfaces", "edges", "surfedges",
         "models"]
SPECS = {
    "planes": ("<3ffi", 20), "vertexes": ("<3f", 12), "edges": ("<2H", 4),
    "surfedges": ("<i", 4), "texinfo": ("<4f4fIi", 40), "faces": ("<HHiHH4Bi", 20),
    "nodes": ("<i8h2H", 24), "leafs": ("<ii6h2H4B", 28), "models": ("<9f7i", 64),
    "marksurfaces": ("<H", 2),
}
CONTENTS_EMPTY, CONTENTS_SOLID = -1, -2

MAX_TEX = 64          # texels a side on the GBA
LIGHT_LEVELS = 32
EYE_HEIGHT = 64       # map units above the floor (GoldSrc: 36 to the origin + 28 view offset)
NUM_CAMERAS = 64

MAGIC = 0x31424157    # 'WAB1'
# The blob's byte order: "<" for the GBA and the PC, ">" (--big-endian) for the fx-CG50's SH4, which
# runs add-ins big-endian. The renderer reads the blob in place, so it must be in the CPU's order.
OUT = "<"
VERSION = 15
ENTITY = "3i2h2I2H"  # map.h: entity
BRUSH = "14h"         # map.h: brush
MAX_BLENDS = 15       # map.h: face_blend_shift, four bits
MAX_MODEL_DEPTH = 64  # render.cpp: model_depth
# Textures of the map tools' own, and classes, that are never drawn on a brush entity.
TOOL_TEXTURES = {"aaatrigger", "clip", "null", "origin", "hint", "skip", "bevel", "translucent"}
UNSEEN_CLASSES = ("trigger_", "func_ladder")
FOG_LEVELS = 16       # colormap blocks from a little fog to all fog
FOG_BINS = 64         # steps of 1/z between the fog's far and near ends
FOG_BIN_BITS = 12     # the renderer's fog value is bin * 2^12


class Bsp:
    def __init__(self, path):
        self.raw = open(path, "rb").read()
        version = struct.unpack_from("<i", self.raw, 0)[0]
        if version != 30:
            sys.exit(f"{path}: BSP version {version}, want 30")
        self.dir = [struct.unpack_from("<ii", self.raw, 4 + i * 8) for i in range(len(LUMPS))]

    def blob(self, name):
        off, size = self.dir[LUMPS.index(name)]
        return self.raw[off:off + size]

    def rows(self, name):
        fmt, size = SPECS[name]
        data = self.blob(name)
        rows = [struct.unpack_from(fmt, data, i) for i in range(0, len(data), size)]
        return [r[0] for r in rows] if len(rows) and len(rows[0]) == 1 else rows

    def entities(self):
        text = self.blob("entities").decode("latin1")
        ents, cur = [], None
        for line in text.splitlines():
            line = line.strip()
            if line == "{":
                cur = {}
            elif line == "}":
                ents.append(cur)
            elif line.startswith('"') and cur is not None:
                parts = line.split('"')
                cur[parts[1]] = parts[3]
        return ents


def read_wad(path):
    """name (lower case) -> (w, h, RGB uint8 array h x w x 3) for every miptex in a WAD3."""
    d = open(path, "rb").read()
    magic, count, diroff = struct.unpack_from("<4sii", d, 0)
    if magic != b"WAD3":
        sys.exit(f"{path}: not a WAD3")
    out = {}
    for i in range(count):
        pos, _, _, typ, comp, _, name = struct.unpack_from("<iiibbh16s", d, diroff + i * 32)
        if typ != 0x43 or comp:
            continue
        out[name.split(b"\0")[0].decode().lower()] = parse_miptex(d, pos)
    return out


def parse_miptex(d, pos):
    _, w, h, o0, _, _, o3 = struct.unpack_from("<16sII4I", d, pos)
    idx = np.frombuffer(d, np.uint8, w * h, pos + o0).reshape(h, w)
    pal_at = pos + o3 + (w // 8) * (h // 8)
    ncol = struct.unpack_from("<H", d, pal_at)[0]
    pal = np.frombuffer(d, np.uint8, ncol * 3, pal_at + 2).reshape(ncol, 3)
    return w, h, pal[idx], idx == 255


def downsample(rgb, w, h):
    # A side that isn't a power of two (Wizard Wars has 48, 80, 96 and 160) goes to the nearest
    # one first: the GBA wraps texels with a mask. The face's texture axes scale with it.
    pw, ph = (1 << max(0, round(math.log2(n))) for n in (w, h))
    k = max(1, max(pw, ph) // MAX_TEX)   # one factor for both axes keeps the texel square
    tw, th = max(1, pw // k), max(1, ph // k)
    img = Image.fromarray(rgb, "RGB")
    if (tw, th) != (w, h):
        img = img.resize((tw, th), Image.BOX)
    return tw, th, np.asarray(img, np.uint8)


def downsample_masked(rgb, clear, w, h):
    """downsample() for a "{" texture: a texel is the mean of what can be seen in it, and see-through
    if that is under half of it. With the size and the texels, which are see-through."""
    seen = np.where(clear, 0, 255).astype(np.uint8)
    solid = rgb[~clear].mean(axis=0).round().astype(np.uint8) if not clear.all() else np.zeros(3, np.uint8)
    tw, th, part = downsample(np.repeat(seen[:, :, None], 3, 2), w, h)
    _, _, lit = downsample(np.where(clear[:, :, None], 0, rgb).astype(np.uint8), w, h)
    cover = np.maximum(part.astype(np.float32), 1) / 255
    out = (lit / cover).round().clip(0, 255).astype(np.uint8)
    gone = part[:, :, 0] < 128
    out[gone] = solid  # so that the palette isn't fitted to what nobody sees
    return tw, th, out, gone


# Light curve: lightmap average (0..255) to level 0..31. GoldSrc maps are lit dim and drawn
# with a gamma lift, so the curve lifts the low end and saturates a little above mid grey.
def light_level(avg):
    x = min(1.0, avg / 160.0)
    return max(4, min(LIGHT_LEVELS - 1, round((LIGHT_LEVELS - 1) * x ** 0.55)))


def luxel_levels(rgb):
    """Light levels of luxels (... x 3 RGB) as light_level() has them, unrounded, times 8: a byte each."""
    x = np.minimum(1.0, rgb.astype(np.float32).mean(axis=-1) / 160.0)
    level = np.clip((LIGHT_LEVELS - 1) * x ** 0.55, 4, LIGHT_LEVELS - 1)
    return np.round(level * 8).astype(np.uint8)


def light_style(text):
    """--style's 42=f: a lightstyle, and how bright it is as GoldSrc has it, a to z with m 1."""
    style, _, letter = text.partition("=")
    if not style.isdigit() or len(letter) != 1 or not "a" <= letter <= "z":
        raise argparse.ArgumentTypeError("wants STYLE=LETTER, a (dark) to z, m as compiled")
    return int(style), (ord(letter) - ord("a")) / 12


def luxel_span(along):
    """A face's first luxel along one axis of its texture, and how many: 16 texels each. along: its corners there. One
    that is on a luxel's edge but for the rounding is on it, as it was for the map's compiler: a luxel more or
    less, and the whole lightmap is read askew."""
    first = math.floor(min(along) / 16 + 1e-4)
    return first, math.ceil(max(along) / 16 - 1e-4) - first + 1


def lit_luxels(lighting, lofs, w, h, styles, on):
    """A face's luxels, h x w x 3: its first lightmap, and as much of each of the others as on has
    their styles. styles: the face's four, 255 for none."""
    size = w * h * 3
    parts = [(on.get(style, 0.0 if k else 1.0), k) for k, style in enumerate(styles) if style != 255]
    out = sum(np.frombuffer(lighting, np.uint8, size, lofs + k * size) * np.float64(much) for much, k in parts if much)
    return np.minimum(out, 255.0).reshape(h, w, 3) if np.ndim(out) else np.zeros((h, w, 3))


def face_lightmap(members, rects, step):
    """A merged face's lightmap: its parts' luxels on one grid (they share a texinfo), the gaps
    filled from their neighbours. (smin, tmin): the grid's luxel 0 in luxels; then the bytes,
    h x w. With step 2, the mean of each 2 x 2 luxels."""
    parts = [rects[fi] for fi in members]
    s0, t0 = min(r[0] for r in parts), min(r[1] for r in parts)
    w = max(r[0] + r[2] for r in parts) - s0
    h = max(r[1] + r[3] for r in parts) - t0
    grid = np.zeros((h, w), np.float32)
    have = np.zeros((h, w), bool)
    for (rs, rt, rw, rh, rgb) in parts:
        grid[rt - t0:rt - t0 + rh, rs - s0:rs - s0 + rw] = luxel_levels(rgb)
        have[rt - t0:rt - t0 + rh, rs - s0:rs - s0 + rw] = True
    while not have.all():  # each gap takes the mean of its filled neighbours, a ring at a time
        total = np.zeros_like(grid)
        count = np.zeros_like(grid)
        for dy, dx in ((-1, 0), (1, 0), (0, -1), (0, 1)):
            src = np.roll(np.roll(np.where(have, grid, 0), dy, 0), dx, 1)
            ok = np.roll(np.roll(have, dy, 0), dx, 1)
            if dy == -1: ok[-1, :] = False
            if dy == 1: ok[0, :] = False
            if dx == -1: ok[:, -1] = False
            if dx == 1: ok[:, 0] = False
            total += np.where(ok, src, 0)
            count += ok
        fill = ~have & (count > 0)
        grid[fill] = total[fill] / count[fill]
        have |= fill
    if step == 2:
        ph, pw = h % 2, w % 2
        g = np.pad(grid, ((0, ph), (0, pw)), mode="edge")
        grid = g.reshape(g.shape[0] // 2, 2, g.shape[1] // 2, 2).mean(axis=(1, 3))
    return s0, t0, np.round(grid).astype(np.uint8)


def light_scale(level):
    """Brightness multiplier of a colormap row. Level 31 is the texture as painted."""
    return level / (LIGHT_LEVELS - 1)


def sky_name(ents):
    return next((e.get("skyname") for e in ents if e.get("classname") == "worldspawn"), None)


def sky_colour(folder, name):
    """The skybox's average colour: its four sides' upper halves and its top. None if there is no
    skybox to read."""
    if folder and name:
        try:
            parts = []
            for side in ("ft", "bk", "lf", "rt", "up"):
                rgb = np.asarray(Image.open(f"{folder}/{name}{side}.tga").convert("RGB"), np.float32)
                parts.append((rgb if side == "up" else rgb[: rgb.shape[0] // 2]).reshape(-1, 3))
            return tuple(int(round(c)) for c in np.concatenate(parts).mean(axis=0))
        except OSError:
            print(f"warning: no skybox {name} in {folder}", file=sys.stderr)
    return None


def fit_colours(sample, count, **how):
    """count colours for a sample (N x 3) of them; how: PIL's quantize's, a median cut by default."""
    side = int(math.ceil(math.sqrt(len(sample))))
    pad = np.zeros((side * side - len(sample), 3), np.uint8)
    img = Image.fromarray(np.concatenate([sample, pad]).reshape(side, side, 3), "RGB")
    how = {"method": Image.Quantize.MEDIANCUT, **how}
    q = img.quantize(colors=count, dither=Image.Dither.NONE, **how)
    fitted = np.array(q.getpalette()[:count * 3], np.uint8).reshape(-1, 3)
    return np.concatenate([fitted, np.zeros((count - len(fitted), 3), np.uint8)])


SKY_COLOURS = 24  # a panorama's share of the palette, from index 1: it is drawn in these alone


def build_palette(images, fog_rgb=None, panorama=None, sky_rgb=None):
    """One 256-colour palette for every texture, at every light level the colormap uses.
    Index 0 is black and 255 is white (kept for the HUD); 254 colours are fitted to the art,
    sampled bright and dark so that the shaded rows of the colormap have colours to land on,
    and, with fog, part way to the fog colour, for the fog's colormaps. With a panorama (its
    picture), SKY_COLOURS of them are fitted to it alone, the first the sky's one colour, exactly."""
    tiles = []
    for rgb in images:
        f = rgb.astype(np.float32)
        for s in (1.0, 0.7, 0.45, 0.25):
            tiles.append((f * s).reshape(-1, 3))
        if fog_rgb is not None:
            for s in (1.0, 0.45):
                for t in (0.35, 0.7):
                    tiles.append((f * s * (1 - t) + np.float32(fog_rgb) * t).reshape(-1, 3))
    sample = np.concatenate(tiles).clip(0, 255).astype(np.uint8)
    if panorama is None:
        fitted = fit_colours(sample, 254)
    else:
        # Not by a median cut: it passes over what is bright and rare, a night's stars.
        own = fit_colours(panorama.reshape(-1, 3), SKY_COLOURS - 1, method=Image.Quantize.MAXCOVERAGE, kmeans=5)
        fitted = np.concatenate([[sky_rgb], own, fit_colours(sample, 254 - SKY_COLOURS)])
    return np.concatenate([[[0, 0, 0]], fitted, [[255, 255, 255]]]).astype(np.uint8)


def nearest(palette, rgb):
    """Index of the nearest palette colour for each row of rgb (N x 3), weighted for the eye."""
    w = np.array([0.30, 0.59, 0.11], np.float32) ** 0.5
    p = palette.astype(np.float32) * w
    c = rgb.astype(np.float32).reshape(-1, 3) * w
    out = np.empty(len(c), np.int32)
    for i in range(0, len(c), 4096):
        d = ((c[i:i + 4096, None, :] - p[None, :, :]) ** 2).sum(-1)
        out[i:i + 4096] = d.argmin(1)
    return out


def to_palette(palette, rgb, reserve0=False):
    h, w, _ = rgb.shape
    pimg = Image.new("P", (1, 1))
    pimg.putpalette(palette.reshape(-1).tolist())
    q = Image.fromarray(rgb, "RGB").quantize(palette=pimg, dither=Image.Dither.FLOYDSTEINBERG)
    idx = np.asarray(q, np.uint8).reshape(h, w).copy()
    if reserve0:  # PIL's dither can still land on index 0: the nearest of the rest instead
        zero = idx == 0
        if zero.any():
            idx[zero] = 1 + nearest(palette[1:], rgb[zero])
    return idx


def panorama_texels(palette, panorama):
    """The panorama in its own colours: dithered into the whole palette, it takes specks of a map's
    strongest ones."""
    own = palette[1:1 + SKY_COLOURS]
    full = np.concatenate([own, np.repeat(own[-1:], 256 - SKY_COLOURS, 0)])
    return 1 + np.minimum(to_palette(full, panorama), SKY_COLOURS - 1)


def colormap(palette):
    rows = []
    for level in range(LIGHT_LEVELS):
        rows.append(nearest(palette, palette.astype(np.float32) * light_scale(level)))
    return np.array(rows, np.uint8)


def render_look(e):
    """How a brush entity's rendermode has it drawn: None, not at all but for a "{" texture; False, as the
    map is; else its blend, ("add", amount) or ("mix", amount, colour or None for its texture's). As
    Wizard Wars' entity_render.gd reads them."""
    def whole(key, other):
        try:
            return int(float(e.get(key) or other))
        except ValueError:
            return other
    mode, amount = whole("rendermode", 0), max(0, min(255, whole("renderamt", 0)))
    if mode == 0:
        return False
    if amount == 0:
        return None
    if mode == 5:
        return "add", amount
    if mode == 1:
        rgb = [int(float(c)) for c in (e.get("rendercolor", "").split() + ["255"] * 3)[:3]]
        return "mix", amount, tuple(max(0, min(255, c)) for c in rgb)
    return False if mode == 4 and amount == 255 else ("mix", amount, None)


def blended(blend, src, dst):
    """Colours src (float32) over dst, as blend (render_look) has it."""
    a = blend[1] / 255
    if blend[0] == "add":
        return (src * a + dst).clip(0, 255)
    over = src if blend[2] is None else np.broadcast_to(np.float32(blend[2]), src.shape)
    return (over * a + dst * (1 - a)).clip(0, 255)


def blend_table(palette, blend, reserve0):
    """The palette index of each colour (row) blended over each (column)."""
    src = palette.astype(np.float32)
    out = blended(blend, src[:, None, :], src[None, :, :])
    index = nearest(palette[1:], out) + 1 if reserve0 else nearest(palette, out)
    return index.astype(np.uint8).tobytes()


def fog_maps(palette, fog_rgb):
    """FOG_LEVELS blocks of LIGHT_LEVELS colormap rows: block f - 1 is the colormap seen through
    fog f / FOG_LEVELS of the way to fog_rgb. The last is all fog."""
    lit = [palette.astype(np.float32) * light_scale(level) for level in range(LIGHT_LEVELS)]
    blocks = []
    for f in range(1, FOG_LEVELS + 1):
        t = f / FOG_LEVELS
        blocks += [nearest(palette, c * (1 - t) + np.float32(fog_rgb) * t) for c in lit]
    return np.array(blocks, np.uint8)


def fog_params(start, end, index):
    """The renderer's fog numbers. It works in steps of 1/z, which is linear across a face on
    screen: bin b (fog value b * 2^FOG_BIN_BITS) is 1/z = 1/end + b / g, so bin 0 is the far end
    and bin FOG_BINS the near one. Its fog level is the level at the far edge of the bin.
      g: fog value = g / z - c, with g = scale * 2^FOG_BIN_BITS and z in map units
      c: g / end
      k: g / 7680, for a face's linear fog value (see render.cpp's setup_face)"""
    scale = FOG_BINS / (1 / start - 1 / end)
    g = scale * (1 << FOG_BIN_BITS)
    levels = []
    for b in range(FOG_BINS + 1):
        z = 1 / (1 / end + b / scale)
        levels.append(max(0, min(FOG_LEVELS, round(FOG_LEVELS * (z - start) / (end - start)))))
    head = struct.pack(OUT + "5iBBBB", q16(start), q16(end), round(g), round(g / end), round(g / 7680),
                       index, FOG_LEVELS, FOG_BINS, FOG_BIN_BITS)
    body = bytes(levels)
    return head + body + bytes(-len(body) % 4)


def bgr555(palette):
    p = palette.astype(np.int32) >> 3
    return (p[:, 0] | (p[:, 1] << 5) | (p[:, 2] << 10)).astype(np.uint16)


MAX_FACE_VERTS = 11  # the GBA renderer's limit: its max_poly, 17, less one for each of six clip planes


def polygon_area(pts):
    """Area of a planar polygon in 3D."""
    cx = cy = cz = 0.0
    for i in range(len(pts)):
        a, b = pts[i], pts[(i + 1) % len(pts)]
        cx += a[1] * b[2] - a[2] * b[1]
        cy += a[2] * b[0] - a[0] * b[2]
        cz += a[0] * b[1] - a[1] * b[0]
    return 0.5 * math.sqrt(cx * cx + cy * cy + cz * cz)


def merge_polygons(pa, pb, verts, normal):
    """The union of two polygons (vertex index lists, same winding) sharing an edge, if it is
    convex; else None. normal points the way the winding turns."""
    def key(v):
        return tuple(round(c, 3) for c in verts[v])
    ka, kb = [key(v) for v in pa], [key(v) for v in pb]
    for i in range(len(pa)):
        a0, a1 = ka[i], ka[(i + 1) % len(pa)]
        for j in range(len(pb)):
            if kb[j] == a1 and kb[(j + 1) % len(pb)] == a0:
                merged = pa[:i + 1] + [pb[(j + 2 + k) % len(pb)] for k in range(len(pb) - 2)] + pa[i + 1:]
                # Polygons sharing more than one edge splice into spikes (x, y, x): fold them.
                changed = True
                while changed and len(merged) >= 3:
                    changed = False
                    m = len(merged)
                    for k in range(m):
                        if key(merged[(k - 1) % m]) == key(merged[(k + 1) % m]):
                            drop = {k, (k + 1) % m}
                            merged = [v for t, v in enumerate(merged) if t not in drop]
                            changed = True
                            break
                keys = [key(v) for v in merged]
                if len(merged) < 3 or len(set(keys)) != len(keys):
                    return None
                if is_convex([verts[v] for v in merged], normal):
                    return merged
    return None


def drop_collinear(vlist, verts, eps=1 / 64):
    """vlist without the vertices lying on the line through their neighbours (within eps map
    units): the BSP's T-junction points. The polygon is the same; each is a vertex less to
    transform and an edge less to walk."""
    out = list(vlist)
    changed = True
    while changed and len(out) > 3:
        changed = False
        for k in range(len(out)):
            a, p, c = (verts[out[(k + d) % len(out)]] for d in (-1, 0, 1))
            ac = [c[i] - a[i] for i in range(3)]
            ap = [p[i] - a[i] for i in range(3)]
            cr = (ac[1] * ap[2] - ac[2] * ap[1], ac[2] * ap[0] - ac[0] * ap[2],
                  ac[0] * ap[1] - ac[1] * ap[0])
            lac = math.sqrt(sum(x * x for x in ac))
            if lac > 0 and math.sqrt(sum(x * x for x in cr)) / lac < eps:
                del out[k]
                changed = True
                break
    return out


def is_convex(pts, normal):
    m = len(pts)
    for i in range(m):
        a, b, c = pts[i], pts[(i + 1) % m], pts[(i + 2) % m]
        e1 = [b[k] - a[k] for k in range(3)]
        e2 = [c[k] - b[k] for k in range(3)]
        cr = (e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2],
              e1[0] * e2[1] - e1[1] * e2[0])
        if sum(cr[k] * normal[k] for k in range(3)) < -1e-3:
            return False
    return True


def decompress_vis(vis, offset, numleafs):
    """One row of the PVS: a bit per leaf 1..numleafs (bit i = leaf i+1)."""
    row = bytearray((numleafs + 7) // 8)
    if offset < 0:
        return bytes(b"\xff" * len(row))
    i, o = 0, offset
    while i < len(row):
        b = vis[o]
        o += 1
        if b:
            row[i] = b
            i += 1
        else:
            i += vis[o]
            o += 1
    return bytes(row)


def point_leaf(nodes, planes, p):
    n = 0
    while n >= 0:
        node = nodes[n]
        nx, ny, nz, dist, _ = planes[node[0]]
        side = 0 if nx * p[0] + ny * p[1] + nz * p[2] - dist >= 0 else 1
        n = node[1 + side]
    return -1 - n


def facing(e):
    """The way an entity faces, in degrees: the yaw of its "angles", or its "angle", whose -1 and -2
    are up and down."""
    if "angles" in e:
        return float(e["angles"].split()[1])
    return max(float(e.get("angle", 0)), 0.0)


def origin_of(e):
    """Where an entity is, turned."""
    return turned(map(float, e.get("origin", "0 0 0").split()))


def model_of(e):
    """Which of the BSP's models an entity is, or -1."""
    model = e.get("model", "")
    return int(model[1:]) if model.startswith("*") else -1


def bound_of(model, origin):
    """Where a row of the models lump is, for an entity at origin (turned): its least x, y, z and its most, whole units."""
    a, b = turned(model[0:3]), turned(model[3:6])
    return [max(-32768, min(32767, round(pick(p, q) + o))) for pick in (min, max) for p, q, o in zip(a, b, origin)]


def pack_triggers(ents, models):
    """The triggers section (map.h's trigger_node), and how many nodes are in it."""
    which, bounds = [], []
    for i, e in enumerate(ents):
        model = model_of(e)
        if e.get("classname", "").startswith("trigger_") and 0 <= model < len(models):
            which.append(i)
            bounds.append(bound_of(models[model], origin_of(e)))

    def around(some):
        return ([min(bounds[t][k] for t in some) for k in range(3)] + [max(bounds[t][k] for t in some) for k in range(3, 6)])

    def surface(some):
        b = around(some)
        x, y, z = (b[k + 3] - b[k] + 1 for k in range(3))
        return x * y + y * z + z * x

    rows = []

    def add(some):
        at = len(rows)
        rows.append(None)
        if len(some) > 1:  # parted where the two halves are least likely to be touched
            ways = []
            for k in range(3):
                line = sorted(some, key=lambda t: (bounds[t][k] + bounds[t][k + 3], t))
                ways += [(surface(line[:n]) * n + surface(line[n:]) * (len(line) - n), k, n, line) for n in range(1, len(line))]
            _, _, n, line = min(ways)
            add(line[:n])
            add(line[n:])
        rows[at] = struct.pack(OUT + "6hHH", *around(some), len(rows), some[0] if len(some) == 1 else 0xFFFF)

    if which:
        add(list(range(len(which))))
    return b"".join(rows) + struct.pack(OUT + f"{len(which)}H", *which), len(rows)


def pack_brush(model, origin, root, faces, convex):
    """map.h's brush: a row of the models lump, for an entity at origin (turned), with the node its faces
    hang from, how many it has, and whether it is convex."""
    return struct.pack(OUT + BRUSH, *bound_of(model, origin), *model[9:13], root, faces, convex, 0)


def pack_entities(ents, models, drawn):
    """The entities section: map.h's entity for each, then the brushes of those with a model, then their
    key_values, then the strings. models: the BSP's models. drawn: for each, the node its faces hang from,
    how many it has, and whether it is convex."""
    # What a game asks for most, first: a lookup goes through the keys in order.
    ents = [{k: e[k] for k in ("classname", "targetname") if k in e} | e for e in ents]
    strings, at = bytearray(), {}

    def string(s):
        if s not in at:
            at[s] = len(strings)
            strings.extend(s.encode("latin1") + b"\0")
        return at[s]

    # The keys first: they are what a lookup reads.
    for e in ents:
        for key in e:
            string(key)
    pairs = [(string(key), string(value)) for e in ents for key, value in e.items()]
    if len(strings) > 0xFFFF:
        sys.exit(f"the map's entities have {len(strings)} bytes of different strings: 65535 at most")

    rows, brushes = [], b""
    size = struct.calcsize(ENTITY)
    for i, e in enumerate(ents):
        origin = origin_of(e)
        model = model_of(e)
        if model < 0 and e.get("classname") == "worldspawn":
            model = 0
        words = 0
        if 0 <= model < len(models):
            words = (size * (len(ents) - i) + len(brushes)) // 4
            if words > 0xFFFF:
                sys.exit("the map has too many entities")
            brushes += pack_brush(models[model], origin, *drawn[model])
        rows.append((e, origin, model, words))
    keys_at = size * len(ents) + len(brushes)
    strings_at = keys_at + 4 * len(pairs)
    out, first = b"", 0
    for i, (e, origin, model, words) in enumerate(rows):
        out += struct.pack(OUT + ENTITY, *(q16(c) for c in origin), turned_yaw(round(facing(e) / 360 * ANGLES)), model,
                           keys_at + 4 * first - size * i, strings_at - size * i, len(e), words)
        first += len(e)
    return out + brushes + b"".join(struct.pack(OUT + "HH", *p) for p in pairs) + bytes(strings)


def read_waypoints(path):
    """Floor positions from a Wizard Wars baked waypoint file (maps/waypoints/<map>.gen_wpt),
    in map units. The file has them in Godot's space: metres, y up."""
    d = open(path, "rb").read()
    if d[:8] != b"WWGENWPT":
        sys.exit(f"{path}: not a baked waypoint file")
    n = struct.unpack_from("<I", d, 12)[0]
    out = []
    for i in range(n):
        x, y, z, _ = struct.unpack_from("<3fI", d, 16 + 16 * i)
        out.append(turned((x / 0.025, y / 0.025, z / 0.025)))
    return out


def sample_cameras(bsp, nodes, planes, leafs, ents, rng, waypoints=None):
    """Benchmark viewpoints: the player start, then spots at eye height above a floor."""
    def contents(p):
        return leafs[point_leaf(nodes, planes, p)][0]

    # The start: the first team spawn, where Wizard Wars (as TFC) puts its players; a map's
    # info_player_start may be anywhere. Else the info_player_start.
    cams = []
    for cls in ("info_player_teamspawn", "info_player_start"):
        e = next((e for e in ents if e.get("classname") == cls), None)
        if e:
            x, y, z = map(float, e["origin"].split())
            cams.append((x, y, z + 28, int(facing(e) / 360 * ANGLES) % ANGLES, 0))
            break
    if waypoints:
        for x, y, z in rng.sample(waypoints, len(waypoints)):
            if len(cams) == NUM_CAMERAS:
                break
            if contents((x, y, z + EYE_HEIGHT)) == CONTENTS_EMPTY:
                cams.append((x, y, z + EYE_HEIGHT, rng.randrange(ANGLES), 0))
        return cams
    mins = bsp.rows("models")[0][0:3]
    maxs = bsp.rows("models")[0][3:6]
    tries = 0
    while len(cams) < NUM_CAMERAS and tries < 200000:
        tries += 1
        p = [rng.uniform(mins[i] + 16, maxs[i] - 16) for i in range(3)]
        if contents(p) != CONTENTS_EMPTY:
            continue
        # Drop to the floor, then stand up.
        z = p[2]
        while z > mins[2] and contents((p[0], p[1], z - 4)) == CONTENTS_EMPTY:
            z -= 4
        if z <= mins[2] + 1:
            continue
        eye = (p[0], p[1], z + EYE_HEIGHT)
        # Room to stand: empty up to the eye and a little above, and a body's width around it.
        if any(contents((eye[0] + dx, eye[1] + dy, eye[2] + dz)) != CONTENTS_EMPTY
               for dx, dy, dz in ((0, 0, 0), (0, 0, 8), (16, 0, -32), (-16, 0, -32),
                                  (0, 16, -32), (0, -16, -32))):
            continue
        cams.append((eye[0], eye[1], eye[2], rng.randrange(ANGLES), 0))
    return cams


def ground_spots(ground, rng, count=2000):
    """Floor positions on the ground's land, as waypoints are: (x, y, z) in map units."""
    lit, heights, water, x0, y0, spacing, _ = ground
    land = np.argwhere(~water)
    spots = []
    while len(spots) < count:
        r, c = land[rng.randrange(len(land))]
        if water[max(0, r - 2):r + 3, max(0, c - 2):c + 3].any():
            continue  # not on the shore: the eye would be over the water
        x, y = x0 + c * spacing, y0 + r * spacing
        spots.append((x, y, ground_mod.height_at(heights, x0, y0, spacing, x, y)))
    return spots


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("bsp")
    ap.add_argument("wad", nargs="+")
    ap.add_argument("-o", "--out", required=True)
    ap.add_argument("--palette-png", help="also write the palette and textures as a PNG sheet")
    ap.add_argument("--sky", help="the folder of skybox images, <skyname><side>.tga")
    ap.add_argument("--waypoints", help="the game's baked waypoints, to place the cameras")
    ap.add_argument("--fog", nargs=2, type=float, metavar=("START", "END"),
                    help="fog from START map units ahead to all fog at END, the far plane")
    ap.add_argument("--sky-rgb", nargs=3, type=int, metavar=("R", "G", "B"),
                    help="the sky's colour, where the map has no skybox to average")
    ap.add_argument("--panorama", action="store_true",
                    help="a picture of the sky, not one colour: the map's skybox, or clouds without one")
    ap.add_argument("--sky-top", nargs=3, type=int, metavar=("R", "G", "B"),
                    help="with clouds, the sky's colour overhead (by default the sky's colour)")
    ap.add_argument("--sky-drift", type=float, default=0.0, metavar="DEGREES",
                    help="how far the panorama turns a minute")
    ap.add_argument("--ground", metavar="GLB", help="the terrain mesh, as tools/ground.py reads it")
    ap.add_argument("--ground-scale", type=float, default=3.8, help="the scene's stretch of its heights")
    ap.add_argument("--ground-lift", type=float, default=2.8, help="the scene's lift of it, metres")
    ap.add_argument("--water", type=float, default=-5.0, help="the water's level, metres")
    ap.add_argument("--lightmaps", nargs="?", type=int, const=1, choices=(1, 2), metavar="STEP",
                    help="also write each face's lightmap, every STEP luxels (1 or 2)")
    ap.add_argument("--solid-water", nargs=3, type=int, metavar=("R", "G", "B"),
                    help="func_water that is mixed with what is behind it drawn solid instead, mixed with this colour once and "
                         "for all: see-through faces are drawn last and row by row, and a lake of them takes a slow machine "
                         "longer than the rest of its valley")
    ap.add_argument("--style", action="append", type=light_style, default=[], metavar="STYLE=LETTER",
                    help="a lightstyle the map's scripts set, and to what: 42=f")
    ap.add_argument("--big-endian", action="store_true",
                    help="write the blob big-endian, for the fx-CG50")
    ap.add_argument("--ground-trim", action="store_true",
                    help="the terrain's own cells only, no margin of water: for the fx-CG50, whose "
                         "renderer draws the sea off the grid and whose add-in has no room for the margin")
    ap.add_argument("--grow-ground", metavar="TOOL",
                    help="tools/grow_ground.cpp, built: bakes the floor each hull walks on")
    args = ap.parse_args()
    global OUT
    if args.big_endian:
        OUT = ">"

    bsp = Bsp(args.bsp)
    planes = bsp.rows("planes")
    verts = bsp.rows("vertexes")
    edges = bsp.rows("edges")
    surfedges = bsp.rows("surfedges")
    texinfo = bsp.rows("texinfo")
    faces = bsp.rows("faces")
    nodes = bsp.rows("nodes")
    leafs = bsp.rows("leafs")
    marks = bsp.rows("marksurfaces")
    lighting = bsp.blob("lighting")
    vis = bsp.blob("visibility")
    ents = bsp.entities()

    # The brush entities: which model is whose, and which model a node and its faces are.
    models = bsp.rows("models")
    owner = {}
    for e in ents:
        if 0 < model_of(e) < len(models):
            owner[model_of(e)] = e
    node_model = [0] * len(nodes)
    for m, row in enumerate(models[1:], 1):
        below = [row[9]]
        while below:
            n = below.pop()
            if n >= 0:
                node_model[n] = m
                below += nodes[n][1:3]

    # --- textures -------------------------------------------------------------------------
    tdata = bsp.blob("textures")
    ntex = struct.unpack_from("<i", tdata, 0)[0]
    toffs = struct.unpack_from(f"<{ntex}i", tdata, 4)
    wad = {}
    for path in reversed(args.wad):  # the first WAD named wins
        wad.update(read_wad(path))
    tex_names, tex_src, tex_clear = [], [], []  # tex_clear: which texels are see-through
    for off in toffs:
        if off < 0:  # an empty slot: no face uses it
            tex_names.append("")
            tex_src.append((16, 16, np.full((16, 16, 3), 128, np.uint8)))
            tex_clear.append(None)
            continue
        name, w, h, o0, *_ = struct.unpack_from("<16sII4I", tdata, off)
        name = name.split(b"\0")[0].decode()
        if o0:
            src = parse_miptex(tdata, off)
        elif name.lower() in wad:
            src = wad[name.lower()]
        else:
            print(f"warning: texture {name} not found; using grey", file=sys.stderr)
            src = (w, h, np.full((h, w, 3), 128, np.uint8), None)
        tex_names.append(name)
        tex_src.append(src[:3])
        tex_clear.append(src[3])

    def look_of(fi, m):
        """How face fi of model m is drawn: None, not at all; else its blend (render_look) and whether it
        is see-through in places."""
        name = tex_names[texinfo[faces[fi][4]][8]].lower()
        if not m:
            return False, False
        if m not in owner or name in TOOL_TEXTURES or owner[m]["classname"].startswith(UNSEEN_CLASSES):
            return None
        look = render_look(owner[m])
        if name.startswith("{"):  # its holes are all of rendermode 4 for it, whatever the renderamt
            solid_mode = (owner[m].get("rendermode") or "0").strip() == "4"
            return (False, True) if solid_mode else None if look is None else (look, True)
        return None if look is None else (look, False)

    looks = {}
    for ni, nd in enumerate(nodes):
        for fi in range(nd[9], nd[9] + nd[10]):
            looks[fi] = look_of(fi, node_model[ni])
    masked = {texinfo[faces[fi][4]][8] for fi, look in looks.items() if look and look[1]}
    small, clear = [], {}
    for i, (w, h, rgb) in enumerate(tex_src):
        if i in masked and tex_clear[i] is not None:
            tw, th, rgb, clear[i] = downsample_masked(rgb, tex_clear[i], w, h)
            small.append((tw, th, rgb))
        else:
            small.append(downsample(rgb, w, h))
    solid, made = {}, {}  # --solid-water: by face, its texture, made for it; and those by what they are made of
    for ni, nd in enumerate(nodes if args.solid_water else ()):
        for fi in range(nd[9], nd[9] + nd[10]):
            look = looks[fi]
            if look and look[0] and look[0][0] == "mix" and owner[node_model[ni]]["classname"] == "func_water":
                key = texinfo[faces[fi][4]][8], look[0]
                if key not in made:
                    tw, th, rgb = small[key[0]]
                    made[key] = len(small)
                    small.append((tw, th, blended(look[0], np.float32(rgb), np.float32(args.solid_water)).round().astype(np.uint8)))
                    tex_names.append(tex_names[key[0]])
                    tex_src.append(tex_src[key[0]])
                    tex_clear.append(None)
                solid[fi] = made[key]
                looks[fi] = False, look[1]
    blends = sorted({look[0] for look in looks.values() if look and look[0]}, key=repr)
    if len(blends) > MAX_BLENDS:
        sys.exit(f"the brush entities blend {len(blends)} ways: {MAX_BLENDS} at most")
    has_sky = any(n.lower() == "sky" for n in tex_names) or bool(args.ground)
    sky_rgb = panorama = None
    if has_sky:
        box_rgb = sky_colour(args.sky, sky_name(ents))
        sky_rgb = tuple(args.sky_rgb or box_rgb or (96, 104, 120))
        if args.panorama:
            picture = (sky_mod.from_skybox(args.sky, sky_name(ents)) if box_rgb else
                       sky_mod.clouds(sky_rgb, args.sky_top or sky_rgb))
            panorama = picture.round().clip(0, 255).astype(np.uint8)
    extra = [np.full((8, 8, 3), sky_rgb, np.uint8)] if has_sky else []
    ground = None
    if args.ground:
        ground = ground_mod.build(args.ground, ents, args.ground_scale, args.ground_lift, args.water)
        extra.append(ground[0])
    # Fog is the sky's colour, so that the sky's faces and what lies past the far plane match.
    fog_rgb = None
    if args.fog:
        fog_rgb = sky_rgb if has_sky else (96, 104, 120)
        if not 0 < args.fog[0] < args.fog[1] <= 4096:
            sys.exit("--fog wants 0 < START < END <= 4096")
        extra.append(np.full((8, 8, 3), fog_rgb, np.uint8))
    palette = build_palette([rgb for (_, _, rgb) in small] + extra, fog_rgb, panorama, sky_rgb)
    if ground:
        # Index 0 means "undrawn" to the ground's pass: nothing may map to it. It stays black in
        # the palette (the status bar is index 0), and black's nearest other colour stands in.
        palette[0] = (255, 0, 255)
    sky_index = int(nearest(palette, np.array([sky_rgb], np.uint8))[0]) if has_sky else 0
    cmap = colormap(palette)
    fog = None
    if args.fog:
        fog_index = int(nearest(palette, np.array([fog_rgb], np.uint8))[0])
        fog = (fog_params(args.fog[0], args.fog[1], fog_index), fog_maps(palette, fog_rgb))
    # Every texture is stored 64 x 64, so the GBA's texel fetch uses constant shifts and masks.
    # A smaller one is tiled up: it repeats anyway, so drawing is unchanged.
    tex_idx = []
    for i, (name, (tw, th, rgb)) in enumerate(zip(tex_names, small)):
        if name.lower() == "sky":
            tex_idx.append(np.full((MAX_TEX, MAX_TEX), sky_index, np.uint8))
            continue
        idx = to_palette(palette, rgb, bool(ground) or i in clear)
        if i in clear:
            idx[clear[i]] = 0
        tex_idx.append(np.tile(idx, (MAX_TEX // th, MAX_TEX // tw)))

    # --- faces ------------------------------------------------------------------------------
    # Per BSP face: its polygon (vertex indices), and its light as (lightmap average, or None
    # for full bright) with its area as the weight when faces merge.
    polys, lights, areas, rects = [], [], [], []  # rects: (smin, tmin, w, h, its luxels) in luxels
    styles_on = dict(args.style)
    for fi, (pl, side, fe, ne, ti, s0, s1, s2, s3, lofs) in enumerate(faces):
        vlist = []
        for k in range(ne):
            se = surfedges[fe + k]
            vlist.append(edges[se][0] if se >= 0 else edges[-se][1])
        sx, sy, sz, so, tx, ty, tz, to, miptex, flags = texinfo[ti]
        rect = None
        if tex_names[miptex].startswith("~") or tex_names[miptex].lower() == "sky":
            light = None
        elif s0 == 255 or lofs < 0:
            light = 0.0
        else:
            us = [sum(a * b for a, b in zip(verts[v], (sx, sy, sz))) + so for v in vlist]
            vs = [sum(a * b for a, b in zip(verts[v], (tx, ty, tz))) + to for v in vlist]
            (smin, lw), (tmin, lh) = luxel_span(us), luxel_span(vs)
            rgb = lit_luxels(lighting, lofs, lw, lh, (s0, s1, s2, s3), styles_on)
            light = float(rgb.mean())
            rect = (smin, tmin, lw, lh, rgb)
        polys.append(vlist)
        lights.append(light)
        rects.append(rect)
        areas.append(polygon_area([verts[v] for v in vlist]))

    # Merge: on each node, faces with the same texinfo and facing that share an edge, while the
    # union stays convex. GoldSrc cuts faces at most 256 texels across for its lightmaps; whole
    # walls are fewer faces to transform and set up, and fewer span breaks.
    new_faces = []            # (plane, side, texinfo, vertex list, light, area)
    face_map = [-1] * len(faces)  # -1: dropped
    node_faces = []
    merged_away = 0
    for ni, nd in enumerate(nodes):
        first = len(new_faces)
        groups = {}
        for fi in range(nd[9], nd[9] + nd[10]):
            if ground and tex_names[texinfo[faces[fi][4]][8]].lower() == "sky":
                continue  # the ground's pass paints the sky
            if looks[fi] is None:
                continue  # nobody sees it
            groups.setdefault((faces[fi][4], faces[fi][1]), []).append(fi)
        for (ti, side), fis in groups.items():
            items = [[list(polys[fi]), [fi]] for fi in fis]
            pn = planes[nd[0]][:3]
            # GoldSrc winds faces clockwise seen from the front: test convexity against -normal.
            normal = [c if side else -c for c in pn]
            changed = True
            while changed:
                changed = False
                for i in range(len(items)):
                    for j in range(i + 1, len(items)):
                        m = merge_polygons(items[i][0], items[j][0], verts, normal)
                        if m is not None and len(drop_collinear(m, verts)) <= MAX_FACE_VERTS:
                            items[i] = [m, items[i][1] + items[j][1]]
                            del items[j]
                            merged_away += 1
                            changed = True
                            break
                    if changed:
                        break
            for poly, members in items:
                for fi in members:
                    face_map[fi] = len(new_faces)
                lit = [fi for fi in members if lights[fi] is not None]
                if len(lit) < len(members):
                    light = None
                else:
                    w = sum(areas[fi] for fi in members) or 1.0
                    light = sum(lights[fi] * areas[fi] for fi in members) / w
                look = looks[members[0]]
                if look[0] or members[0] in solid:
                    light = None  # GoldSrc doesn't light what it blends
                new_faces.append((nd[0], side, ti, poly, light, members, look, node_model[ni]))
        node_faces.append((first, len(new_faces) - first))

    face_rows, facevert_rows = [], []
    refs = sum(len(f[3]) for f in new_faces)
    new_faces = [(f[0], f[1], f[2], drop_collinear(f[3], verts), *f[4:]) for f in new_faces]
    left = sum(len(f[3]) for f in new_faces)
    worst = max(len(f[3]) for f in new_faces)
    if worst > MAX_FACE_VERTS:
        sys.exit(f"a face has {worst} vertices; the renderer takes {MAX_FACE_VERTS}")
    print(f"face vertices: {refs}, {left} without collinear ones", file=sys.stderr)
    # A brush entity's vertices are its own: the renderer keeps a vertex once a frame, where it has moved to.
    own = {}
    for f in new_faces:
        if f[7]:
            for k, v in enumerate(f[3]):
                if (f[7], v) not in own:
                    own[f[7], v] = len(verts)
                    verts.append(verts[v])
                f[3][k] = own[f[7], v]
    for pl, side, ti, vlist, light, members, look, _ in new_faces:
        sx, sy, sz, so, tx, ty, tz, to, miptex, flags = texinfo[ti]
        miptex = solid.get(members[0], miptex)
        w0, h0, _ = tex_src[miptex]
        tw, th, _ = small[miptex]
        ks, kt = tw / w0, th / h0
        level = LIGHT_LEVELS - 1 if light is None else light_level(light)
        flags = 1 if tex_names[miptex].lower() == "sky" else 0  # bit 0: sky, always affine
        flags |= (2 if look[1] else 0) | (blends.index(look[0]) + 1 << 4 if look[0] else 0)  # map.h: face_holes, face_blend
        face_rows.append((pl, side, level, len(facevert_rows), len(vlist), miptex, flags,
                          [round(c * ks * (1 << 24)) for c in turned((sx, sy, sz))], q16(so * ks),
                          [round(c * kt * (1 << 24)) for c in turned((tx, ty, tz))], q16(to * kt)))
        facevert_rows.extend(vlist)
    # Lightmaps (--lightmaps): see the docstring. In the face's own texel coordinates, as soff
    # and toff have them (the texture as stored, ks of the WAD's size), luxel 0 is at texel
    # 16 smin ks (at the middle of the first 2 x 2 with step 2), and a texel is 1 / (16 ks)
    # luxels (half that with step 2).
    light_rows, light_bytes = [], b""
    if args.lightmaps:
        step = args.lightmaps
        for pl, side, ti, vlist, light, members, *_ in new_faces:
            if light is None or any(rects[fi] is None for fi in members):
                light_rows.append((0, 0, 0, 0, 0, 0, 0))
                continue
            miptex = texinfo[ti][8]
            w0, h0, _ = tex_src[miptex]
            tw, th, _ = small[miptex]
            ks, kt = tw / w0, th / h0
            s0, t0, grid = face_lightmap(members, rects, step)
            mid = (step - 1) / 2  # the middle of a 2 x 2, in luxels
            light_rows.append((len(light_bytes), grid.shape[1], grid.shape[0],
                               q16(16 * (s0 + mid) * ks), q16(16 * (t0 + mid) * kt),
                               q16(1 / (16 * ks * step)), q16(1 / (16 * kt * step))))
            light_bytes += grid.tobytes()
        print(f"lightmaps: {len(light_bytes)} bytes for {sum(1 for r in light_rows if r[1])} faces",
              file=sys.stderr)

    # Leaves list the merged faces, once each.
    new_marks, leaf_marks = [], []
    for l in leafs:
        seen = []
        for m in marks[l[8]:l[8] + l[9]]:
            if face_map[m] >= 0 and face_map[m] not in seen:
                seen.append(face_map[m])
        leaf_marks.append((len(new_marks), len(seen)))
        new_marks += seen
    marks = new_marks
    print(f"faces: {len(faces)} in the BSP, {len(new_faces)} after merging", file=sys.stderr)

    # Each brush entity's part of the tree: its boxes as tight as its faces, and what has none cut off.
    nodes = [list(n) for n in nodes]
    drawn = [(0, 0, 0)] * len(models)  # pack_entities' for each

    def fit(n, depth):
        """The box and the faces under node n."""
        if n < 0:
            return None, 0
        if depth > MAX_MODEL_DEPTH:
            sys.exit(f"a brush entity's tree is over {MAX_MODEL_DEPTH} deep")
        first, count = node_faces[n]
        pts = [verts[v] for f in new_faces[first:first + count] for v in f[3]]
        for side in (1, 2):
            box, more = fit(nodes[n][side], depth + 1)
            count += more
            if more:
                pts += [box[:3], box[3:]]
            else:
                nodes[n][side] = -1
        if not count:
            return None, 0
        box = [math.floor(min(p[i] for p in pts)) for i in range(3)] + [math.ceil(max(p[i] for p in pts)) for i in range(3)]
        nodes[n][3:9] = box
        return box, count

    def in_order(n, first):
        """Whether the nodes under n are numbered from the root down, the first child's before the second's,
        as every compiler's are (render.cpp counts on it). The number after the last, or -1."""
        if n < 0 or first < 0:
            return first
        return -1 if n != first else in_order(nodes[n][2], in_order(nodes[n][1], first + 1))

    for m, row in enumerate(models[1:], 1):
        if m in owner and in_order(row[9], row[9]) < 0:
            sys.exit(f"brush entity *{m}'s nodes are out of order")
        count = fit(row[9], 1)[1]
        if not count:
            drawn[m] = -1, 0, 0
            continue
        mine = new_faces[node_faces[row[9]][0]:][:count]
        corners = [verts[v] for v in {v for f in mine for v in f[3]}]

        def behind(f):
            """Whether all of it is behind face f."""
            *n, d, _ = planes[f[0]]
            way = -1 if f[1] else 1
            return all(way * (sum(a * b for a, b in zip(n, p)) - d) < 0.1 for p in corners)
        drawn[m] = row[9], count, int(all(behind(f) for f in mine))

    # --- tree -------------------------------------------------------------------------------
    node_parent = [-1] * len(nodes)
    leaf_parent = [-1] * len(leafs)
    for i, n in enumerate(nodes):
        for c in n[1:3]:
            if c >= 0:
                node_parent[c] = i
            else:
                leaf_parent[-1 - c] = i
    numleafs = len(leafs) - 1          # leaf 0 is the shared solid leaf
    visrow = ((numleafs + 7) // 8 + 3) & ~3
    # The PVS has rows for the world's leaves only (the brush entities' leaves come after them,
    # and the renderer never reaches them), and its rows are only as long as the world's leaves.
    visleafs = models[0][13]
    vis_rows = bytearray()
    for i in range(1, len(leafs)):
        row = decompress_vis(vis, leafs[i][1], visleafs) if i <= visleafs else b""
        vis_rows += row + bytes(visrow - len(row))

    rng = random.Random(1)
    waypoints = read_waypoints(args.waypoints) if args.waypoints else None
    if ground and not waypoints:
        waypoints = ground_spots(ground, rng)
    cams = sample_cameras(bsp, nodes, planes, leafs, ents, rng, waypoints)

    # --- pack ---------------------------------------------------------------------------------
    sections = {}
    sections["planes"] = b"".join(
        struct.pack(OUT + "4i", *(round(c * (1 << 30)) for c in turned((nx, ny, nz))), q16(d))
        for nx, ny, nz, d, _ in planes)
    sections["nodes"] = b"".join(
        struct.pack(OUT + "H2h6h3H", n[0], n[1], n[2], *turned_box(n[3:9]), *node_faces[i], node_parent[i] & 0xFFFF)
        for i, n in enumerate(nodes))
    sections["leaves"] = b"".join(
        struct.pack(OUT + "hh6hHHi", l[0], leaf_parent[i], *turned_box(l[2:8]), *leaf_marks[i],
                    (i - 1) * visrow if i else -1)
        for i, l in enumerate(leafs))
    sections["marks"] = struct.pack(OUT + f"{len(marks)}H", *marks)
    sections["faces"] = b"".join(
        struct.pack(OUT + "HBBHHHH4i4i", f[0], f[1], f[2], f[3], f[4], f[5], f[6], *f[7], f[8],
                    *f[9], f[10])
        for f in face_rows)
    sections["faceverts"] = struct.pack(OUT + f"{len(facevert_rows)}H", *facevert_rows)
    if max(abs(c) for v in verts for c in v) > 4096:
        sys.exit("a vertex is beyond 4,096 units: the renderer's transform takes no more")
    sections["verts"] = b"".join(struct.pack(OUT + "3i", *(q16(c) for c in turned(v))) for v in verts)
    texheads, texbytes = b"", b""
    for idx in tex_idx:
        th, tw = idx.shape
        texheads += struct.pack(OUT + "HHBBHI", tw, th, tw.bit_length() - 1, th.bit_length() - 1,
                                0, len(texbytes))
        texbytes += idx.tobytes()
        texbytes += bytes(-len(texbytes) % 4)
    sections["textures"] = texheads
    sections["texdata"] = texbytes
    sections["vis"] = bytes(vis_rows)
    out_palette = palette.copy()
    out_palette[0] = (0, 0, 0)  # with ground, kept for "undrawn" but black on screen
    sections["palette"] = bgr555(out_palette).astype(OUT + "u2").tobytes()
    sections["colormap"] = cmap.tobytes()
    sections["cameras"] = b"".join(
        struct.pack(OUT + "3ihh", *(q16(c) for c in turned((x, y, z))), turned_yaw(yaw), pitch) for x, y, z, yaw, pitch in cams)
    sections["entities"] = pack_entities(ents, models, drawn)
    sections["triggers"], trigger_nodes = pack_triggers(ents, models)
    sections["blends"] = b"".join(blend_table(palette, b, bool(ground)) for b in blends)
    sections["fog"] = fog[0] if fog else b""
    sections["fogmaps"] = fog[1].tobytes() if fog else b""
    sections["lights"] = (b"".join(struct.pack(OUT + "IHH4i", off, w, h, u0, v0, su, sv)
                                   for off, w, h, u0, v0, su, sv in light_rows) + light_bytes)
    if ground:
        if not args.grow_ground:
            sys.exit("--ground needs --grow-ground: the walk traces the floor its hulls grow")
        lit, heights, _, x0, y0, spacing, seabed = ground
        if args.fog and not args.ground_trim and args.fog[1] * math.sqrt(2) > ground_mod.MARGIN * spacing:
            sys.exit("--fog END is past the ground's margin of water: a ray could leave its grid")
        gidx = to_palette(palette, lit, True)
        section = ground_mod.pack(gidx, heights, x0, y0, spacing, sky_index, seabed, args.grow_ground)
        sections["ground"] = ground_mod.finish(section, args.ground_trim, OUT)
    else:
        sections["ground"] = b""

    sections["sky"] = b""
    if panorama is not None:
        sections["sky"] = sky_mod.pack(panorama_texels(palette, panorama), sky_index, args.sky_drift, OUT)

    counts = {"planes": len(planes), "nodes": len(nodes), "leaves": len(leafs),
              "marks": len(marks), "faces": len(face_rows), "faceverts": len(facevert_rows),
              "verts": len(verts), "textures": len(small), "texdata": len(texbytes),
              "vis": visrow, "palette": 256, "colormap": LIGHT_LEVELS, "cameras": len(cams),
              "fog": 1 if fog else 0, "fogmaps": FOG_LEVELS if fog else 0,
              "ground": 1 if ground else 0,
              "entities": len(ents), "lights": len(light_rows), "sky": 0 if panorama is None else 1,
              "blends": len(blends), "triggers": trigger_nodes}
    order = list(counts)
    header_size = 8 + 8 * len(order)
    body, offsets = b"", {}
    for name in order:
        body += bytes(-(header_size + len(body)) % 4)
        offsets[name] = header_size + len(body)
        body += sections[name]
    header = struct.pack(OUT + "II", MAGIC, VERSION)
    for name in order:
        header += struct.pack(OUT + "II", offsets[name], counts[name])
    out = header + body
    with open(args.out, "wb") as f:
        f.write(out)

    print(f"{args.out}: {len(out)} bytes; {len(face_rows)} faces, {len(verts)} verts, "
          f"{len(nodes)} nodes, {len(leafs)} leaves, {len(small)} textures "
          f"({len(texbytes)} bytes), {len(cams)} cameras")
    if args.palette_png:
        sheet_w = (MAX_TEX + 1) * len(small)
        sheet = np.zeros((MAX_TEX + 20, max(sheet_w, 256), 3), np.uint8)
        x = 0
        for idx in tex_idx:
            th, tw = idx.shape
            sheet[:th, x:x + tw] = palette[idx]
            x += tw + 1
        for i in range(256):
            sheet[MAX_TEX + 4:MAX_TEX + 20, i] = palette[i]
        Image.fromarray(sheet).resize((sheet.shape[1] * 3, sheet.shape[0] * 3),
                                      Image.NEAREST).save(args.palette_png)


if __name__ == "__main__":
    main()
