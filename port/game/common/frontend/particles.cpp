// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The game's particles and sky sprites, read from its records and made into quads.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "common/stats.h"
#include "frontend.h"
#include "game/common/frontend/draw_coverage.h"
#include "game/common/frontend/effects_dump.h"
#include "game/common/frontend/energy_effects.h"
#include "game/common/frontend/geometry.h"
#include "game/common/frontend/state.h"
#include "game/common/mods.h"
#include "game/common/particle_texture_cache.h"
#include "openrac/guest.h"
#include "polaris/assets/textures/interface_run.h"
#include "polaris/assets/textures/pcsx2_pack.h"
#include "polaris/assets/textures/texture.h"
#include "polaris/assets/textures/texture_pack.h"
#include "polaris/assets/textures/texture_pool.h"
#include "polaris/core/renderer.h"
#include "polaris/enhanced/renderer/atmosphere.h"
#include "polaris/features/direct/direct.h"

namespace openrac::frontend {

namespace {

// A PCSX2 pack's picture of an effect's or a particle's indexed texture of `image`'s size, drawn
// in place of the image (TexturePool::set_drawn), which keeps the game's texels. Read in the
// background: empty, with `pending` set, until it is ready (pcsx2_pack::find_drawn).
renderer::pcsx2_pack::Picture pcsx2_picture(
    const renderer::Rgba8Image& image,
    std::span<const std::uint8_t> indices,
    std::span<const std::uint32_t> palette,
    bool& pending
) {
    const auto tex0 = renderer::pcsx2_pack::indexed8_tex0(image.width, image.height, false);

    // A size PCSX2 never names, or no pack.
    if (!tex0) {
        return {};
    }

    return renderer::pcsx2_pack::find_drawn(
        *tex0, indices, palette, renderer::AlphaScale::Gs, &pending
    );
}

// The packs' picture of an effect's or a particle's texture `image` (indexed by `indices` and
// `palette`), looked up as make_effect_texture and make_particle_texture do: a texture pack's wins
// and replaces the image (`replaced`); else a PCSX2 pack's, returned to draw in its place. Pictures
// not read yet are read in the background: `waiting` is set, and the original is drawn until then.
renderer::pcsx2_pack::Picture pack_picture(
    renderer::Rgba8Image& image,
    std::span<const std::uint8_t> indices,
    std::span<const std::uint32_t> palette,
    renderer::texture_pack::Replacement& replaced,
    bool& waiting
) {
    // A texture pack's picture wins; one still being read is waited for, not a PCSX2 pack's.
    if (renderer::texture_pack::replace(image, {.later = true}, &replaced) || replaced.queued) {
        waiting = replaced.queued;
        return {};
    }

    bool pending = false;
    auto picture = pcsx2_picture(image, indices, palette, pending);

    waiting = pending && !picture;

    return picture;
}

// Forgets, kRemakesPerFrame a frame at most, the textures of `made` listed in `waits` once a
// pack's picture has arrived since the last check: the next use makes each again, with its picture
// if it is there, else listed again.
void forget_arrived(
    State::PackWaits& waits, std::unordered_map<std::uint64_t, std::uint32_t>& made
) {
    // Each texture made again is a picture's upload to the GPU: a few a frame.
    constexpr int kRemakesPerFrame = 4;
    const std::uint64_t ready = renderer::pcsx2_pack::ready_version();
    const std::uint64_t kept = renderer::texture_pack::kept_version();

    // Pictures arrived since the last check: every texture waiting then is made again.
    if (ready != waits.pcsx2_version || kept != waits.kept_version) {
        waits.pcsx2_version = ready;
        waits.kept_version = kept;
        waits.to_check = waits.ids.size();
    }

    // The oldest first.
    for (int remade = 0; remade < kRemakesPerFrame && waits.to_check > 0; ++remade) {
        --waits.to_check;
        made.erase(waits.ids.front());
        waits.ids.erase(waits.ids.begin());
    }
}

// Whether the sky's sprites go with the world's effects, over every shell (a reference switch).
bool sky_sprite_order_off() {
    static const bool& off = stats::probe(
        "OPENRAC_SKY_SPRITE_ORDER_OFF",
        "Reference: the sky's sprites drawn with the world's effects, over every sky shell"
    );

    return off;
}

}  // namespace

float picture_wider() {
    // No window yet: the game's own shape.
    if (!g || !g->window) {
        return 1.0f;
    }

    int window_width = 0;
    int window_height = 0;

    g->window->drawable_size(window_width, window_height);
    const float aspect = picture_aspect(window_width, window_height);
    const Box box = picture_box(window_width, window_height);

    // As render() widens the frame's horizontal tangent: 1 / picture_scale.
    if (aspect <= kTvAspect || box.width <= 0 || box.height <= 0) {
        return 1.0f;
    }

    return std::max(
        1.0f, static_cast<float>(box.width) / (kTvAspect * static_cast<float>(box.height))
    );
}

void sky_sprite(const std::uint8_t* record, std::uint64_t tex0) {
    // A sky sprite record is 0x20 bytes (assumed).
    std::array<std::uint8_t, 0x20> r;

    // The shells drawn before the tick's first sprite lie under the sprites: the levels' sky code
    // draws its first shells, then SkySpriteProc, then the rest (skyfunc.c, SkyLevelGeneric).
    if (g->sky_sprites.empty() && !sky_sprite_order_off()) {
        g->sky_shells_under_sprites = g->sky_shell_mask;
    }

    std::memcpy(r.data(), record, r.size());
    g->sky_sprites.emplace_back(r, tex0);
}

namespace {

// What a sky sprite is drawn against: the camera's position and axes, and the tangent of half
// its vertical field of view.
struct SkyView {
    std::array<float, 3> cam;    // The camera's position.
    std::array<float, 3> fwd;    // The view's forward axis.
    std::array<float, 3> right;  // The view's right axis.
    std::array<float, 3> down;   // The view's down axis.
    float tan_y;                 // The tangent of half the vertical field of view.
};

// The state the particle program draws with in blend `blend`, a record's byte: bilinear, held at the
// image's edges, no test but the world's depth and no depth written.
renderer::EffectState particle_state(std::uint8_t blend) {
    renderer::EffectState state;

    state.blend = renderer::blend_from_gs(renderer::gs::Alpha::decode(blend));
    state.linear_mag = true;
    state.linear_min = true;
    state.repeat_s = false;
    state.repeat_t = false;

    return state;
}

// Sets sky sprite quad `q`'s colour `rgba` on every corner, its texture coordinates, and the sky
// texture and blend record `r` names.
void set_sky_sprite_look(
    renderer::EffectQuad& q, const std::array<std::uint8_t, 0x20>& r, std::uint32_t rgba
) {
    // One colour on every corner.
    for (std::uint32_t& col : q.rgba) {
        col = rgba;
    }

    const float st[4][2] = {{0, 0}, {1, 0}, {0, 1}, {1, 1}};
    std::memcpy(q.st, st, sizeof(st));
    // The record's byte 2 names the sky texture, byte 3 the blend (assumed).
    q.key = kSkyTextureKey + r[2];
    q.state = particle_state(r[3]);
    q.sky = !sky_sprite_order_off();
}

// The quad of sky sprite record `r` as seen in `view`; none for a sprite with no direction,
// behind the eye, or of no real size.
std::optional<renderer::EffectQuad> sky_sprite_quad(
    const SkyView& view, const std::array<std::uint8_t, 0x20>& r
) {
    // How far out the sprites are drawn, in game units, inside the far plane.
    constexpr float kSkyDistance = 1900.0f;
    float pos[3];
    float theta = 0.0f;
    float size = 0.0f;
    std::uint32_t rgba = 0;

    // The record: colour at +4, rotation at +8, direction at +0x10, size at +0x1C (ReRAC's
    // sky_stars.rs).
    std::memcpy(pos, r.data() + 0x10, 12);
    std::memcpy(&theta, r.data() + 8, 4);
    std::memcpy(&size, r.data() + 0x1C, 4);
    std::memcpy(&rgba, r.data() + 4, 4);
    const float len = std::sqrt(pos[0] * pos[0] + pos[1] * pos[1] + pos[2] * pos[2]);
    const float z = pos[0] * view.fwd[0] + pos[1] * view.fwd[1] + pos[2] * view.fwd[2];

    // A sprite with no direction, behind the eye, or of no real size is not drawn.
    if (!(len > 0.0f) || !(z > 0.0f) || !std::isfinite(size)) {
        return std::nullopt;
    }

    const float k = kSkyDistance / len;
    // The half-diagonal in world units at that distance (ReRAC's sky_stars.rs).
    const float h = 4.0f * size * view.tan_y * k;
    const float c = std::cos(theta);
    const float s = std::sin(theta);
    renderer::EffectQuad q{};
    float centre[3];
    float a[3];
    float b[3];

    // The centre and the two half-diagonals; 1.0625 stretches the height as the game's pixels
    // do (assumed).
    for (int i = 0; i < 3; ++i) {
        centre[i] = view.cam[i] + pos[i] * k;
        a[i] = (c * view.right[i] + 1.0625f * s * view.down[i]) * h;
        b[i] = (-s * view.right[i] + 1.0625f * c * view.down[i]) * h;
    }

    // The four corners, in the order the effect quads take them.
    for (int i = 0; i < 3; ++i) {
        q.corner[0][i] = centre[i] + a[i];
        q.corner[1][i] = centre[i] + b[i];
        q.corner[2][i] = centre[i] - b[i];
        q.corner[3][i] = centre[i] - a[i];
    }

    set_sky_sprite_look(q, r, rgba);

    return q;
}

}  // namespace

// The sky sprites as effect quads, as SkySpriteProc draws them with the particle program (ReRAC's
// sky_stars.rs; ISC License, Copyright (c) 2026 ReRAC contributors): around the eye, facing it,
// the half-diagonal size * 832 / depth frame-buffer pixels, turned by the rotation, additive. Drawn
// far out along their direction (kSkyDistance, inside the far plane) and scaled to match, between
// the sky's shells as the game draws them (EffectPart::Sky), so the world goes over them.
void sky_sprite_quads(const host::GameState& state) {
    // A state with no field of view takes tan 0.476 (about 51 degrees in all) (assumed).
    const SkyView view{
        state.camera_position,
        state.forward,
        {-state.left[0], -state.left[1], -state.left[2]},
        {-state.up[0], -state.up[1], -state.up[2]},
        state.tan_half_fov_y > 0.0f ? state.tan_half_fov_y : 0.476f
    };
    std::vector<renderer::EffectQuad> quads;

    quads.reserve(g->sky_sprites.size());

    // Grouped by texture, then by blend.
    std::ranges::stable_sort(g->sky_sprites, {}, [](const auto& sprite) {
        return std::pair{sprite.first[2], sprite.first[3]};
    });

    // Each sprite the game drew this frame becomes one quad; the game's texture word is not used,
    // as the texture is the sky's own.
    for (const auto& sprite : g->sky_sprites) {
        // A sprite that is not drawn adds no quad.
        if (const auto q = sky_sprite_quad(view, sprite.first)) {
            quads.push_back(*q);
        }
    }

    // The sprites go before every other effect.
    g->effects.insert(g->effects.begin(), quads.begin(), quads.end());
    g->sky_sprites.clear();
}

// NOLINTNEXTLINE(readability-function-size): six parameters, declared in frontend.h for game_host.cpp
void particle(
    std::span<const std::uint8_t> ram,
    const std::uint8_t* record,
    std::uint32_t pixels,
    std::uint32_t clut,
    int log2_side,
    std::uint32_t id
) {
    State::Particle p;

    std::memcpy(p.record.data(), record, p.record.size());
    p.id = id;

    // Its record's game address, for a weapon's look on the particles its shots make
    // (mods::particle_look, interface 1.29).
    if (record >= ram.data() && record + p.record.size() <= ram.data() + ram.size()) {
        p.address = static_cast<std::uint32_t>(record - ram.data());
    }

    p.attachment = g->render.profile->particle_attachment(p.record);
    // In game memory: 32 MiB, or more for a level mounted in expanded memory.
    // The size is a power of two, so this mask wraps the address into memory.
    p.pixels = pixels & (openrac_guest_ram_size - 1);
    p.clut = clut & (openrac_guest_ram_size - 1);
    p.log2_side = log2_side;
    g->particles.push_back(p);
}

namespace {

// A particle texture made for the pool (make_particle_texture).
struct MadeParticle {
    renderer::TextureHandle handle = 0;  // Its texture.
    bool waiting = false;                // A pack's picture of it is still being read.
};

// Decodes particle texels `indices` (`side` a side, PSMT8) with the 256-colour CLUT `colours` into
// the renderer's pool, with a texture pack's or a PCSX2 pack's picture of it; `pixels` and `clut`
// are their game addresses, for its name.
MadeParticle make_particle_texture(
    std::span<const std::uint8_t> indices,
    std::span<const std::uint8_t> colours,
    std::size_t side,
    std::uint32_t pixels,
    std::uint32_t clut
) {
    // The palette's alpha as it is; a PSMCT32 CLUT 16 wide, of 256 colours.
    const renderer::gs::Texa texa{0, false, 0x80};
    const std::vector<std::uint32_t> palette = renderer::clut_csm1(colours, 0x00, 16, 256, texa);

    renderer::Rgba8Image image = renderer::convert_t8(
        indices, static_cast<int>(side), static_cast<int>(side), palette, renderer::AlphaScale::Gs
    );
    // An interface texture run notes how it was made (polaris/assets/textures/interface_run.h).
    renderer::interface_run::note_indexed8(
        image, indices, colours, static_cast<int>(side), static_cast<int>(side), texa
    );
    // A texture pack's picture of it (docs/port/TEXTURE_PACKS.md), animated or not, else a PCSX2
    // pack's.
    renderer::texture_pack::Replacement replaced;
    bool waiting = false;
    const auto drawn = pack_picture(image, indices, palette, replaced, waiting);

    const renderer::TextureHandle h = g->render.renderer->textures().add(
        std::move(image),
        renderer::AlphaScale::Gs,
        std::format("particle {:#x}/{:#x}", pixels, clut)
    );

    g->render.renderer->textures().set_replacement(h, std::move(replaced));
    // After set_replacement, which sets the pack's blocks and would clear these.
    g->render.renderer->textures().set_drawn(h, drawn);

    return {h, waiting};
}

// A particle texture's pool key: its PSMT8 pixels, 1 << log2_side a side and its 16 x 16 CSM1 palette (both in game
// memory) decoded to RGBA once, in the chip's alpha units (0x80 = opaque), and placed at a key of its
// own, kept while the renderer lives. Earlier the pixels and palette went through the pool as
// uploads at keys handed out per frame in pool order: a key named one texture this frame and
// another the next, and the conversions the pool kept mixed them up (the nanotech crates' orbs as
// white squares). 0 when the addresses are not in memory.
// Refactor note: effect textures without a source in game memory (effect_quad) still go through
// the pool at their GS blocks.
std::uint32_t particle_texture(
    std::span<const std::uint8_t> ram, std::uint32_t pixels, std::uint32_t clut, int log2_side
) {
    constexpr std::uint32_t kParticleTextureKey = 0x30000;  // past the sky's (kSkyTextureKey)
    const std::size_t side = std::size_t{1} << log2_side;

    // No renderer, or texels or a 256-colour CLUT (1024 bytes) that are not in memory.
    if (!g->render.renderer || pixels == 0 || clut == 0 || pixels + side * side > ram.size()
        || clut + 1024 > ram.size()) {
        return 0;
    }

    // The pool belongs to the renderer it was made for.
    if (g->particle_textures_for
        != g->render.renderer.get()) {  // a new renderer (a level loaded): a new pool
        g->particle_textures.clear();
        g->particle_waits = {};
        g->particle_keys = 0;
        g->particle_textures_for = g->render.renderer.get();
    }

    const std::span<const std::uint8_t> indices = ram.subspan(pixels, side * side);
    const std::span<const std::uint8_t> colours = ram.subspan(clut, 1024);

    // The content's id: the texel hash, and the CLUT's mixed by the golden ratio constant.
    const std::uint64_t id =
        renderer::hash_bytes(indices.data(), indices.size())
        ^ (renderer::hash_bytes(colours.data(), colours.size()) * 0x9E3779B97F4A7C15ull);

    // Content made into a texture before keeps its key.
    if (const auto found = g->particle_textures.find(id); found != g->particle_textures.end()) {
        return found->second;
    }

    const MadeParticle made = make_particle_texture(indices, colours, side, pixels, clut);
    // A key of its own: a texture made again never takes the key of one still drawn.
    const std::uint32_t key = kParticleTextureKey + g->particle_keys++;

    g->render.renderer->textures().place(key, made.handle);
    g->particle_textures.emplace(id, key);

    // A picture still being read: the original is drawn, and the texture is made again later.
    if (made.waiting) {
        g->particle_waits.ids.push_back(id);
    }

    return key;
}

// The update a particle record's type byte picks (GameProfile::particle_updates): its address and
// name, "?" for a game without the table.
std::string particle_update(std::span<const std::uint8_t> ram, unsigned type) {
    const gaddr table = g->render.profile->particle_updates();

    // A game without the table names no update.
    if (table == 0) {
        return "?";
    }

    // One 4-byte pointer per type, in the 32 MB of RAM.
    const gaddr at = (OPENRAC_DATA(table) + 4u * type) & 0x01FFFFFFu;

    // An entry past memory names nothing.
    if (at + 4 > ram.size()) {
        return "?";
    }

    std::uint32_t fn = 0;

    std::memcpy(&fn, ram.data() + at, 4);
    const char* name = openrac_guest_function_name(fn);

    // A function the port has no C for is named as such.
    return std::format("{:#x} {}", fn, name != nullptr ? name : "(no C)");
}

// A particle record's depth along the view, as particle_quads culls and fades it by: z from the
// camera to its position (`centre`; a ribbon's, kind 3, the middle of its two ends), and z and the
// record's near and far in 1/4096 units. Outside near to far it is not drawn.
struct ParticleDepth {
    std::array<float, 3> centre;  // The point the depth is measured at.
    float z;                      // The depth along the view, in game units.
    int z12;                      // The depth in 1/4096 units.
    int near12;                   // The near in 1/4096 units.
    int far12;                    // The far in 1/4096 units.

