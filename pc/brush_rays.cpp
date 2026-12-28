// A check of how a map's brush entities are drawn: is what is nearest what is seen? It draws views of the
// map and near its entities, where the map has them and moved about at random, and holds the depth drawn at
// random pixels against a ray through every opaque face. Only pixels that come out right with the entities hidden count: a
// camera outside the map sees what was never meant to be.
//
//   brush_rays MAP.bin          exits 1 if any pixel is wrong; built with -DRENDER_DEPTH
#include <cmath>
#include <cstdio>
#include <vector>

#include "brushes.h"
#include "host_file.h"
#include "render.h"

namespace {

struct vec {
	double x, y, z;
};
vec operator-(vec a, vec b) { return { a.x - b.x, a.y - b.y, a.z - b.z }; }
vec operator+(vec a, vec b) { return { a.x + b.x, a.y + b.y, a.z + b.z }; }
vec operator*(vec a, double s) { return { a.x * s, a.y * s, a.z * s }; }
double dot(vec a, vec b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
vec cross(vec a, vec b) { return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x }; }
vec from_q16(const int32_t * p) { return { p[0] / 65536., p[1] / 65536., p[2] / 65536. }; }

uint32_t seed = 1;
int dice(int n) { // the same on every machine
	seed = seed * 1664525u + 1013904223u;
	return static_cast<int>((seed >> 8) % static_cast<uint32_t>(n));
}

struct polygon {
	vec n; // the way it faces
	std::vector<vec> at;
	bool sky;
};

struct blob_view {
	const uint8_t * blob;
	template <class T> const T * at(int s) const {
		return reinterpret_cast<const T *>(blob + reinterpret_cast<const map::header *>(blob)->sec[s].offset);
	}
};

// The opaque faces under node n, moved by off.
void faces_under(const blob_view & m, int n, vec off, std::vector<polygon> & out) {
	if (n < 0)
		return;
	const map::node & nd = m.at<map::node>(map::sec_nodes)[n];
	for (int fi = nd.firstface; fi < nd.firstface + nd.numfaces; fi++) {
		const map::face & f = m.at<map::face>(map::sec_faces)[fi];
		if (f.flags & map::face_through)
			continue;
		const map::plane & pl = m.at<map::plane>(map::sec_planes)[f.plane];
		const double way = (f.side ? -1 : 1) / 1073741824.;
		polygon p { { pl.n[0] * way, pl.n[1] * way, pl.n[2] * way }, {}, (f.flags & 1) != 0 };
		for (int k = 0; k < f.numverts; k++)
			p.at.push_back(from_q16(m.at<int32_t>(map::sec_verts) + 3 * m.at<uint16_t>(map::sec_faceverts)[f.firstvert + k]) + off);
		out.push_back(p);
	}
	faces_under(m, nd.children[0], off, out);
	faces_under(m, nd.children[1], off, out);
}

constexpr double miss = 1e9;
constexpr double close = 5; // map units: nearer, what is drawn is clipped
struct seen {
	double far = miss; // along the view, map units
	bool unsure = false; // by an edge, too close, or the sky
};
seen look(const std::vector<polygon> & faces, vec eye, vec way) {
	seen s;
	bool sky = false;
	double edge = miss; // the nearest face whose edge is within a pixel or so
	for (const polygon & p : faces) {
		const double toward = dot(p.n, way), t = dot(p.n, p.at[0] - eye) / toward;
		if (toward > -1e-9 || t < 0 || t > s.far + 1)
			continue;
		const vec hit = eye + way * t;
		double inside = miss;
		for (size_t k = 0; k < p.at.size(); k++) {
			const vec side = p.at[(k + 1) % p.at.size()] - p.at[k];
			inside = std::fmin(inside, -dot(cross(side, hit - p.at[k]), p.n) / std::sqrt(dot(side, side)));
		}
		if (std::fabs(inside) < t / 40 + 0.1)
			edge = std::fmin(edge, t);
		if (inside >= 0 && t < s.far) {
			s.far = t;
			sky = p.sky;
		}
	}
	s.unsure = sky || s.far == miss || s.far < close || edge < s.far + 1;
	return s;
}

constexpr int columns = 120, rows = 160, focal = 120; // the GBA's half-width view
constexpr int pixels = 150; // of each view
renderer::pixel fb[renderer::max_cells];

struct tally {
	int pixels = 0, on_brushes = 0, wrong = 0;
};

void check(const std::vector<polygon> & world, const std::vector<polygon> & all, const renderer::camera & cam, tally & t) {
	static uint8_t shown[brushes::max];
	static decltype(renderer::zbuf[0] + 0) without[columns * rows];
	brushes::state & now = brushes::now;
	for (int i = 0; i < now.count; i++) {
		shown[i] = now.list[i].shown;
		now.list[i].shown = false;
	}
	renderer::render(cam, fb);
	for (int i = 0; i < columns * rows; i++)
		without[i] = renderer::zbuf[i];
	for (int i = 0; i < now.count; i++)
		now.list[i].shown = shown[i];
	renderer::render(cam, fb);
	const double yaw = cam.yaw * M_PI / 512, pitch = cam.pitch * M_PI / 512;
	const vec ahead = { -std::sin(yaw) * std::cos(pitch), std::sin(pitch), -std::cos(yaw) * std::cos(pitch) };
	const vec right = { std::cos(yaw), 0, -std::sin(yaw) };
	const vec down = { -std::sin(yaw) * std::sin(pitch), -std::cos(pitch), -std::cos(yaw) * std::sin(pitch) };
	const auto right_depth = [](double drawn, double far) {
		const double z = renderer::depth_k / far;
		return std::fabs(z - drawn) <= std::fmax(4, z / 25);
	};
	for (int i = 0; i < pixels; i++) {
		const int x = dice(columns), y = dice(rows), at = y * columns + x;
		const vec way = ahead + right * ((x + .5 - columns / 2) / (focal / 2)) + down * ((y + .5 - rows / 2) / focal);
		const seen bare = look(world, from_q16(cam.pos), way), s = look(all, from_q16(cam.pos), way);
		if (bare.unsure || s.unsure || !right_depth(without[at], bare.far))
			continue;
		t.pixels++;
		t.on_brushes += s.far < bare.far;
		t.wrong += !right_depth(renderer::zbuf[at], s.far);
	}
}

} // namespace

