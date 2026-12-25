#include <cstddef>
#include <cstring>
#include <string>

#include "../src/playground.h"
#include "../src/tracker_record.h"
#include "check.h"

TEST(tiles_light_where_the_gaze_is) {
    CHECK(tile_at(true, 30, 30, kTileBig / 2) == -1);
    CHECK(tile_at(true, 15.5, 9, kTileBig / 2) == 2);
    CHECK(tile_at(false, 15, 10, kTileBig / 2) == -1);
    CHECK(tile_at(true, 2, 0, kTileSmall / 2) == -1);
    CHECK(tile_at(true, 1, 0, kTileSmall / 2) == 0);
}

TEST(history_keeps_new_samples_of_the_trail) {
    GazeHistory h;
    for (int i = 0; i < 300; i++) {
        h.add(i * 0.01, {0, 0, -1}, 1000 + i);
        h.add(i * 0.01 + 0.005, {0, 0, -1}, 1000 + i);
    }
    CHECK(h.trail().size() <= 201);
    CHECK(h.trail().front().t >= 2.99 - kTrailS - 1e-9);
}

TEST(play_options_go_to_the_scene_in_one_line) {
    PlayOptions a;
    CHECK(a.set("mode", 1) && a.set("tiles", 5) && a.set("bg", 0) && a.set("dot", 0));
    CHECK(!a.set("nope", 1));
    CHECK(a.tiles == 2);
    PlayOptions b;
    CHECK(b.parse(a.line()));
    CHECK(b.mode == PlayMode::DEPTH && b.tiles == 2 && b.bg == 0 && !b.dot && b.trail && !b.eyes);
    CHECK(!b.parse("pstop"));
}

static void put3(unsigned char *rec, size_t off, float x, float y, float z) {
    const float v[3] = {x, y, z};
    memcpy(rec + off, v, sizeof v);
}

TEST(parse_record_reads_rays_and_distance) {
    unsigned char rec[kRecSize] = {};
    put3(rec, kRecFix, 0, 0, -1.5F);
    put3(rec, kRecLeft, 0.0216F, 0, -0.99977F);
    put3(rec, kRecRight, -0.0216F, 0, -0.99977F);
    EyeRecord e;
    CHECK(parse_record(rec, e));
    CHECK_NEAR(e.dist(), 1.5, 1e-6);
    CHECK_NEAR(e.l.x, 0.0216, 1e-6);
    put3(rec, kRecRight, 0, 0, 0);
    CHECK(!parse_record(rec, e));
}

TEST(build_id_of_this_test_binary) {
    const std::string id = elf_build_id("/proc/self/exe");
    CHECK(id.empty() || id.size() == 40 || id.size() == 16);
    CHECK(elf_build_id("/nonexistent").empty());
    CHECK(known_tracker_build("55201769d7c505d90545cc14565486a5431fff04"));
    CHECK(known_tracker_build("9e2e6d9d18d978c735e81b1ebc0bd3582fad794d"));
    CHECK(!known_tracker_build("9e2e6d9d18d978c735e81b1ebc0bd3582fad794e"));
    CHECK(known_tracker_build("d2a22aee3fe83919b4e92799e5c22bac445e76b8"));
    CHECK(!known_tracker_build(""));
}

TEST(depth_pick_splits_near_and_far) {
    CHECK(depth_pick(true, 0.4) == 0);
    CHECK(depth_pick(true, 2.0) == 1);
    CHECK(depth_pick(true, 25) == 1);
    CHECK(depth_pick(false, 0.4) == -1);
    CHECK(depth_pick(true, -1) == -1);
}

TEST(record_rate_measures_the_camera_rate) {
    RecordRate r(1);
    CHECK(r.fps() < 0);
    for (int k = 0; k <= 4; k++) r.feed(0.25 * k, 1000 + 22 * k);
    CHECK_NEAR(r.fps(), 90, 1e-9);
    r.feed(1.25, 5);
    CHECK(r.fps() < 0);
    for (int k = 1; k <= 10; k++) r.feed(1.25 + 0.2 * k, 5 + 3 * k);
    CHECK_NEAR(r.fps(), 15, 1e-9);
    for (int k = 1; k <= 8; k++) r.feed(3.25 + 0.25 * k, 35);
    CHECK_NEAR(r.fps(), 0, 1e-9);
}