    // Whether the record lies outside its near to far range.
    [[nodiscard]] bool beyond() const { return z12 <= near12 || z12 >= far12; }
};

// Returns particle record `r`'s depth as seen from `state`'s camera.
ParticleDepth particle_depth(const std::uint8_t* r, const host::GameState& state) {
    // The record's two points at +0x10 and +0x20 (assumed).
    float p1[3];
    float p2[3];

    std::memcpy(p1, r + 0x10, sizeof(p1));
    std::memcpy(p2, r + 0x20, sizeof(p2));
    std::array<float, 3> centre = {p1[0], p1[1], p1[2]};

    // Kind 3 (the low two bits of byte 1) is a ribbon: its centre is the middle of its ends.
    if ((r[1] & 3) == 3) {
        // Each axis of the middle.
        for (int i = 0; i < 3; ++i) {
            centre[i] = (p1[i] + p2[i]) * 0.5f;
        }
    }

    const std::array<float, 3>& cam = state.camera_position;
    const std::array<float, 3>& fwd = state.forward;

    const float z = (centre[0] - cam[0]) * fwd[0] + (centre[1] - cam[1]) * fwd[1]
                    + (centre[2] - cam[2]) * fwd[2];
    // Byte 9: near in its low 4 bits (steps of 1 << 10), far in its high 4 (steps of 1 << 17,
    // at most 0x1F4000) (assumed).
    return {
        centre,
        z,
        static_cast<int>(z * 4096.0f),
        (r[9] & 0xF) << 10,
        std::min((r[9] >> 4) << 17, 0x1F4000)
    };
}

// The frame's particles counted by the record's type byte, one count per value: all of them,
// and those particle_quads leaves out.
struct ParticleCounts {
    std::array<int, 256> all{};  // Every particle of the type.
    // Per type, those particle_quads leaves out: lines (kind 2) that are not drawn here, those
    // without a texture, and those outside the record's near and far depth.
    std::array<int, 256> lines{};
    std::array<int, 256> untextured{};
    std::array<int, 256> beyond{};
};

// Counts particle `p` for its type in `counts`, and why particle_quads would leave it out, as
// seen from `state`'s camera.
void count_particle(
    ParticleCounts& counts, const State::Particle& p, const host::GameState& state
) {
    const std::uint8_t* r = p.record.data();

    ++counts.all[r[0]];

    // Byte 0 is the type, the low two bits of byte 1 the kind; kind 2 is a line.
    if ((r[1] & 3) == 2) {
        ++counts.lines[r[0]];
    } else if (p.pixels == 0 || p.clut == 0) {
        // A record with no texels or no CLUT has no texture to draw.
        ++counts.untextured[r[0]];
    } else if (particle_depth(r, state).beyond()) {
        // Outside its own near and far it is culled.
        ++counts.beyond[r[0]];
    }
}

// Returns the first moby of class 0 in `state`, Ratchet (assumed), or null.
const host::LiveMoby* first_hero(const host::GameState& state) {
    // The first moby of class 0 is Ratchet (assumed).
    for (const host::LiveMoby& m : state.mobys) {
        // Class 0 is the hero's.
        if (m.class_id == 0) {
            return &m;
        }
    }

    return nullptr;
}

// Whether particle record `r`'s position lies within 6 units of `hero`.
bool near_hero(const std::uint8_t* r, const host::LiveMoby& hero) {
    // How near Ratchet a record must be to be listed whole, in game units.
    constexpr float kNear = 6.0f;
    float pos[3];

    // The record's position at +0x10, against the translation of Ratchet's matrix.
    std::memcpy(pos, r + 0x10, sizeof(pos));
    const float dx = pos[0] - hero.matrix[12];
    const float dy = pos[1] - hero.matrix[13];
    const float dz = pos[2] - hero.matrix[14];

    return dx * dx + dy * dy + dz * dz < kNear * kNear;
}

// Returns particle `p` as a JSON object, its record whole in hex, after a comma unless it is the
// first one `listed`.
std::string record_entry(const State::Particle& p, int listed) {
    const std::uint8_t* r = p.record.data();
    std::string hex;

    // The whole record, two hex digits a byte.
    for (std::size_t i = 0; i < p.record.size(); ++i) {
        hex += std::format("{:02x}", r[i]);
    }

    // A comma before every entry but the first.
    return std::format(
        "{}{{\"type\":{},\"pixels\":\"{:x}\",\"clut\":\"{:x}\",\"record\":\"{}\"}}",
        listed ? "," : "",
        r[0],
        p.pixels,
        p.clut,
        hex
    );
}

// Returns `counts` as JSON objects, one per type that has particles, each with the update its
// type byte picks in `ram`.
std::string type_entries(std::span<const std::uint8_t> ram, const ParticleCounts& counts) {
    std::string out;
    bool first = true;

    // One entry per type that has particles this frame.
    for (unsigned t = 0; t < counts.all.size(); ++t) {
        // A type with no particles is left out.
        if (counts.all[t] == 0) {
            continue;
        }

        // A comma before every entry but the first.
        out += std::format(
            "{}{{\"type\":{},\"count\":{},\"lines\":{},\"untextured\":{},\"beyond\":{},"
            "\"update\":\"{}\"}}",
            first ? "" : ",",
            t,
            counts.all[t],
            counts.lines[t],
            counts.untextured[t],
            counts.beyond[t],
            particle_update(ram, t)
        );
        first = false;
    }

    return out;
}

// Developer tools, for a diagnostics recording: the frame's particles by type, each type with the
// update its record's type byte picks (GameProfile::particle_updates) and how many of them are not
// drawn, and the records within 6 units of Ratchet, whole, in hex.
void note_particles(std::span<const std::uint8_t> ram, const host::GameState& state) {
    const host::LiveMoby* hero = first_hero(state);
    ParticleCounts counts;
    std::string near;
    int listed = 0;

    // Each particle counts for its type; the ones near Ratchet are listed.
    for (const State::Particle& p : g->particles) {
        count_particle(counts, p, state);

        // No Ratchet to be near, or 40 records listed already.
        if (hero == nullptr || listed >= 40) {
            continue;
        }

        // Only records within 6 units are listed.
        if (!near_hero(p.record.data(), *hero)) {
            continue;
        }

        near += record_entry(p, listed);
        ++listed;
    }

    std::string out = "{\"types\":[" + type_entries(ram, counts);

    out += "],\"near\":[" + near + "]}";
    effects_dump::particles(std::move(out));
}

// Reads the float at `b`, a particle record's field.
float record_f32(const std::uint8_t* b) {
    float v = 0.0f;

    std::memcpy(&v, b, 4);
    return v;
}

// Reads the 32-bit word at `b`, a particle record's field.
std::uint32_t record_u32(const std::uint8_t* b) {
    std::uint32_t v = 0;

    std::memcpy(&v, b, 4);
    return v;
}

// Colour `c` with its alpha (the top byte) scaled by `fade` (0x1000 is full).
std::uint32_t faded_colour(std::uint32_t c, int fade) {
    return (c & 0x00FFFFFFu) | (((c >> 24) * static_cast<std::uint32_t>(fade) >> 12) << 24);
}

// The texture coordinates of a particle quad's four corners.
void set_particle_st(renderer::EffectQuad& q) {
    const float st[4][2] = {{0, 0}, {1, 0}, {0, 1}, {1, 1}};
    std::memcpy(q.st, st, sizeof(st));
}

// A particle quad to draw and the depth it is sorted by.
struct ParticleItem {
    float depth;                // Its depth along the view.
    renderer::EffectQuad quad;  // The quad.
};

// Notes particle records as drawn or left out, for OPENRAC_DRAW_COVERAGE, naming each type's
// update once a frame. Does nothing unless coverage is recorded.
class ParticleCoverage {
public:
    // Reads whether coverage is recorded; `ram` is the game's memory the updates are named from.
    explicit ParticleCoverage(std::span<const std::uint8_t> ram)
        : m_ram(ram),
          m_covering(draw_coverage::armed()),
          // One per value of the type byte, kept only when coverage is recorded.
          m_updates(m_covering ? 256 : 0) {}

