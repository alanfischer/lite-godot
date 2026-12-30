// Reads entities.py's blob as a game reads a map's entities (map.h).
#include <stdio.h>

#include "host_file.h"
#include "map.h"

static_assert(map::sec_count == 21 && map::sec_entities == 16, "entities.py's SECTIONS and SEC_ENTITIES");

static int fails = 0;
#define CHECK(x) \
	if (!(x)) { \
		printf("entities: not so: %s\n", #x); \
		fails++; \
	}

int main(int, char ** argv) {
	const std::vector<uint8_t> blob = host::read_file(argv[1]);
	CHECK(reinterpret_cast<const map::header *>(blob.data())->version == map::blob_version);
	int n;
	const map::entity * e = map::entities(blob.data(), n);
	CHECK(n == 4);
	CHECK(e[0].is("worldspawn") && e[0].model == 0 && strcmp(e[0].get("message"), "A map") == 0);
	// Godot's axes: the BSP's x, y, z are -x, z, y; its yaw 90 (along its y) faces z.
	CHECK(e[1].is("info_player_teamspawn") && e[1].model == -1 && e[1].number("team_no") == 2);
	CHECK(e[1].pos[0] == -40 * 65536 && e[1].pos[1] == -120 * 65536 && e[1].pos[2] == 80 * 65536);
	CHECK((e[1].yaw & 1023) == 512);
	CHECK(e[2].is("func_door") && e[2].model == 12 && e[2].yaw == e[0].yaw && e[2].pos[0] == 0);
	CHECK(strcmp(e[2].get("wait"), "3.5") == 0 && e[2].number("wait") == 3 && e[2].number("lip") == -4);
	CHECK(strcmp(e[2].get("angle"), "-1") == 0);
	const map::brush * door = e[2].shape();
	CHECK(door && e[0].shape() && !e[1].shape() && !e[3].shape());
	CHECK(e[0].shape()->mins[0] == -64 && e[0].shape()->maxs[1] == 32);
	const int16_t *lo = door->mins, *hi = door->maxs;
	CHECK(lo[0] == -40 && lo[1] == 0 && lo[2] == -4 && hi[0] == -8 && hi[1] == 96 && hi[2] == 4);
	CHECK(door->heads[0] == 70 && door->heads[1] == 90 && door->heads[3] == 92 && door->node == 8 && door->faces == 6 && door->convex == 1);
	CHECK(e[3].pos[1] == 32768 && e[3].model == -1 && ((e[3].yaw - e[1].yaw) & 1023) == 256);
	CHECK(e[2].thousandths("wait") == 3500 && e[2].thousandths("lip") == -4000 && e[2].thousandths("missing", 5) == 5);
	CHECK(e[3].thousandths("speed", 7) == 7);
	CHECK(e[3].number("speed", 7) == 7 && e[3].number("missing", -1) == -1);
	CHECK(strcmp(e[3].get("targetname", "nobody"), "") == 0 && strcmp(e[0].get("targetname", "nobody"), "nobody") == 0);
	if (!fails)
		printf("entities: a game reads every one of a map's, with its keys\n");
	return fails != 0;
}
