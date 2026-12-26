// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Size Matters' frame for the window (openrac/frame.h): its meshes as world strips, and its 2D around them. A mesh is
// read once, kept as long as its bytes stay the same, and lit and placed in the world for every frame. What is drawn
// one after the other with the same material becomes one strip. All goes to the window together, when the game has
// drawn everything: a frame of the game can take more than one of the window's ticks to build.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <exception>
#include <unordered_map>
#include <vector>

#include "assets/geometry/rac5_mesh.h"
#include "assets/geometry/rac5_shading.h"
#include "common/log.h"
#include "draw.h"
#include "openrac/frame.h"
#include "openrac/game_host.h"

// A strip's fog as this game has it: base plus slope over the depth, where the window's own is a line over the depth.
// A renderer without it draws these meshes without fog (../../DRAWING.md).
#ifdef OPENRAC_STRIP_FOG_INVERSE
#define RAC5_FOG_BY_DEPTH (OPENRAC_STRIP_FOG | OPENRAC_STRIP_FOG_INVERSE)
#else
#define RAC5_FOG_BY_DEPTH 0u
#endif

namespace {

using openrac::assets::ByteView;
using openrac::assets::f32;
using openrac::assets::u32;
using openrac::assets::u64;
using openrac::assets::u8;
using openrac::assets::rac5::Matrix;
using openrac::assets::rac5::MeshKind;
using openrac::assets::rac5::MeshPacket;
using openrac::assets::rac5::MeshState;
using openrac::assets::rac5::PointLight;
using openrac::assets::rac5::ShadedVertex;
using openrac::assets::rac5::Vector3;
using openrac::assets::rac5::Vector4;

// The layers of a world that the window knows; the game's meshes stand for all of them.
constexpr unsigned kAllLayers = 0x3F;

// How fog reaches a strip.
enum class Fog {
    None,
    Even,    // the same all over: characters and plants
    ByDepth  // at every vertex
};

// What the vertices of one strip share.
struct Look {
    openrac_material material{};
    openrac_game_ui_image image{};
    Fog fog = Fog::None;
    f32 fog_base = 0.0f;
    f32 fog_slope = 0.0f;
    u32 fog_colour = 0;
};

// Whether two strips can be one. Both records are plain numbers, set from zero.
bool same_look(const Look& a, const Look& b) {
    return std::memcmp(&a.material, &b.material, sizeof(a.material)) == 0
           && std::memcmp(&a.image, &b.image, sizeof(a.image)) == 0 && a.fog == b.fog
           && a.fog_base == b.fog_base && a.fog_slope == b.fog_slope
           && a.fog_colour == b.fog_colour;
}

// A strip under construction.
struct Strip {
    Look look;
    std::vector<f32> positions;
    std::vector<f32> coordinates;
    std::vector<u32> colours;
};

// A vertex on its way into a strip.
struct Vertex {
    std::array<f32, 3> position{};
    std::array<f32, 2> coordinates{};
    u32 colour = 0;
};

// The camera of a frame.
struct Camera {
    f32 view[4][4];
    f32 projection[4][4];
};

// What one player sees: the camera, the part of the screen (in the game's pixels, from the top left), and the world.
struct View {
    Camera camera{};
    openrac_frame_viewport place{};
    std::vector<Strip> strips;
};

// A block of geometry that was read, and the bytes it was read from.
struct Block {
    u64 content = 0;
    std::vector<MeshPacket> packets;
};

// The game draws from one thread; nothing here is shared with the window's.
struct Frames {
    // One but in the levels for two players.
    std::vector<View> views;
    std::size_t view = 0;  // the one that is drawn now
    // The world is one layer for the window: 2D goes under all of it or over it.
    std::vector<openrac_game_ui_item> under;
    std::vector<openrac_game_ui_item> over;
    std::unordered_map<u64, Block> blocks;
    // The camera that the window asks for: of the view that is handed over, and after that of the last frame.
    Camera shown{};
    bool has_shown = false;
    int said = 0;  // how many faults were reported
};

Frames& frames() {
    static Frames all;
    return all;
}

// Reports a mesh that is left out, a few times a run.
void report(const char* why, gaddr at) {
    constexpr int kMostReports = 8;

    if (frames().said++ < kMostReports) {
        openrac::log::warn("rac5: the mesh at {:#x} is not drawn: {}", at, why);
    }
}

// A number for the bytes at `data`, a word of eight at a time.
u64 content_of(ByteView data) {
    u64 hash = 0xCBF29CE484222325ull;

    for (std::size_t at = 0; at + 8 <= data.size(); at += 8) {
        u64 word = 0;

        std::memcpy(&word, data.data() + at, sizeof(word));
        hash = (hash ^ word) * 0x100000001B3ull;
        hash ^= hash >> 29;
    }

    return hash;
}

// The mesh of `kind` in the `bytes` at `data`. A level's data stays where it is, but another level's can come to
// the same place, and some meshes change shape.
const std::vector<MeshPacket>& mesh_at(MeshKind kind, gaddr data, u32 bytes) {
    const ByteView view(static_cast<const u8*>(G(data)), bytes);
    const u64 content = content_of(view);
    Block& block = frames().blocks[u64{data} << 32 | u64{bytes} << 2 | static_cast<u64>(kind)];

    // Read the first time, and when it is not the same any more.
    if (block.packets.empty() || block.content != content) {
        block.packets = openrac::assets::rac5::read_mesh(kind, view);
        block.content = content;
    }

    return block.packets;
}

Matrix matrix_of(const f32 (&m)[4][4]) {
    Matrix out{};

    for (std::size_t c = 0; c < 4; c++) {
        out[c] = {m[c][0], m[c][1], m[c][2], m[c][3]};
    }

    return out;
}

Vector3 three(const f32 (&row)[4]) {
    return {row[0], row[1], row[2]};
}

Vector4 four(const f32 (&row)[4]) {
    return {row[0], row[1], row[2], row[3]};
}

// The game's state for the shading, with the camera left out: the window has its own.
MeshState shading_of(const rac5_draw_state& draw, MeshKind kind) {
    MeshState state;
    const Matrix unit{
        Vector4{1, 0, 0, 0}, Vector4{0, 1, 0, 0}, Vector4{0, 0, 1, 0}, Vector4{0, 0, 0, 1}
    };

    state.world = matrix_of(draw.world);
    state.view = state.projection = state.screen = unit;
    state.normal_scale = draw.normal_scale[0];

    // A plant's texture is never moved.
    if (kind != MeshKind::Shrub) {
        state.uv_scale = {draw.uv[0], draw.uv[1]};
        state.uv_offset = {draw.uv[2], draw.uv[3]};
    }

    if (kind == MeshKind::Static) {
        const f32(&point)[4] = draw.light[RAC5_LIGHT_POINT];
        const f32(&colour)[4] = draw.light[RAC5_LIGHT_POINT_COLOUR];

        state.point_light = PointLight{three(point), point[3], three(colour)};
        state.position_scale = colour[3];
        state.tint = four(draw.light[RAC5_LIGHT_AMBIENT]);

        return state;
    }

    // The three lights, by axis and by colour.
    for (std::size_t i = 0; i < 3; i++) {
        state.light_directions[i] = three(draw.light[RAC5_LIGHT_DIRECTIONS + i]);
        state.light_colours[i] = three(draw.light[RAC5_LIGHT_COLOURS + i]);
    }

    state.ambient = four(draw.light[RAC5_LIGHT_AMBIENT]);
    state.added = three(draw.added);
    state.tint = four(draw.tint);

    // Only characters have bones.
    if (kind == MeshKind::Skinned) {
        for (std::size_t bone = 0; bone < state.bones.size(); bone++) {
            state.bones[bone].matrix = matrix_of(draw.bones[bone].matrix);
            state.bones[bone].inverse_scale = three(draw.bones[bone].inverse_scale);
        }

        state.several_bones = draw.one_bone == 0;
    }

    return state;
}

// How far before the camera the origin of the mesh is.
f32 depth_of_origin(const rac5_draw_state& draw) {
    std::array<f32, 4> seen{};

    // The world matrix's last column is the origin.
    for (std::size_t r = 0; r < 4; r++) {
        for (std::size_t c = 0; c < 4; c++) {
            seen[r] += draw.view[c][r] * draw.world[3][c];
        }
    }

    f32 depth = 0.0f;

    for (std::size_t c = 0; c < 4; c++) {
        depth += draw.projection[c][3] * seen[c];
    }

    return depth;
}

// The look of a packet drawn with `draw`.
Look look_of(const rac5_draw_state& draw, bool textured, bool blended, bool fogged, bool even_fog) {
    Look look;

    look.material = rac5_draw_material(&draw, textured ? 1 : 0, blended ? 1 : 0);

    if (textured) {
        look.image = draw.image;
    }

    // The window has no fog without a texture, nor does the game.
    if (!fogged || !textured) {
        return look;
    }

    // All of the colour is left at every depth: no fog. In a level without one it begins and ends at the same depth, and
    // the game, which divides by the difference, has the console's largest number here, which a graphics card cannot
    // count with.
    if (draw.fog_base >= 255.0f && draw.fog_slope >= 0.0f) {
        return look;
    }

    look.fog = Fog::ByDepth;
    look.fog_base = draw.fog_base;
    look.fog_slope = draw.fog_slope;
    look.fog_colour = draw.fog_colour;

    if (even_fog) {
        const f32 depth = depth_of_origin(draw);
        const f32 part = depth != 0.0f ? draw.fog_base + draw.fog_slope / depth : 255.0f;

        look.fog = Fog::Even;
        look.fog_base = std::floor(std::clamp(part, 0.0f, 255.0f));
        look.fog_slope = 0.0f;
    }

    return look;
}

// The strip that `count` more vertices with `look` go to, in the view that is drawn now.
Strip& strip_for(const Look& look, std::size_t count) {
    std::vector<Strip>& strips = frames().views[frames().view].strips;

    // Up to three more join it to what is there.
    if (strips.empty() || !same_look(strips.back().look, look)
        || strips.back().colours.size() + count + 3 > OPENRAC_STRIP_MOST_VERTICES) {
        strips.emplace_back().look = look;
    }

    return strips.back();
}

void append(Strip& strip, const Vertex& vertex) {
    strip.positions.insert(strip.positions.end(), vertex.position.begin(), vertex.position.end());
    strip.coordinates
        .insert(strip.coordinates.end(), vertex.coordinates.begin(), vertex.coordinates.end());
    strip.colours.push_back(vertex.colour);
}

// Appends `vertices`, a strip of their own, to `strip`: triangles without area join the two.
void append_strip(Strip& strip, const std::vector<Vertex>& vertices) {
    if (!strip.colours.empty()) {
        const std::size_t last = strip.colours.size() - 1;
        const Vertex end{
            {strip.positions[last * 3],
             strip.positions[last * 3 + 1],
             strip.positions[last * 3 + 2]},
            {strip.coordinates[last * 2], strip.coordinates[last * 2 + 1]},
            strip.colours[last]
        };

        append(strip, end);

        // An even number before the first, so that every triangle keeps its side.
        if (strip.colours.size() % 2 == 0) {
            append(strip, end);
        }

        append(strip, vertices.front());
    }

    for (const Vertex& vertex : vertices) {
        append(strip, vertex);
    }
}

// A colour of four numbers from 0 to 255 as the window has it.
u32 packed(const Vector4& colour) {
    u32 out = 0;

    for (std::size_t c = 0; c < 4; c++) {
        out |= static_cast<u32>(std::clamp(colour[c], 0.0f, 255.0f)) << (8 * c);
    }

    return out;
}

// The part of the screen that the matrix to the chip's pixels fills: its middle and half its size.
openrac_frame_viewport place_of(const f32 (&screen)[4][4]) {
    // The chip's drawing area is around its own middle.
    constexpr f32 kMiddle = 2048.0f;
    const f32 x = screen[3][0] - kMiddle + RAC5_SCREEN_WIDTH / 2.0f;
    const f32 y = screen[3][1] - kMiddle + RAC5_SCREEN_HEIGHT / 2.0f;
    const f32 half_width = std::abs(screen[0][0]);
    const f32 half_height = std::abs(screen[1][1]);

    return {x - half_width, y - half_height, x + half_width, y + half_height};
}

bool same_place(const openrac_frame_viewport& a, const openrac_frame_viewport& b) {
    return a.x0 == b.x0 && a.y0 == b.y0 && a.x1 == b.x1 && a.y1 == b.y1;
}

bool whole_screen(const openrac_frame_viewport& place) {
    return same_place(place, {0.0f, 0.0f, RAC5_SCREEN_WIDTH, RAC5_SCREEN_HEIGHT});
}

// Whether what is drawn now is for the players' picture; if so, frames().view is its view. The first such mesh in a
// part of the screen gives that view its camera; what is drawn there with another one is left out.
bool on_screen(const rac5_draw_state& draw) {
    Frames& all = frames();

    if (draw.target_width != RAC5_SCREEN_WIDTH) {
        return false;
    }

    const openrac_frame_viewport place = place_of(draw.screen);

    for (all.view = 0; all.view < all.views.size(); all.view++) {
        const View& view = all.views[all.view];

        if (same_place(view.place, place)) {
            return std::memcmp(view.camera.view, draw.view, sizeof(draw.view)) == 0
                   && std::memcmp(view.camera.projection, draw.projection, sizeof(draw.projection))
                          == 0;
        }
    }

    // A second view only beside the first, not over it.
    if (all.views.size() == OPENRAC_FRAME_VIEWS
        || (!all.views.empty() && (whole_screen(place) || whole_screen(all.views.front().place)))) {
        return false;
    }

    View& view = all.views.emplace_back();

    std::memcpy(view.camera.view, draw.view, sizeof(draw.view));
    std::memcpy(view.camera.projection, draw.projection, sizeof(draw.projection));
    view.place = place;

    return true;
}

// Lights and places the packets of a block, and puts them into the frame.
void draw_packets(
    const rac5_draw_state& draw, MeshKind kind, const std::vector<MeshPacket>& packets
) {
    const MeshState state = shading_of(draw, kind);
    const bool even_fog = kind == MeshKind::Skinned || kind == MeshKind::Shrub;
    std::vector<Vertex> vertices;

    for (const MeshPacket& packet : packets) {
        // Two make no triangle.
        if (packet.vertices.size() < 3) {
            continue;
        }

        vertices.clear();

        for (const auto& from : packet.vertices) {
            const ShadedVertex shaded = openrac::assets::rac5::shade_mesh_vertex(kind, state, from);

            vertices.push_back(
                {{shaded.position[0], shaded.position[1], shaded.position[2]},
                 {shaded.uv[0], shaded.uv[1]},
                 packed(shaded.colour)}
            );
        }

        const Look look = look_of(draw, packet.textured, packet.blended, packet.fogged, even_fog);
        append_strip(strip_for(look, vertices.size()), vertices);
    }
}

// Hands one strip to the window.
void hand_over(const Strip& strip) {
    openrac_frame_strip_desc out{};

    out.count = static_cast<u32>(strip.colours.size());
    out.position = strip.positions.data();
    out.st = strip.coordinates.data();
    out.rgba = strip.colours.data();
    out.material = strip.look.material;
    out.image = strip.look.image;
    out.fog_colour = strip.look.fog_colour;
    out.fog[0] = strip.look.fog_slope;
    out.fog[1] = strip.look.fog_base;
    out.fog[2] = 0.0f;
    out.fog[3] = 255.0f;

    if (strip.look.fog != Fog::None) {
        out.flags |= strip.look.fog == Fog::Even ? OPENRAC_STRIP_FOG : RAC5_FOG_BY_DEPTH;
    }

    (void)openrac_frame_strip(&out);
}

// Hands the world of `view` to the window: player `player`'s part of a split screen, or the whole when it is less than 0.
void hand_over(const View& view, int player) {
    // What rac5_draw_camera answers when the window asks for the view's.
    frames().shown = view.camera;

    if (player >= 0) {
        openrac_frame_view_begin(player, &view.place);
    }

    openrac_frame_world(kAllLayers);

    for (const Strip& strip : view.strips) {
        hand_over(strip);
    }

    if (player >= 0) {
        openrac_frame_view_end();
    }
}

// Hands 2D to the window, in the place that it has over a film when the frame is one's.
void hand_over(const std::vector<openrac_game_ui_item>& items, bool in_film) {
    for (const openrac_game_ui_item& item : items) {
        openrac_game_ui_item placed = item;

        if (in_film) {
            rac5_film_place(&placed);
        }

        (void)openrac_frame_ui_item(&placed);
    }
}

}  // namespace