    // Notes record `r` as drawn (empty `reason`) or why not.
    void note(const std::uint8_t* r, std::string_view reason) {
        // Only a coverage run notes anything.
        if (m_covering) {
            // A type's update is named once a frame.
            if (m_updates[r[0]].empty()) {
                m_updates[r[0]] = particle_update(m_ram, r[0]);
            }

            draw_coverage::particle(r[0], reason, m_updates[r[0]]);
        }
    }

private:
    std::span<const std::uint8_t> m_ram;  // The game's memory; the caller's, for the frame.
    bool m_covering = false;              // True when coverage is recorded.
    std::vector<std::string> m_updates;   // particle_update's, by type.
};

// The energy looks particles take (interface 1.25 and 1.29): the mobys a mod draws as energy, and
// the particles a weapon's shots made, detached ones too, in its look.
class ParticleLooks {
public:
    // Reads both lists from the mods.
    ParticleLooks() : m_energy_mobys(mods::energy_materials()), m_looks(mods::particle_looks()) {}

    // The energy look particle `p` takes: its shot's weapon's first, else its owner moby's.
    std::optional<energy::Look> of(const State::Particle& p) const {
        // A particle whose record address is known may have its weapon's look.
        if (!m_looks.empty() && p.address != 0) {
            const auto found = m_looks.find(p.address);

            // The look counts only when its material is energy.
            if (found != m_looks.end()) {
                // A material that is not energy gives no look; the owners are asked next.
                if (const auto energy =
                        energy::look_of(found->second.material, found->second.rgb)) {
                    return energy;
                }
            }
        }

        // No moby is drawn as energy.
        if (m_energy_mobys.empty()) {
            return std::nullopt;
        }

        const auto owners = g->render.profile->particle_owners(p.record);

        // The moby it is attached to, then the two owners its record names.
        for (const std::uint32_t owner : {p.attachment, owners[0], owners[1]}) {
            // Owner 0 is none.
            const auto found = owner != 0 ? m_energy_mobys.find(owner) : m_energy_mobys.end();

            // The first owner drawn as energy gives its look.
            if (found != m_energy_mobys.end()) {
                return energy::look_of(found->second.material, found->second.rgb);
            }
        }

        return std::nullopt;
    }

private:
    // The mobys a mod draws as energy, by address.
    std::unordered_map<std::uint32_t, mods::MobyMaterial> m_energy_mobys;
    // The weapons' looks, by particle record address.
    std::unordered_map<std::uint32_t, mods::MobyMaterial> m_looks;
};

// Sets line quad `q`'s colours from line record `r`: colour 1 at end 1, colour 2's RGB with colour
// 1's alpha at end 2, faded by the record's depth from `state`'s camera.
void set_line_colours(
    renderer::EffectQuad& q, const std::uint8_t* r, const host::GameState& state
) {
    // The fade of the record (pass 2), at the first end; never negative (a line at or
    // inside its near is not drawn).
    const ParticleDepth depth = particle_depth(r, state);

    // 0x1000 is full; the far side fades over 16 times the near side's length.
    const int fade =
        std::max(0, std::min({(depth.far12 - depth.z12) >> 4, depth.z12 - depth.near12, 0x1000}));
    const std::uint32_t c1 = faded_colour(record_u32(r + 4), fade);
    const std::uint32_t c2 = (c1 & 0xFF000000u) | (record_u32(r + 0xC) & 0x00FFFFFFu);

    q.rgba[0] = q.rgba[1] = c1;
    q.rgba[2] = q.rgba[3] = c2;
}

// The unit normal of the line from `a` to `b` and the view ray from `cam` to its middle; none for
// a line seen end on or of no length.
std::optional<std::array<float, 3>> line_normal(
    const std::array<float, 3>& a, const std::array<float, 3>& b, const std::array<float, 3>& cam
) {
    const std::array<float, 3> e{b[0] - a[0], b[1] - a[1], b[2] - a[2]};

    const std::array<float, 3> m{
        0.5f * (a[0] + b[0]) - cam[0], 0.5f * (a[1] + b[1]) - cam[1], 0.5f * (a[2] + b[2]) - cam[2]
    };
    std::array<float, 3> n{
        e[1] * m[2] - e[2] * m[1], e[2] * m[0] - e[0] * m[2], e[0] * m[1] - e[1] * m[0]
    };
    const float len = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);