int main(int argc, char ** argv) {
	if (argc != 2) {
		fprintf(stderr, "usage: %s MAP.bin\n", argv[0]);
		return 2;
	}
	const auto file = host::read_file(argv[1]);
	if (!renderer::init(file.data())) {
		fprintf(stderr, "%s: not a map\n", argv[1]);
		return 2;
	}
	const blob_view m { file.data() };
	brushes::state & now = brushes::now;
	renderer::keep_depth(true);
	renderer::set_view(rows, columns, focal);
	std::vector<polygon> world;
	faces_under(m, 0, {}, world);
	int failed = now.left_out != 0;
	for (int moved = 0; moved < 2; moved++) {
		std::vector<polygon> all = world;
		for (int i = 0; i < now.count; i++) {
			brushes::one & b = now.list[i];
			if (!b.shape->faces)
				continue;
			b.shown = true;
			int32_t off[3] = {};
			for (int32_t & o : off)
				o = moved ? (dice(200 * 256) - 100 * 256) * 256 : 0;
			brushes::move(b, off);
			faces_under(m, b.shape->node, from_q16(b.at), all);
		}
		tally t;
		for (int i = 0; i < renderer::num_cameras(); i += 2)
			check(world, all, renderer::get_camera(i), t);
		for (int i = 0; i < now.count; i++) { // and from by each, where there is room
			const brushes::one & b = now.list[i];
			renderer::camera cam = renderer::get_camera(0);
			for (int tries = 0; tries < 200; tries++) {
				const int yaw = dice(1024), away = 40 + dice(200);
				const double turn = yaw * M_PI / 512;
				cam.pos[0] = static_cast<int32_t>(((b.mins[0] + b.maxs[0]) / 2 + std::sin(turn) * away) * 65536);
				cam.pos[1] = ((b.mins[1] + b.maxs[1]) / 2 + dice(60)) * 65536;
				cam.pos[2] = static_cast<int32_t>(((b.mins[2] + b.maxs[2]) / 2 + std::cos(turn) * away) * 65536);
				cam.yaw = yaw;
				cam.pitch = 0;
				const map::leaf & l = m.at<map::leaf>(map::sec_leaves)[renderer::point_leaf(cam.pos)];
				if (l.contents == -1 && l.visofs >= 0) { // in the open
					check(world, all, cam, t);
					break;
				}
			}
		}
		printf("%s, %d brush entities %s: %d pixels, %d of them on one, %d wrong\n", argv[1], now.count, moved ? "moved about" : "in place",
		    t.pixels, t.on_brushes, t.wrong);
		failed |= t.wrong || (now.count && !t.on_brushes);
	}
	return failed;
}