void rac5_draw_mesh(gaddr data, uint32_t bytes) {
    // TODO: a texture projected on a mesh (the characters' shadows) has a third coordinate, which strips lack.
    if (rac5_draw.mesh == RAC5_MESH_NONE || rac5_draw.projected != 0 || bytes == 0
        || !rac5_draw_native() || !on_screen(rac5_draw)) {
        return;
    }

    const auto kind = static_cast<MeshKind>(rac5_draw.mesh);

    // Host C called this: no exception may leave it.
    try {
        draw_packets(rac5_draw, kind, mesh_at(kind, data, bytes));
    } catch (const std::exception& fault) {
        report(fault.what(), data);
    }
}

void rac5_draw_particles(
    const rac5_particle_vertex* vertices,
    int count,
    int shape,
    const float colour[4],
    int smooth,
    int textured,
    int blended
) {
    if (count < 3 || !on_screen(rac5_draw)) {
        return;
    }

    const f32(&world)[4][4] = rac5_draw.world;
    std::vector<Vertex> placed;

    for (int i = 0; i < count; i++) {
        const rac5_particle_vertex& from = vertices[i];
        Vertex to;
        Vector4 lit{};

        for (std::size_t r = 0; r < 3; r++) {
            to.position[r] = world[0][r] * from.position[0] + world[1][r] * from.position[1]
                             + world[2][r] * from.position[2] + world[3][r] * from.position[3];
        }

        for (std::size_t c = 0; c < 2; c++) {
            to.coordinates[c] = from.uv[c] * rac5_draw.uv[c] + rac5_draw.uv[c + 2];
        }

        for (std::size_t c = 0; c < 4; c++) {
            lit[c] = from.colour[c] * colour[c];
        }

        to.colour = packed(lit);
        placed.push_back(to);
    }

    const Look look = look_of(rac5_draw, textured != 0, blended != 0, false, false);

    // A smooth strip goes as it is.
    if (shape == RAC5_STRIP && smooth != 0) {
        append_strip(strip_for(look, placed.size()), placed);
        return;
    }

    const int triangles = shape == RAC5_TRIANGLES ? count / 3 : count - 2;

    // The rest, triangle by triangle: a flat one has the colour of its last vertex.
    for (int i = 0; i < triangles; i++) {
        const int first = shape == RAC5_TRIANGLES ? i * 3 : shape == RAC5_FAN ? 0 : i;
        const int second = shape == RAC5_TRIANGLES ? first + 1 : i + 1;
        std::vector<Vertex> triangle{
            placed[static_cast<std::size_t>(first)],
            placed[static_cast<std::size_t>(second)],
            placed[static_cast<std::size_t>(second) + 1]
        };

        if (smooth == 0) {
            triangle[0].colour = triangle[1].colour = triangle[2].colour;
        }

        append_strip(strip_for(look, triangle.size()), triangle);
    }
}