    // A line seen end on, or of no length, has no width to draw.
    if (len <= 0.0f) {
        return std::nullopt;
    }

    // The normal to unit length.
    for (float& v : n) {
        v /= len;
    }

    return n;
}

// The quad of line particle `p` (kind 2), seen from `state`'s camera, noted in `coverage`; none
// when it is culled or has no width to draw.
std::optional<ParticleItem> line_particle(
    const State::Particle& p, const host::GameState& state, ParticleCoverage& coverage
) {
    const std::uint8_t* r = p.record.data();
    const std::array<float, 3> cam = state.camera_position;
    // An untextured line (docs/engine/systems/PARTICLES.md section 5): colour 1 at end 1
    // (+0x04, alpha included), colour 2 at end 2 (RGB at +0x0C; the spawner writes no alpha
    // there, so end 2 takes colour 1's alpha), ends at +0x10 and +0x20, one pixel wide.
    const std::array<float, 3> a{record_f32(r + 0x10), record_f32(r + 0x14), record_f32(r + 0x18)};
    const std::array<float, 3> b{record_f32(r + 0x20), record_f32(r + 0x24), record_f32(r + 0x28)};
    const std::array<float, 3>& fwd = state.forward;

    // The depth of point `v` along the view.
    const auto forward = [&](const std::array<float, 3>& v) {
        return (v[0] - cam[0]) * fwd[0] + (v[1] - cam[1]) * fwd[1] + (v[2] - cam[2]) * fwd[2];
    };
    const float za = forward(a);
    const float zb = forward(b);

    // Culled by its two ends against the global far (500 units), not by the near and far
    // nibbles of byte 0x09, which lines do not use.
    if (za > 500.0f && zb > 500.0f) {
        coverage.note(r, "beyond");
        return std::nullopt;
    }

    coverage.note(r, "");
    // One screen pixel is z / 406.35 world units at depth z (the scale of the sprites
    // above: half-diagonal = 406.35 * size / 210000 / (z + 0.5) pixels); the half width is
    // half a pixel at each end.
    const float w1 = 0.5f * std::max(za, 0.0f) / 406.35f;
    const float w2 = 0.5f * std::max(zb, 0.0f) / 406.35f;
    // The line's width runs across the view: the normal of the line and the view ray.
    const std::optional<std::array<float, 3>> normal = line_normal(a, b, cam);

    // A line seen end on, or of no length, has no width to draw.
    if (!normal) {
        return std::nullopt;
    }

    const std::array<float, 3>& n = *normal;
    renderer::EffectQuad q{};

    // The four corners: each end, half a pixel to either side.
    for (int i = 0; i < 3; ++i) {
        q.corner[0][i] = a[i] + n[i] * w1;
        q.corner[1][i] = a[i] - n[i] * w1;
        q.corner[2][i] = b[i] + n[i] * w2;
        q.corner[3][i] = b[i] - n[i] * w2;
    }

    set_line_colours(q, r, state);
    set_particle_st(q);
    q.state = particle_state(r[3]);  // byte 3 is the blend (assumed)
    q.id = p.id;
    q.owners = g->render.profile->particle_owners(p.record);
    q.rigid = false;
    q.untextured = true;

    return ParticleItem{za, q};
}

// Sets `q`'s corners as sprite record `r` (kind 0) faces `state`'s camera at depth `z`, its
// half-diagonals turned by its rotation.
void sprite_corners(
    renderer::EffectQuad& q, const std::uint8_t* r, float z, const host::GameState& state
) {
    const std::array<float, 3> right{-state.left[0], -state.left[1], -state.left[2]};
    const std::array<float, 3> down{-state.up[0], -state.up[1], -state.up[2]};
    // Byte 8 is the rotation, 256 steps to a turn of 2 pi.
    const float theta = static_cast<float>(r[8]) * 6.2831853f / 256.0f;
    const float c = std::cos(theta);
    const float s = std::sin(theta);
    const std::array<float, 3> p1{record_f32(r + 0x10), record_f32(r + 0x14), record_f32(r + 0x18)};
    const float h = record_f32(r + 0xC) / 210000.0f * (z / (z + 0.5f));
    float a[3];
    float b[3];

    // The two half-diagonals across the view, turned by the rotation.
    for (int i = 0; i < 3; ++i) {
        a[i] = (c * right[i] + 1.0625f * s * down[i]) * h;
        b[i] = (-s * right[i] + 1.0625f * c * down[i]) * h;
    }

    // The four corners round the position.
    for (int i = 0; i < 3; ++i) {
        q.corner[0][i] = p1[i] + a[i];
        q.corner[1][i] = p1[i] + b[i];
        q.corner[2][i] = p1[i] - b[i];
        q.corner[3][i] = p1[i] - a[i];
    }
}

// Sets `q`'s corners as flat record `r` (kind 1) lies in the world's XY plane, at half the
// sprite's scale, turned by its rotation.
void flat_corners(renderer::EffectQuad& q, const std::uint8_t* r) {
    // Byte 8 is the rotation, 256 steps to a turn of 2 pi.
    const float theta = static_cast<float>(r[8]) * 6.2831853f / 256.0f;
    const float c = std::cos(theta);
    const float s = std::sin(theta);
    const std::array<float, 3> p1{record_f32(r + 0x10), record_f32(r + 0x14), record_f32(r + 0x18)};
    const float h = record_f32(r + 0xC) / 420000.0f;

    const float d[4][2] = {{c, s}, {-s, c}, {s, -c}, {-c, -s}};

    // Each corner, turned round the position at the position's height.
    for (int k = 0; k < 4; ++k) {
        q.corner[k][0] = p1[0] + d[k][0] * h;
        q.corner[k][1] = p1[1] + d[k][1] * h;
        q.corner[k][2] = p1[2];
    }
}

// Sets `q`'s corners and far colour as ribbon record `r` (kind 3) joins its two ends across the
// view from `state`'s camera, its colour faded by `fade`. False when it has no width to draw.
bool ribbon_corners(
    renderer::EffectQuad& q, const std::uint8_t* r, const host::GameState& state, int fade
) {
    const std::array<float, 3> cam = state.camera_position;
    const std::array<float, 3> p1{record_f32(r + 0x10), record_f32(r + 0x14), record_f32(r + 0x18)};
    const std::array<float, 3> p2{record_f32(r + 0x20), record_f32(r + 0x24), record_f32(r + 0x28)};
    // Kind 3 is a ribbon: half its width at +0x1C, the far end's width scale at +0x2C.
    const float w1 = record_f32(r + 0x1C);
    const float k2 = record_f32(r + 0x2C);
    const auto normal = line_normal(p1, p2, cam);

    // A ribbon seen end on, or of no length, has no width to draw.
    if (!normal) {
        return false;
    }

    const std::array<float, 3>& n = *normal;

    // The four corners: each end, its own width to either side.
    for (int i = 0; i < 3; ++i) {
        q.corner[0][i] = p1[i] + n[i] * w1;
        q.corner[1][i] = p1[i] - n[i] * w1;
        q.corner[2][i] = p2[i] + n[i] * w1 * k2;
        q.corner[3][i] = p2[i] - n[i] * w1 * k2;
    }

    // The far end takes the colour at +0xC (assumed).
    const std::uint32_t c2 = faded_colour(record_u32(r + 0xC), fade);

    q.rgba[2] = c2;
    q.rgba[3] = c2;

    return true;
}

// Sets `q`'s colours, texture coordinates and corners for record `r` of kind 0, 1 or 3 at
// `depth` from `state`'s camera. False when it has no shape to draw.
bool shape_particle(
    renderer::EffectQuad& q,
    const std::uint8_t* r,
    const ParticleDepth& depth,
    const host::GameState& state
) {
    const int kind = r[1] & 3;
    // 0x1000 is full; the far side fades over 16 times the near side's length.
    const int fade = std::min({(depth.far12 - depth.z12) >> 4, depth.z12 - depth.near12, 0x1000});
    const std::uint32_t c1 = faded_colour(record_u32(r + 4), fade);

    // The record's colour at +4 (assumed), on every corner.
    for (std::uint32_t& c : q.rgba) {
        c = c1;
    }

    set_particle_st(q);

    // Kind 0 is a sprite that faces the camera, its size the float at +0xC.
    if (kind == 0) {
        sprite_corners(q, r, depth.z, state);
        return true;
    }

    // Kind 1 is a flat quad in the world's XY plane, half the sprite's scale.
    if (kind == 1) {
        flat_corners(q, r);
        return true;
    }

    return ribbon_corners(q, r, state, fade);
}

// The frame's particles as effect quads, built one particle at a time (particle_quads): the
// textures they resolve, the looks they take, and the items in the order they came.
class ParticleQuads {
public:
    // Starts the frame's build over `ram` seen from `state`; `reuse_textures` resolves each
    // texture once through a cache.
    ParticleQuads(
        std::span<const std::uint8_t> ram, const host::GameState& state, bool reuse_textures
    )
        : m_ram(ram),
          m_state(state),
          m_reuse_textures(reuse_textures),
          m_coverage(ram) {}

