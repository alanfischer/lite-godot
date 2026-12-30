// The triggers a box touches (triggers.h) are those that going through them all finds, wherever some have been moved to.
#include <stdio.h>

#include <random>

#include "host_file.h"
#include "triggers.h"

static_assert(map::sec_count == 21 && map::sec_entities == 16 && map::sec_triggers == 20, "triggers.py's");

static int fails = 0;
#define CHECK(x) \
	if (!(x)) { \
		printf("triggers: not so: %s\n", #x); \
		fails++; \
	}

int main(int, char ** argv) {
	const std::vector<uint8_t> blob = host::read_file(argv[1]);
	triggers::find(blob.data());
	const int n = triggers::count();
	CHECK(n == 200 && triggers::left_out() == 0);
	for (int k = 0; k < n; k++) {
		CHECK(triggers::at(k).shape() && strncmp(triggers::at(k).get("classname"), "trigger_", 8) == 0);
		CHECK(triggers::number_of(&triggers::at(k)) == k && (!k || &triggers::at(k) > &triggers::at(k - 1)));
	}

	std::mt19937 dice(1);
	const auto roll = [&](int from, int to) { return std::uniform_int_distribution<int>(from, to)(dice); };
	std::vector<triggers::box> where; // as they should be
	for (int k = 0; k < n; k++)
		where.push_back(triggers::box_of(k));
	const std::vector<triggers::box> home = where;
	int touched = 0, moves = 0;
	const auto same = [&](const int32_t lo[3], const int32_t hi[3]) {
		triggers::set found, all;
		triggers::touching(lo, hi, found);
		for (int k = 0; k < n; k++) {
			bool in = true;
			for (int a = 0; a < 3; a++)
				in = in && hi[a] >= where[k].mins[a] && lo[a] <= where[k].maxs[a];
			all.put(k, in);
			touched += in;
		}
		return memcmp(&found, &all, sizeof all) == 0;
	};
	bool ok = true;
	for (int round = 0; round < 40000; round++) {
		if (roll(0, 9) == 0) { // one somewhere else, or back: sixteen of them, so the list is full and empty in turn
			const int k = roll(0, triggers::max_moved - 1) * 12;
			const bool back = roll(0, 2) == 0;
			const int32_t off[3] = { back ? 0 : roll(-90000000, 90000000), back ? 0 : roll(-3, 3), back ? 0 : roll(-90000000, 90000000) };
			CHECK(triggers::move(k, off));
			for (int a = 0; a < 3; a++) {
				where[k].mins[a] = static_cast<int16_t>(home[k].mins[a] + (off[a] >> 16));
				where[k].maxs[a] = static_cast<int16_t>(home[k].maxs[a] + ((off[a] + 65535) >> 16));
			}
			moves++;
		}
		int32_t lo[3], hi[3];
		const triggers::box & by = where[roll(0, n - 1)]; // half by one, its very edge sometimes
		const bool near = roll(0, 1);
		for (int a = 0; a < 3; a++) {
			lo[a] = near ? by.maxs[a] - roll(-1, 20) : roll(-1700, 1700);
			hi[a] = lo[a] + roll(0, 72);
		}
		ok = ok && same(lo, hi);
	}
	CHECK(ok);
	CHECK(touched > 5000 && moves > 3000);

	// Too many moved: the last stays where it is, and that is told.
	triggers::find(blob.data());
	const int32_t off[3] = { 100 << 16, 0, 0 }, none[3] = {};
	for (int k = 0; k < triggers::max_moved; k++)
		CHECK(triggers::move(k, off));
	CHECK(!triggers::move(50, off) && triggers::left_out() == 1 && triggers::box_of(50).mins[0] == home[50].mins[0]);
	CHECK(triggers::move(3, none) && triggers::box_of(3).mins[0] == home[3].mins[0] && triggers::move(50, off));
	CHECK(triggers::box_of(50).mins[0] == home[50].mins[0] + 100);

	if (!fails)
		printf("triggers: the tree finds what going through all %d does, %d of them, over %d moves\n", n, touched, moves);
	return fails != 0;
}
