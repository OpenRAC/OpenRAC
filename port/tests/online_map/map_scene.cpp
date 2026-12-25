// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// A map's ground and buildings written over a level folder made here.

#include "assets/online_map/map_scene.h"

#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

#include "assets/online_map/terrain_file.h"
#include "tests/check.h"

namespace fs = std::filesystem;
using namespace openrac::assets;
using namespace openrac::assets::online_map;

namespace {

// Returns the whole file `path`.
std::vector<u8> read_file(const fs::path& path) {
    std::ifstream file(path, std::ios::binary);

    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

// Returns a corner at `x`, `y`.
GroundCorner corner(f32 x, f32 y) {
    GroundCorner out;

    out.place = {x, y, 0.0f};
    out.normal = {0.0f, 0.0f, 1.0f};
    out.colour = {1.0f, 1.0f, 1.0f, 1.0f};

    return out;
}

// Returns the base map's ground: a square of two triangles.
CustomGround square() {
    CustomGround out;
    GroundPart part;

    part.corners = {corner(0, 0), corner(4, 0), corner(4, 4), corner(0, 4)};
    part.triangles = {0, 1, 2, 0, 2, 3};
    out.materials = {GroundMaterial{"textures/terrain_0000.png", false, false}};
    out.parts = {part};
    out.base_pieces = 1;

    return out;
}

// Makes a level folder with that ground and two buildings.
void make_level(const fs::path& level) {
    const std::vector<u8> ground = write_terrain(square());

    fs::create_directories(level / "textures");
    std::ofstream(level / "terrain.glb", std::ios::binary)
        .write(
            reinterpret_cast<const char*>(ground.data()),
            static_cast<std::streamsize>(ground.size())
        );
    std::ofstream(level / "textures" / "terrain_0000.png") << "picture";
    std::ofstream(
        level / "placements.json"
    ) << R"({"format":1,"ties":[{"index":0,"class":7,"matrix":[1,0,0,0,0,1,0,0,0,0,1,0,2,2,0,1]},)"
         R"({"index":1,"class":8,"matrix":[1,0,0,0,0,1,0,0,0,0,1,0,3,3,0,1]}]})";
}

// Returns a map with the first base triangle and one of its own beside it, with its own picture.
MapFile map_of_ground(const fs::path& level) {
    MapFile map;
    Ground ground;
    Draw kept;
    Draw own;

    ground.base_digest = read_terrain(read_file(level / "terrain.glb")).digest;
    ground.pictures = {Picture{8, 8, std::vector<u8>(8 * 8 * 4, 255)}};
    ground.materials = {{0, false, false}, {kOwnPicture, true, false}};
    ground.points = {Point{{8.0f, 0.0f, 0.0f}, {1.0f, 0.0f}, {128, 64, 0, 128}}};
    kept.runs = {{0, 1}};
    own.piece = 1;
    own.material = 1;
    // Corners 1 and 2 of the square, and the new point.
    own.triangles = {{kBaseCorner | 1u, 0, kBaseCorner | 2u}};
    ground.draws = {kept, own};
    map.ground = ground;

    return map;
}

// The written ground has the kept and the new triangle, and the new picture lies beside it.
void writes_the_ground(const fs::path& level, const fs::path& out) {
    const openrac::Result<void> done = write_scene(map_of_ground(level), level, out);

    CHECK(done.has_value());

    // The checks below read the files.
    if (!done.has_value()) {
        std::fprintf(stderr, "%s\n", done.error().message.c_str());
        return;
    }

    const BaseGround made = read_terrain(read_file(out / "terrain.glb"));

    CHECK(made.triangles.size() == 6 && made.corners.size() == 6);
    CHECK(fs::file_size(out / "textures" / "custom_0000.png") > 8 * 8 * 4);

    bool found = false;

    for (const GroundCorner& point : made.corners) {
        // The maker's point.
        if (point.place[0] == 8.0f) {
            found = point.colour[0] == 1.0f && point.colour[1] == 0.5f && point.normal[2] != 0.0f;
        }
    }

    CHECK(found);
}

// A ground that names what the player's own game does not have is refused.
void refuses_wrong_grounds(const fs::path& level, const fs::path& out) {
    MapFile map = map_of_ground(level);

    map.ground->draws[0].runs = {{1, 2}};
    CHECK(!write_scene(map, level, out).has_value());

    map = map_of_ground(level);
    map.ground->draws[0].runs = {{0xFFFF'FFFFu, 2}};
    CHECK(!write_scene(map, level, out).has_value());

    map = map_of_ground(level);
    map.ground->draws[1].triangles[0][0] = kBaseCorner | 6u;
    CHECK(!write_scene(map, level, out).has_value());

    map = map_of_ground(level);
    map.ground->materials[0].picture = 1;
    CHECK(!write_scene(map, level, out).has_value());

    map = map_of_ground(level);
    map.ground->base_digest[0] ^= 1;
    CHECK(!write_scene(map, level, out).has_value());

    // The same triangle over and over: refused before it fills the memory.
    map = map_of_ground(level);
    map.ground->draws[0].runs.assign(1'000'000, {0, 2});
    CHECK(!write_scene(map, level, out).has_value());
}

// The first building goes and a copy of the second one comes.
void writes_the_buildings(const fs::path& level, const fs::path& out) {
    MapFile map;
    Instance copy;

    copy.number = 1;
    copy.matrix = {1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 9.0f, 9.0f, 0.0f};
    map.ties = Instances{2, {0}, {}, {copy}};
    CHECK(write_scene(map, level, out).has_value());

    const std::vector<u8> bytes = read_file(out / "placements.json");
    const std::string text(bytes.begin(), bytes.end());

    CHECK(text.find("\"class\":7") == std::string::npos);
    CHECK(text.find("0,9,9,0,1]") != std::string::npos);

    map.ties->base_count = 3;
    CHECK(!write_scene(map, level, out).has_value());
}

}  // namespace

int main() {
    const fs::path root = fs::temp_directory_path() / "openrac_map_scene_test";
    const fs::path level = root / "level";

    fs::remove_all(root);
    make_level(level);
    writes_the_ground(level, root / "ground");
    refuses_wrong_grounds(level, root / "refused");
    writes_the_buildings(level, root / "buildings");
    fs::remove_all(root);

    return openrac::test::result();
}