    // Adds particle `p` as a quad, or notes why it is left out.
    void add(const State::Particle& p) {
        const std::uint8_t* r = p.record.data();
        // The kind is the low two bits of byte 1: 2 is a line, 3 a ribbon.
        const int kind = r[1] & 3;

        // Every kind but a line needs a texture.
        if (kind != 2 && (p.pixels == 0 || p.clut == 0)) {
            m_coverage.note(r, "untextured");
            return;
        }

        // A line is drawn as a thin quad of its own; the other kinds go on below.
        if (kind == 2) {
            // A line with no width adds nothing.
            if (auto item = line_particle(p, m_state, m_coverage)) {
                m_items.push_back(*item);
            }

            return;
        }

        const ParticleDepth depth = particle_depth(r, m_state);

        // Outside its own near and far it is not drawn.
        if (depth.beyond()) {
            m_coverage.note(r, "beyond");
            return;
        }

        m_coverage.note(r, "");
        renderer::EffectQuad q{};

        // A ribbon with no width adds nothing.
        if (!shape_particle(q, r, depth, m_state)) {
            return;
        }

        // Key 0: the texture is not in memory, so the particle is not drawn.
        if (!texture(q, p)) {
            return;
        }

        q.state = particle_state(r[3]);  // byte 3 is the blend (assumed)
        q.id = p.id;
        q.attachment = p.attachment;
        q.owners = g->render.profile->particle_owners(p.record);
        q.rigid = kind != 3;

        // Made by a moby a mod draws as energy: in its colour, a sprite or flat quad larger.
        if (const auto look = m_looks.of(p)) {
            energy::apply(q, *look, kind != 3);
        }

        m_items.push_back({depth.z, q});
    }

