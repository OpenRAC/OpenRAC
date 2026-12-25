// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// A multiplayer map file (docs/port/MULTIPLAYER_MAPS.md): a player's own map for Up Your Arsenal's
// online play. A server sends it, so nothing in it is trusted: read_map() checks every number that
// can be checked without the player's disc, and refuses the file at the first wrong one.

#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "assets/bytes.h"
#include "assets/disc/checksum.h"
#include "common/result.h"

namespace openrac::assets::online_map {

// The largest file the game takes, in bytes.
constexpr std::size_t kLargestFile = std::size_t{32} << 20;

// The disc's online maps, which a map can stand on.
constexpr int kFirstBase = 40;
constexpr int kLastBase = 49;

// The most objects a map can have (measured: the fullest level of the game).
constexpr std::size_t kMostObjects = 1351;

// The sizes of the two menu pictures, in pixels.
constexpr std::size_t kPhotoWidth = 256;
constexpr std::size_t kPhotoHeight = 128;
constexpr std::size_t kPlanSide = 256;

// The number of an area that copies no other.
constexpr u16 kNoArea = 0xFFFF;

// In a point number: the point is a corner of the base ground.
constexpr u32 kBaseCorner = 0x8000'0000u;

// In a material's picture: the picture is one of the file's own.
constexpr u16 kOwnPicture = 0x8000;

// The kinds of areas, as the file numbers them.
enum class AreaKind : u8 {
    Box,
    Ball,
    Cylinder,
    Pill
};

// How many kinds of areas there are.
constexpr std::size_t kAreaKinds = 4;

// One object: a change of object `number` of the base map, or a copy of it.
struct Object {
    u16 number = 0;
    u16 source = 0;              // The object it takes its class and settings from.
    s16 group = -1;              // Its group, or -1.
    std::array<f32, 3> place{};  // Where it stands.
    std::array<f32, 3> turn{};   // Its angles, in radians.
    f32 scale = 1.0f;            // Above 0.
    s32 draw_distance = 0;       // As the level data keeps it.
    s32 update_distance = 0;     // As the level data keeps it.
    s32 light = 0;               // Its light set.
    std::array<u8, 3> colour{};  // Red, green and blue.
};

// The changes of the base map's objects.
struct Objects {
    u16 base_count = 0;           // How many objects the base map must have.
    std::vector<u16> deleted;     // Rising.
    std::vector<Object> changed;  // By rising number, none of them deleted.
    std::vector<Object> added;    // Each a copy of object `number`.
};

// One area: a change of area `number` of its kind, or a copy of it (kNoArea: of none).
struct Area {
    AreaKind kind = AreaKind::Box;
    u16 number = 0;
    std::array<f32, 9> axes{};    // The three axes, one after another.
    std::array<f32, 3> centre{};  // Its middle.
};

// The changes of the base map's areas.
struct Areas {
    std::vector<Area> changed;  // By rising kind and number.
    std::vector<Area> added;    // Each gets the next number of its kind.
};

// The sky's and the fog's colours and distances, and the height players die at.
struct Settings {
    std::array<u8, 3> background{};  // Red, green and blue.
    std::array<u8, 3> fog{};         // Red, green and blue.
    std::array<f32, 5> values{};     // Fog near, far, near and far strength, death height.
};

// How a step of the collision block gets its bytes.
enum class StepKind : u8 {
    Own,   // From the file.
    Copy,  // From the base map's block.
    Zeros
};

// One step of the collision block.
struct Step {
    StepKind kind = StepKind::Zeros;
    u32 length = 0;  // How many bytes it makes, never 0.
    u32 from = 0;    // Copy: the offset in the base block. Own: in Collision::own.
};

// The collision block, as steps over the base map's.
struct Collision {
    disc::Sha256Digest digest{};  // Of the result.
    u32 size = 0;                 // Of the result; the steps add up to it.
    std::vector<Step> steps;
    std::vector<u8> own;  // The maker's bytes, one step's after another's.
};

// One of the map's own pictures.
struct Picture {
    u16 width = 0;           // A power of two, 8 to 512.
    u16 height = 0;          // A power of two, 8 to 512.
    std::vector<u8> pixels;  // RGBA, rows from the top.
};

// How a part of the ground looks.
struct Material {
    u16 picture = 0;           // A picture of the base ground, or kOwnPicture and an own one's.
    bool hold_across = false;  // Holds the picture's edge across instead of repeating it.
    bool hold_down = false;    // The same down.
};

// One point of the maker's own ground.
struct Point {
    std::array<f32, 3> place{};
    std::array<f32, 2> picture_place{};
    std::array<u8, 4> colour{};  // 128 is 1.0, in all four.
};

// Triangles of the base ground, one after another.
struct Run {
    u32 first = 0;
    u32 count = 0;  // Never 0.
};

// One part of a piece of ground with one material.
struct Draw {
    u16 piece = 0;  // Pieces rise through the draws.
    u16 material = 0;
    std::vector<Run> runs;                      // Its triangles of the base ground.
    std::vector<std::array<u32, 3>> triangles;  // Its own: points, or kBaseCorner and a corner.
};

// The ground the players see.
struct Ground {
    disc::Sha256Digest base_digest{};  // Of the base ground's corners.
    std::vector<Picture> pictures;
    std::vector<Material> materials;
    std::vector<Point> points;
    std::vector<Draw> draws;
};

// One building or plant: a change of instance `number` of the base map, or a copy of it.
struct Instance {
    u16 number = 0;
    std::array<f32, 12> matrix{};  // The three axes, then the place.
};

// The changes of the base map's buildings or plants.
struct Instances {
    u16 base_count = 0;             // How many the base map must have.
    std::vector<u16> removed;       // Rising.
    std::vector<Instance> changed;  // By rising number, none of them removed.
    std::vector<Instance> added;
};

// A menu picture: 256 RGBA colours, then a byte for each pixel.
struct MenuPicture {
    std::vector<u8> palette;
    std::vector<u8> pixels;
};

// What a map file holds. A part that is not there stays the base map's.
struct MapFile {
    int base = kFirstBase;
    std::string name;
    std::string maker;
    std::optional<Objects> objects;
    std::optional<Areas> areas;
    std::vector<u16> spawns;  // Numbers of boxes; empty when the base map's stay.
    std::optional<Settings> settings;
    std::optional<Collision> collision;
    std::optional<Ground> ground;
    std::optional<Instances> ties;
    std::optional<Instances> shrubs;
    std::optional<MenuPicture> photo;
    std::optional<MenuPicture> plan;
};

// Reads the map file `bytes`. The error says in plain words what is wrong with it.
[[nodiscard]] Result<MapFile> read_map(ByteView bytes);

}  // namespace openrac::assets::online_map