void rac5_draw_item(const openrac_game_ui_item* item, int behind) {
    Frames& all = frames();

    // TODO: 2D between two parts of the world goes over both.
    const bool world_begun =
        std::ranges::any_of(all.views, [](const View& view) { return !view.strips.empty(); });

    (behind != 0 || !world_begun ? all.under : all.over).push_back(*item);
}

void rac5_draw_frame_done(void) {
    Frames& all = frames();

    std::erase_if(all.views, [](const View& view) { return view.strips.empty(); });
    all.has_shown = !all.views.empty();
    openrac_frame_screen(RAC5_SCREEN_WIDTH, RAC5_SCREEN_HEIGHT);

    // A film's frame has its picture and 2D, no world.
    const bool in_film = rac5_film_begin() != 0;

    hand_over(all.under, in_film);

    if (!all.views.empty()) {
        const bool split = !whole_screen(all.views.front().place);

        // The window takes the frame's camera here, and each view's of a split screen with its world.
        all.shown = all.views.front().camera;
        openrac_game_draw(kAllLayers);

        for (std::size_t player = 0; player < all.views.size(); player++) {
            hand_over(all.views[player], split ? static_cast<int>(player) : -1);
        }
    }

    hand_over(all.over, in_film);

    if (in_film) {
        rac5_film_end();
    }

    rac5_draw_frame_dropped();
}

void rac5_draw_frame_dropped(void) {
    Frames& all = frames();

    all.under.clear();
    all.over.clear();
    all.views.clear();
}

int rac5_draw_camera(float view[4][4], float projection[4][4]) {
    const Frames& all = frames();

    if (!all.has_shown) {
        return 0;
    }

    std::memcpy(view, all.shown.view, sizeof(all.shown.view));
    std::memcpy(projection, all.shown.projection, sizeof(all.shown.projection));

    return 1;
}