    // Reports the texture counts and adds the quads to the frame's effects, back to front.
    void finish() {
        stats::gauge("particle texture resolves", double(m_texture_resolves));
        stats::gauge("particle texture reuse", m_reuse_textures ? 1 : 0);
        // Back to front, as the game draws them.
        std::stable_sort(
            m_items.begin(), m_items.end(), [](const ParticleItem& a, const ParticleItem& b) {
                return a.depth > b.depth;
            }
        );

        // The sorted quads join the frame's effects.
        for (const ParticleItem& it : m_items) {
            g->effects.push_back(it.quad);
        }
    }

private:
    // Sets `q`'s texture to particle `p`'s. False when the texture is not in memory (key 0).
    bool texture(renderer::EffectQuad& q, const State::Particle& p) {
        // Makes or finds the texture of texels `pixels` and CLUT `palette`, counting each call.
        const auto resolve_texture = [&](std::uint32_t pixels, std::uint32_t palette) {
            ++m_texture_resolves;
            return particle_texture(m_ram, pixels, palette, m_texture_side);
        };

        // Its texture: 32 x 32 PSMT8 with a 256-colour CSM1 palette, decoded here and kept in the pool
        // at a key of its own (particle_texture).
        m_texture_side = p.log2_side;
        q.key = m_reuse_textures ? m_texture_cache.resolve(p.pixels, p.clut, resolve_texture)
                                 : resolve_texture(p.pixels, p.clut);

        // Key 0: the texture is not in memory.
        return q.key != 0;
    }

