// Which of a panorama (map.h's sky) each pixel of a view shows, against floating point: the map is
// sky.py's, with nothing but a panorama in it.
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#include "host_file.h"
#include "map.h"
#include "render.h"

namespace {

static_assert(map::sec_count == 19 && map::sec_nodes == 1 && map::sec_leaves == 2 && map::sec_sky == 18, "sky.py's SECTIONS");
constexpr double turn = 2 * 3.14159265358979323846;
int fails;

void check(bool ok, const char * what, int rows, int yaw, int pitch, int at, double want, double got) {
	if (!ok && fails++ < 8)
		fprintf(stderr, "sky.cpp: %s: %d rows, yaw %d, pitch %d, at %d: want %.2f, got %.2f\n", what, rows, yaw, pitch, at, want, got);
}

void look(const uint8_t * texels, int rows, int focal, int yaw, int pitch, uint32_t ticks) {
	renderer::set_sky_time(ticks);
	renderer::aim({ { 0, 0, 0 }, yaw, pitch });
	const double p = pitch * turn / 1024;
	const int u = static_cast<int>(renderer::sky_row(0) - texels) % map::sky_stride;
	// Its columns: the middle of each view column's way round, clockwise from -z, less than a column out
	// (and a yaw is worth half of one).
	const double drifted = 45.0 / 360 * map::sky_columns * ticks / (60 * 20);
	for (int x = 0; x < renderer::width; x++) {
		const double aside = atan((x + 0.5) / (renderer::width / 2.0) - 1);
		const double want = (aside / turn - yaw / 1024.0) * map::sky_columns + drifted;
		const double got = u + renderer::sky_columns()[x] + 0.5;
		const double out = remainder(got - want, map::sky_columns);
		check(fabs(out) <= 1.6, "column", rows, yaw, pitch, x, want, got);
	}
	check(u >= 0 && u < map::sky_columns, "wraps", rows, yaw, pitch, 0, 0, u);
	// Its rows, down the middle of the view.
	for (int y = 0; y < rows; y++) {
		const double up = (rows / 2 - y - 0.5) / focal;
		const double rise = sin(p) + up * cos(p), ahead = fabs(cos(p) - up * sin(p));
		const double whole = rise + ahead * map::sky_bend_halves / 2;
		const double want = rise <= 0 ? 0 : fmin(map::sky_rows - 1, floor(map::sky_rows * rise / whole));
		const int got = static_cast<int>(renderer::sky_row(y) - texels) / map::sky_stride;
		check(fabs(got - want) <= 1, "row", rows, yaw, pitch, y, want, got);
		check(*renderer::sky_row(y) == got, "texel", rows, yaw, pitch, y, got, *renderer::sky_row(y));
	}
}

} // namespace

int main(int argc, char ** argv) {
	if (argc < 2)
		return 2;
	const std::vector<uint8_t> blob = host::read_file(argv[1]);
	if (!renderer::init(blob.data())) {
		fprintf(stderr, "sky.cpp: the renderer refuses the map\n");
		return 1;
	}
	const map::header * h = reinterpret_cast<const map::header *>(blob.data());
	const uint8_t * texels = reinterpret_cast<const map::sky *>(blob.data() + h->sec[map::sec_sky].offset)->texels;
	const auto looks = [texels](int rows, int focal) {
		for (int yaw = 0; yaw < 1024; yaw += 37)
			for (int pitch = -200; pitch <= 200; pitch += 25)
				for (uint32_t ticks : { 0u, 1000u, 72000u })
					look(texels, rows, focal, yaw, pitch, ticks);
	};
#ifdef RENDER_WIDE
	renderer::set_view(148, 240, 240);
	looks(148, 240);
#endif
	renderer::set_view(80, 60);
	looks(80, 60);
	renderer::set_view(160, 120);
	looks(160, 120);
	if (!fails)
		puts("sky: each pixel looks where it faces");
	return fails != 0;
}
