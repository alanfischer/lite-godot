// See walk.h. The player's world is the shared one (walk_player.h), kept in this file's memory
// (on the GBA in EWRAM: gba.ld); this file only holds the player between frames.
#include "walk.h"

#include "brushes.h"
#include "ladders.h"
#include "walk_player.h"

#if (defined(__sh__) || (defined(__arm__) && !defined(__linux__))) && !defined(WALK_HOP)
// Nothing is freed on the devices with lite (full hop, PHYSICS=hop, frees, and brings malloc). The
// level's vtable names its deleting destructor, which would bring libstdc++'s operator delete, and
// malloc behind it, into the add-in or the cartridge (on the GBA, newlib's malloc and its data into
// IWRAM).
void operator delete(void *) noexcept {}
void operator delete(void *, unsigned) noexcept {}
#endif

namespace walk {
namespace {

using walk_player::F;
using walk_player::player_world;

const uint8_t * map_ = nullptr;
const map::ground * ground_ = nullptr; // the map's, or null
hopbsp::hull<F> hulls_[4];

alignas(lite_world::level) uint8_t level_mem_[sizeof(lite_world::level)];
walk_player::sim_slot sim_;
alignas(player_world) uint8_t world_mem_[sizeof(player_world)];
lite_world::level * level_ = nullptr;
player_world * world_ = nullptr;
uint32_t generation_ = 0;
pmove::player player_, prev_;
pmove::config how_ = walk_player::config;
ladders::triggers ladders_;
ladders::pole pole_;
bool on_ladder_ = false;
F ladder_normal_[3] {}; // of the one the player is on

// Hull 1 is the player's box grown into the map: a point in its solid is a box that doesn't
// fit. Outside the map is solid too.
bool fits(const pmove::player & p) {
	return hopbsp::hull_point_contents(hulls_[1], hulls_[1].root, p.origin) != hop_bsp::CONTENTS_SOLID;
}

// The player as p, its body with it.
void put(const pmove::player & p) {
	player_ = prev_ = p;
	world_->place(p);
	on_ladder_ = false;
}

void tick_with(pmove::command c) {
	prev_ = player_;
	const bool was_on = on_ladder_;
	c.on_ladder = on_ladder_ = ladders_.on(*world_, player_, hulls_, ladder_normal_) || pole_.on(player_, ladder_normal_);
	if (on_ladder_) {
		pmove::detail::copy(c.ladder_normal, ladder_normal_);
		if (!was_on) // it catches the player, however fast they come
			for (F & v : player_.velocity)
				v = F {};
	}
	walk_player::tick(player_, c, *world_, how_);
}

} // namespace

bool init(const uint8_t * map, const uint8_t * hulls) {
	if (!hulls::load_hulls(hulls, hulls_))
		return false;
	map_ = map;
	brushes::find(map);
	ground_ = map::ground_of(map);
	ladders_.find(map);
	level_ = walk_player::make_level(level_mem_, map, ground_, hulls_);
	return begin();
}

bool begin() {
	const pmove::player p = walk_script::player_at(walk_script::start_of(map_).eye);
	world_ = new (world_mem_) player_world(walk_player::world_for(sim_, level_, p));
	ladders_.add(*world_);
	generation_++;
	pole_ = ladders::pole {};
	put(p);
	return fits(p);
}

bool place_eye(const int32_t eye[3]) {
	const pmove::player p = walk_script::player_at(eye);
	if (!fits(p))
		return false;
	put(p);
	return true;
}

void start_pose(int32_t eye[3], int & yaw) {
	const walk_script::start_pose s = walk_script::start_of(map_);
	for (int i = 0; i < 3; ++i)
		eye[i] = s.eye[i];
	yaw = s.yaw;
}

void tick(int yaw, int pitch, int forward, int side, bool jump, bool sprint) {
	tick_with(walk_script::make_command(yaw, forward, side, jump, sprint, pitch));
}

void eye_between(int32_t a, int32_t eye[3]) {
	walk_player::eye_between(prev_, player_, a, eye);
}

void origin(int32_t o[3]) {
	for (int i = 0; i < 3; ++i)
		o[i] = player_.origin[i].raw;
}

void push(const int32_t vel[3]) {
	for (int i = 0; i < 3; ++i)
		player_.velocity[i] += F::from_raw(vel[i]);
}

pmove::config & how() { return how_; }
pmove::player & body() { return player_; }
ladders::pole & pole() { return pole_; }
bool on_ladder() { return on_ladder_; }
player_world * world() { return world_; }
uint32_t generation() { return generation_; }

void park() {
	pmove::player away = player_;
	away.origin[1] = F::from_int(-30000); // far under any map: nothing comes near
	for (F & v : away.velocity)
		v = F {};
	world_->place(away);
}

uint64_t script_hash(int n) {
	walk_script::walk_state w = walk_script::start_at(walk_script::start_of(map_), ground_);
	put(w.player);
	uint64_t h = 0xcbf29ce484222325ull;
	for (int t = 0; t < n; ++t) {
		tick_with(w.bot.step(player_));
		h = walk_script::hash_player(h, player_);
	}
	return h;
}

} // namespace walk