    std::span<const std::uint8_t> m_ram;  // The game's memory; the caller's, for the frame.
    const host::GameState& m_state;       // The tick's state; the caller's, for the frame.
    bool m_reuse_textures = false;        // True when textures resolve through m_texture_cache.
    // RAM cannot change during extraction. Resolve each visible address pair once,
    // retaining the content cache in particle_texture across passes/animation.
    game::ParticleTextureCache m_texture_cache;
    std::uint64_t m_texture_resolves = 0;  // Textures resolved this frame.
    int m_texture_side = 0;                // log2, of the particle being resolved
    ParticleLooks m_looks;                 // The energy looks particles take.
    ParticleCoverage m_coverage;           // The coverage notes.
    std::vector<ParticleItem> m_items;     // The quads to draw, in the order they came.
};

}  // namespace

// The frame's particles as effect quads, as the game's VU1 sprite program draws them (ReRAC's
// particle notes, docs/plan/particles.md section 7; ISC License, Copyright (c) 2026 ReRAC
// contributors): culled and faded by depth (the record's near and far, at most 500 units), back to
// front; a sprite faces the camera, its half-diagonal size / 210000 units (y scaled by 1.0625 as the
// game does on screen), turned by its rotation byte; a flat quad lies in the world's XY plane; a
// ribbon joins its two ends across the view; a line (kind 2) is an untextured one-pixel strip
// between its two ends, drawn with the colours of its records.
void particle_quads(std::span<const std::uint8_t> ram, const host::GameState& state) {
    // A stats switch, read once: hash every particle's texture, the reference for the reuse.
    static const bool& texture_reference = stats::probe(
        "OPENRAC_VK_PARTICLE_TEXTURE_REUSE_OFF",
        "Reference: hash the texture of every visible particle"
    );
    const bool reuse_textures = !texture_reference;

    // A diagnostics recording lists the frame's particles first.
    if (effects_dump::armed()) {
        note_particles(ram, state);
    }

    // Textures drawn as their original while a pack's picture was read, for this renderer: made
    // again once pictures have arrived.
    if (g->particle_textures_for == g->render.renderer.get()) {
        forget_arrived(g->particle_waits, g->particle_textures);
    }

    ParticleQuads quads(ram, state, reuse_textures);

    // Each particle the game drew this frame becomes a quad, or is noted as left out.
    for (const State::Particle& p : g->particles) {
        quads.add(p);
    }

    quads.finish();
    g->particles.clear();
    g->sky_sprites.clear();
}

}  // namespace openrac::frontend
