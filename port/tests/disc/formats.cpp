// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Adapted from ReRAC (https://github.com/re-rac/rerac), crates/rc-formats/src (the tests of
// strings.rs, volumes.rs, save_game.rs, scene.rs, level_overlay.rs): ISC License,
// Copyright (c) 2026 ReRAC contributors.
//
// The lump readers on synthetic data: messages, volumes, saves, scenes, the
// overlay's code masking, the core index, the transition and boot lumps. The test_
// functions pin today's behaviour for the conventions refactor (characterisation tests).

#include <cstring>

#include "assets/disc/frontend.h"
#include "assets/disc/level.h"
#include "assets/disc/messages.h"
#include "assets/disc/overlay.h"
#include "assets/disc/save_game.h"
#include "assets/disc/scene.h"
#include "assets/disc/transition.h"
#include "assets/disc/volumes.h"
#include "assets/disc/wad.h"
#include "tests/check.h"

using namespace openrac::assets;
using namespace openrac::assets::disc;

namespace {

// Returns whether `f` throws an AssetError.
template <typename T>
bool throws(T&& f) {
    // Only an AssetError counts; anything else fails the test.
    try {
        f();
    } catch (const AssetError&) {
        return true;
    }

    return false;
}

// Checks a message table of three entries, two of one id, with control codes in the text.
void messages() {
    // One message to write into the table.
    struct E {
        s32 id;            // The message's id.
        std::string text;  // Its text, written with a NUL after it.
        s32 audio;         // Its voice line, -1 for none.
    };

    const std::vector<E> entries =
        {{1000, "Gadgetron \x0cInfobots\x08 give", 4}, {7, "x", -1}, {1000, "second", 0}};
    ByteWriter table;
    std::string strings;
    const std::size_t base = 8 + 16 * entries.size();

    // Each row: the text's offset, the id, the audio and a zero word, 16 bytes.
    for (const E& e : entries) {
        table.put<s32>(static_cast<s32>(base + strings.size()));
        table.put<s32>(e.id);
        table.put<s32>(e.audio);
        table.put<s32>(0);
        strings += e.text;
        strings.push_back('\0');
    }

    ByteWriter g;

    g.resize(0x40);
    g.put_at<u32>(0x10, 0x40);
    g.put<u32>(static_cast<u32>(entries.size()));
    g.put<u32>(static_cast<u32>(base + strings.size()));
    g.put_bytes(table.bytes());
    g.put_bytes({reinterpret_cast<const u8*>(strings.data()), strings.size()});
    const auto m = parse_messages(g.bytes(), static_cast<u32>(Language::English));

    CHECK(m.size() == 3);
    CHECK(m[0].help_audio == 4);
    CHECK(message_text(m, 1000) == "Gadgetron \x0cInfobots\x08 give");
    CHECK(message_text(m, 5) == kMissingMessage);
    CHECK(printable(m[0].text) == "Gadgetron \\x0cInfobots\\x08 give");
}

// Returns a volume shape centred on `c` with half-sizes `h`, and its inverse.
Shape shape(Vec3 c, Vec3 h) {
    Shape s{};

    // A scale on the diagonal, its inverse the reciprocals.
    for (std::size_t k = 0; k < 3; ++k) {
        s.matrix[k][k] = h[k];
        s.inverse[k][k] = 1.0f / h[k];
    }

    s.matrix[3] = {c[0], c[1], c[2], 1.0f};

    return s;
}

// Checks the four volume lists, one of them empty, read through their offsets at 0x60 to 0x6c.
void volumes() {
    ByteWriter g;

    g.resize(0x800);
    const Shape cub = shape({10, 20, 5}, {4, 2, 3});

    g.put_at<u32>(0x60, 0x100);
    g.put_at<s32>(0x100, 1);
    g.put_at<Shape>(0x110, cub);
    g.put_at<u32>(0x64, 0x200);  // count 0
    g.put_at<u32>(0x68, 0x300);
    g.put_at<s32>(0x300, 2);
    g.put_at<Shape>(0x310, cub);
    g.put_at<Shape>(0x390, shape({0, 0, 0}, {1, 1, 1}));
    g.put_at<u32>(0x6c, 0x500);
    g.put_at<s32>(0x500, 1);
    g.put_at<Shape>(0x510, cub);
    g.put_at<f32>(0x590, 7.5f);
    const Volumes v = parse_volumes(g.bytes());

    CHECK(
        v.cuboids.size() == 1 && v.spheres.empty() && v.cylinders.size() == 2 && v.pills.size() == 1
    );
    CHECK(v.cuboids[0] == cub);
    CHECK(v.pill_cap_radius(0) == 7.5f);
    CHECK((v.cuboids[0].local({14, 20, 8}) == Vec3{1, 0, 1}));
    CHECK((v.cuboids[0].world({1, -1, 0}) == Vec3{14, 18, 5}));
    CHECK(!v.shape(ShapeKind::Cuboid, -1) && v.shape(ShapeKind::Cylinder, 1));
    CHECK(v.paths.empty() && v.grind_paths.empty());
    CHECK(shape_from_grid_type(6) == ShapeKind::Cylinder);
}

// Returns the save CRC of `data` worked out bit by bit, to check the table-driven one against.
u16 reference_crc(std::span<const u8> data) {
    // The textbook MSB-first CRC-16 with init 0x8320, polynomial 0x1f45.
    u16 r = 0x8320;

    // Each byte enters at the top of the register.
    for (const u8 b : data) {
        r = static_cast<u16>(r ^ (b << 8));

        // One step per bit; the polynomial is added when the top bit falls out.
        for (int i = 0; i < 8; ++i) {
            r = static_cast<u16>((r & 0x8000) != 0 ? (r << 1) ^ 0x1f45 : r << 1);
        }
    }

    return r;
}

// Checks the save CRC on standard values and on a long pattern, against the reference.
void save_crc() {
    const std::string digits = "123456789";
    const std::span<const u8> msg(reinterpret_cast<const u8*>(digits.data()), digits.size());

    CHECK(save_crc16({}) == 0x8320);
    CHECK(save_crc16(msg) == reference_crc(msg));
    CHECK(save_crc16(msg) == 0xd989);
    const u8 zero = 0;

    CHECK(save_crc16({&zero, 1}) == 0x05bc);
    std::vector<u8> v(0x1800);

    // A pattern long enough to run through the CRC many times.
    for (std::size_t i = 0; i < v.size(); ++i) {
        v[i] = static_cast<u8>(i * 7 + 3);
    }

    CHECK(save_crc16(v) == reference_crc(v));
    v.push_back(1);
    CHECK(save_crc16(v) == 0);
}

// Checks a section's encoding, its CRC and its decoding, and the size of a section's chunks.
void save_sections() {
    Section s;

    s.chunks =
        {Chunk::make(0, {0xff, 0xff, 0xff, 0xff}),
         Chunk::make(10, {1, 2, 3, 4, 5}),
         Chunk{28, {7}, {9, 8, 7}}};
    const auto e = s.encode();

    CHECK(e.size() == s.encoded_size());
    CHECK(e.size() == 8 + (8 + 4) + (8 + 8) + (8 + 4) + 8);
    const ByteView ev(e);

    CHECK(ev.u32_at(0) == e.size() - 8);
    CHECK(ev.u32_at(4) == save_crc16(std::span<const u8>(e).subspan(8)));
    CHECK(ev.s32_at(e.size() - 8) == -1 && ev.u32_at(e.size() - 4) == 0);
    CHECK(e[8 + 12 + 8 + 5] == 0 && e[8 + 12 + 8 + 7] == 0);  // fresh chunks pad with zero
    const Section d = Section::decode(e);

    CHECK(d.crc_ok);
    CHECK(d == s);
    CHECK(d.encode() == e);
    auto bad = e;

    bad[16] ^= 1;
    CHECK(!Section::decode(bad).crc_ok);
    auto zero_crc = e;

    std::memset(zero_crc.data() + 4, 0, 4);
    CHECK(!Section::decode(zero_crc).crc_ok);

    const ChunkDesc descs[] = {{1, 37, 10}, {2, 4, 0}};

    CHECK(section_size(descs) == 8 + (40 + 8) + (4 + 8) + 8);
}

// Checks that an incremental write of level slot 3 changes only that slot's bytes on the card,
// and that the card parses back.
void save_incremental() {
    SaveFile file;

    file.global.chunks = {Chunk::make(0, {0, 0, 0, 0})};

    // Each level's chunk holds its slot, so the slots can be told apart.
    for (std::size_t l = 0; l < kSaveLevelSlots; ++l) {
        file.levels[l].chunks = {Chunk::make(3001, {static_cast<u8>(l)})};
    }

    std::vector<u8> card = file.to_bytes();
    const std::vector<u8> before = card;
    SaveFile next = file;

    next.global.chunks = {Chunk::make(0, {1, 0, 0, 0})};

    // Every level changes, so only what the write takes reaches the card.
    for (Section& l : next.levels) {
        l.chunks[0].data[0] = 0xaa;
    }

    next.write_incremental(3, card);
    const std::size_t gs = next.global.encoded_size();
    const std::size_t ls = next.levels[0].encoded_size();

    CHECK(std::equal(card.begin(), card.begin() + 8, before.begin()));

    // Each level's bytes on the card, after the 8-byte header and the global section.
    for (std::size_t slot = 0; slot < kSaveLevelSlots; ++slot) {
        const std::size_t at = 8 + gs + slot * ls;

        const std::vector<u8> got(
            card.begin() + static_cast<std::ptrdiff_t>(at),
            card.begin() + static_cast<std::ptrdiff_t>(at + ls)
        );
        const std::vector<u8> old(
            before.begin() + static_cast<std::ptrdiff_t>(at),
            before.begin() + static_cast<std::ptrdiff_t>(at + ls)
        );
        CHECK(slot == 3 ? got == next.levels[3].encode() : got == old);
    }

    const SaveFile parsed = SaveFile::parse(card);

    CHECK(parsed.levels[3].chunks[0].data == std::vector<u8>{0xaa});
    CHECK(parsed.levels[4].chunks[0].data == std::vector<u8>{4});
}

// Checks the card's folder name from SYSTEM.CNF and the save file's name.
void save_names() {
    const std::string cnf = "BOOT2 = cdrom0:\\SCUS_971.99;1\r\nVER = 1.00\r\n";

    CHECK(
        card_directory({reinterpret_cast<const u8*>(cnf.data()), cnf.size()})
        == "/BASCUS-97199RATCHET"
    );
    const std::string pal = "BOOT2 = cdrom0:\\SCES_503.26;1\r\n";

    CHECK(
        card_directory({reinterpret_cast<const u8*>(pal.data()), pal.size()})
        == "/BESCES-50326RATCHET"
    );
    CHECK(save_file_name(2) == "save2.bin");
}

// Checks the save CRC, sections and chunks, the incremental write, parsing, and the card's
// folder name from SYSTEM.CNF.
void saves() {
    save_crc();
    save_sections();
    save_incremental();
    save_names();
}

// The shape of a synthetic scene chunk, for synth_chunk.
struct ChunkSpec {
    s16 end;                // The scene's end tick.
    std::size_t index;      // The chunk's index in the scene.
    std::size_t actors;     // How many actors the chunk has.
    u8 frames;              // How many frames each actor has.
    std::vector<s32> cuts;  // The scene ticks whose camera record has the cut flag.
    bool subtitle;          // Whether the chunk has its one subtitle line.
};

// Appends `spec`'s camera records to `d`: one per tick of the chunk, eye.x the record's scene tick.
void put_cameras(ByteWriter& d, const ChunkSpec& spec) {
    const std::size_t n_camera = camera_records(spec.end, spec.index, SceneRegion::Ntsc);

    // One camera record per tick of this chunk.
    for (std::size_t r = 0; r < n_camera; ++r) {
        const f32 tick = static_cast<f32>(spec.index * 96 + r);

        const bool cut = std::find(spec.cuts.begin(), spec.cuts.end(), static_cast<s32>(tick))
                         != spec.cuts.end();

        d.put(CamRecord{{tick, 1, 2}, cut ? 1u : 0u, {0.1f, 0.2f, 0.3f}, 0.414f});
    }
}

// Appends actor `a` of `spec` to `d`: its offset in the table, its header, then its frames' words
// and positions.
void put_actor(ByteWriter& d, const ChunkSpec& spec, std::size_t a) {
    const std::size_t at = d.size();

    d.put_at<u32>(0x14 + 4 * a, static_cast<u32>(at));
    d.put<s32>(std::array<s32, 3>{0, 10, 530}[a % 3]);
    d.put<s32>(0x10);
    d.put<s32>(0);
    d.put<s32>(0);
    // The sequence header: a sphere, frame count, loop sound, trigger count.
    d.resize(d.size() + 0x10);
    d.put<u8>(spec.frames);
    d.put<u8>(0xff);
    d.put<u8>(0xff);
    d.put<u8>(0);
    d.put<u32>(0);
    d.put<f32>(0);

    // One word per frame.
    for (u8 f = 0; f < spec.frames; ++f) {
        d.put<u32>(0x100u + f);
    }

    d.put_at<s32>(at + 12, static_cast<s32>(d.size()));

    // One position per frame, x the frame's scene tick times two.
    for (u8 f = 0; f < spec.frames; ++f) {
        d.put(
            std::array<f32, 4>{static_cast<f32>(spec.index * 48 + f) * 2, static_cast<f32>(a), 0, 0}
        );
    }
}

// Appends the one subtitle line to `d`, no lower than its minimum offset, and returns its offset.
s32 put_subtitle(ByteWriter& d) {
    d.resize(std::max<std::size_t>(d.size(), kSubtitleMinOffset));
    const auto subtitle_offset = static_cast<s32>(d.size());

    // The subtitle line's fields, written as the test's reader expects them.
    for (const s16 v :
         {s16{100}, s16{150}, s16{32}, s16{32}, s16{32}, s16{32}, s16{32}, s16{0}, s16{-1}}) {
        d.put<s16>(v);
    }

    d.resize(d.size() + 14);
    d.put_bytes({reinterpret_cast<const u8*>("Hello"), 6});

    return subtitle_offset;
}

// A decompressed scene chunk: `spec.actors` actors of `spec.frames` frames; camera eye.x
// = the record's scene tick, the cut flag on `spec.cuts`; one subtitle line.
std::vector<u8> synth_chunk(const ChunkSpec& spec) {
    ByteWriter d;

    d.resize(0x14 + 4 * spec.actors);
    d.pad_to(16);
    const std::size_t camera_offset = d.size();

    put_cameras(d, spec);

    // Each actor after the camera records.
    for (std::size_t a = 0; a < spec.actors; ++a) {
        put_actor(d, spec, a);
    }

    // The subtitle line only when the chunk has one; its offset stays 0 otherwise.
    const s32 subtitle_offset = spec.subtitle ? put_subtitle(d) : 0;

    d.put_at(
        0,
        ChunkHeader{
            spec.end,
            0,
            subtitle_offset,
            -6,
            -1,
            static_cast<u16>(spec.actors),
            0,
            static_cast<s32>(camera_offset)
        }
    );

    return std::move(d.bytes());
}

// Checks one scene chunk's camera, actors and subtitle, and the last chunk of a scene.
void scene_chunks() {
    const SceneChunk c =
        parse_scene_chunk(synth_chunk({200, 1, 2, 49, {107}, true}), 1, SceneRegion::Ntsc);
    CHECK(c.camera.size() == 97);
    CHECK(c.camera[0].eye[0] == 96.0f);
    CHECK(c.camera[11].is_cut() && !c.camera[10].is_cut());
    CHECK(c.actors.size() == 2 && c.actors[1].klass == 10);
    CHECK(c.actors[0].frame_count == 49 && c.actors[0].trigger_count == 0xff);
    CHECK(c.actors[0].frame_offsets.size() == 49 && c.actors[0].frame_offsets[2] == 0x102);
    CHECK((c.actors[0].positions[3] == std::array<f32, 4>{(48 + 3) * 2.0f, 0, 0, 0}));
    CHECK(c.sequence(c.actors[0]).u8_at(0x10) == 49);
    CHECK(c.subtitles.size() == 1 && c.subtitles[0].text[2] == "Hello");
    CHECK(c.subtitles[0].covers(150) && !c.subtitles[0].covers(151));
    // The last chunk of a 200-tick scene: 200 - 2 * 96 = 8 ticks, 9 records.
    const SceneChunk last =
        parse_scene_chunk(synth_chunk({200, 2, 1, 6, {}, false}), 2, SceneRegion::Ntsc);
    CHECK(last.camera.size() == 9 && last.subtitles.empty());
    CHECK(throws([] {
        parse_scene_chunk(synth_chunk({200, 2, 1, 6, {}, false}), 3, SceneRegion::Ntsc);
    }));
}

// Checks a whole scene's chunks, camera and cuts, made of three chunks.
void whole_scene() {
    std::vector<SceneChunk> chunks;

    chunks.reserve(3);

    // The scene's three chunks, in order.
    for (std::size_t i = 0; i < 3; ++i) {
        chunks.push_back(
            parse_scene_chunk(synth_chunk({200, i, 1, 49, {107}, false}), i, SceneRegion::Ntsc)
        );
    }

    const Scene s = Scene::from_chunks(5, SceneRegion::Ntsc, std::move(chunks));

    CHECK(s.end_tick() == 200);
    CHECK((s.chunk_at(95) == std::pair<std::size_t, u32>{0, 95}));
    CHECK((s.chunk_at(96) == std::pair<std::size_t, u32>{1, 0}));
    bool all = true;

    // Each tick's camera eye has x equal to the tick.
    for (s32 t = 1; t < 200; ++t) {
        all = all && s.camera_at(t) && s.camera_at(t)->eye[0] == static_cast<f32>(t);
    }

    CHECK(all);
    CHECK(s.cut_ticks() == std::vector<s32>{107});
    CHECK(throws([] { Scene::from_chunks(5, SceneRegion::Ntsc, {}); }));
}

// Checks the region table made from a list of sectors.
void region_table() {
    const s32 sectors[] = {100, 103, 110, 111};
    const auto t = RegionTable::from_sectors(sectors);

    CHECK(t && t->chunks == (std::vector<ChunkRange>{{100, 3}, {103, 7}, {110, 1}}));
    CHECK(t && t->file_bytes() == std::size_t{12} * 0x800);
    CHECK(t && t->chunk_in_file(1) == (std::pair<std::size_t, std::size_t>{3 * 0x800, 7 * 0x800}));
    CHECK(!RegionTable::from_sectors({}));
    const s32 backwards[] = {5, 4};

    CHECK(throws([&] { RegionTable::from_sectors(backwards); }));
}

// Checks a scene loaded from a region file of compressed chunks.
void scene_from_region() {
    // A whole scene from a region file of WAD-compressed chunks.
    LevelHeader h{};
    std::vector<u8> region;
    std::vector<s32> list;

    // Each chunk starts on a sector of its own, its sector in the list.
    for (std::size_t i = 0; i < 3; ++i) {
        list.push_back(static_cast<s32>(1000 + region.size() / 2048));
        std::vector<u8> w = wad_compress(synth_chunk({200, i, 1, 4, {}, false}));

        w.resize((w.size() + 2047) / 2048 * 2048);
        region.insert(region.end(), w.begin(), w.end());
    }

    list.push_back(static_cast<s32>(1000 + region.size() / 2048));
    region.resize(region.size() + 2048);
    std::copy(list.begin(), list.end(), h.scenes[2].ntsc.begin());
    const Scene loaded = Scene::load(h, region, 2, SceneRegion::Ntsc);

    CHECK(loaded.chunks.size() == 3 && loaded.actor_classes() == std::vector<s32>{0});
}

// Checks scene chunks, a whole scene's camera, the region table, and a scene loaded from a region
// file of compressed chunks.
void scenes() {
    scene_chunks();
    whole_scene();
    region_table();
    scene_from_region();
}

// Checks that the overlay's code is masked of its addresses and their references are found.
void code_masking() {
    // lui v0,0x17; addiu s1,v0,0x42c0; move s2,v0; addiu s1,s2,0x42c0;
    // lui at,0x3f80; lw t0,8(a0); lw t1,-0x10(gp)
    const u32 w[] =
        {0x3c020017, 0x245142c0, 0x0040902d, 0x265142c0, 0x3c013f80, 0x8c880008, 0x8f89fff0};
    CHECK(
        (mask_code(w, kRac1NtscGp)
         == std::vector<u32>{
             0x3c020000, 0x24510000, 0x0040902d, 0x26510000, 0x3c013f80, 0x8c880008, 0x8f890000
         })
    );
    CHECK(
        (address_refs(w, kRac1NtscGp)
         == std::vector<std::pair<std::size_t, u32>>{
             {1, 0x1742c0}, {3, 0x1742c0}, {6, kRac1NtscGp - 0x10}
         })
    );
    const u32 neg[] = {0x3c04001b, 0x2484f000};

    CHECK(
        (address_refs(neg, kRac1NtscGp) == std::vector<std::pair<std::size_t, u32>>{{1, 0x1af000}})
    );
}

// Returns an overlay of seven sections, linked `shift` bytes higher than 0x300000; .text holds a
// function that jals another.
std::vector<u8> build_overlay(u32 shift) {
    ByteWriter o;
    const u32 text = 0x300000 + shift;

    // Appends a section of `words` loaded at `dest`; called for each of the seven.
    auto section = [&](u32 dest, const std::vector<u32>& words) {
        o.put<u32>(dest);
        o.put<u32>(static_cast<u32>(words.size() * 4));
        o.put<u32>(1);
        o.put<u32>(0x200000);

        // The section's words follow its header.
        for (const u32 v : words) {
            o.put<u32>(v);
        }
    };
    section(0x15ef00, {0});
    section(0x160000, {0});
    section(0x170000, {0});
    section(0x180000, {42, text + 0x20, 0, 0xffffffff, 0, 0});
    section(0x180100, {0xffffffff, 0, 0, 0, 0});
    section(0x180200, {0});
    const u32 jal = 0x0c000000 | ((text + 0x20) >> 2);

    section(
        text,
        {0x27bdfff0,
         jal,
         0,
         0x03e00008,
         0,
         0,
         0,
         0,
         0x27bdffe0,
         0x3c020017,
         0x245142c0,
         0x03e00008,
         0}
    );

    return std::move(o.bytes());
}

// Checks that the overlay's code is masked of its addresses, their references are found, and two
// overlays linked 0x1000 apart relocate onto each other.
void overlay_masking() {
    code_masking();

    // The second overlay is the same code linked 0x1000 higher.
    const LevelOverlay a = LevelOverlay::parse(build_overlay(0), kRac1NtscGp);
    const LevelOverlay b = LevelOverlay::parse(build_overlay(0x1000), kRac1NtscGp);

    CHECK(a.sections().size() == 7);
    CHECK(a.vtbl().size() == 1 && a.vtbl()[0].o_class == 42);
    CHECK(a.camvtbl().empty());
    CHECK(a.extent(0x300000) == 8u);
    const Relocation r(a, b);

    CHECK(!r.is_identity());
    CHECK(r.function(0x300000) == 0x301000u);
    CHECK(r.function(0x300020) == 0x301020u);
    CHECK(r.data(0x1742c0) == 0x1742c0u);
    CHECK(Relocation(a, a).is_identity());
}

// Checks that the core index is cut into its blocks, and that the height grid reads its cells.
void core_index() {
    ByteWriter idx;

    idx.resize(0x200);
    LevelCoreHeader h{};

    h.tfrags = 0x100;
    h.sky = 0x400;
    h.collision = 0x500;
    h.moby_classes = {2, 0x100};
    h.assets_decompressed_size = 0x1000;
    h.heightmap_offset = 0x900;
    idx.put_at(0, h);
    idx.put_at(0x100, ClassEntry{0x600, 42, 0, 0, {}});
    idx.put_at(0x120, ClassEntry{0x800, 7, 0, 0, {}});
    const LevelCore core = parse_level_core(idx.bytes(), 0x1000);

    CHECK(core.moby_classes.size() == 2);
    std::vector<std::string> names;

    names.reserve(core.blocks.size());

    // Each block as name, offset and size, to compare in one check.
    for (const CoreBlock& b : core.blocks) {
        names.push_back(std::format("{}@{:x}+{:x}", b.name, b.offset, b.size));
    }

    CHECK(
        (names
         == std::vector<std::string>{
             "tfrags@100+300",
             "sky@400+100",
             "collision@500+100",
             "moby_class/0042@600+200",
             "moby_class/0007@800+800"
         })
    );
    std::vector<u8> data(0x1000);

    data[0x900] = 2;
    data[0x904] = 1;
    const f32 low = 0;
    const f32 high = 255;

    std::memcpy(data.data() + 0x908, &low, 4);
    std::memcpy(data.data() + 0x90c, &high, 4);
    data[0x911] = 255;
    const auto grid = HeightGrid::parse(h, data);

    CHECK(grid && grid->cells.size() == 2);
    CHECK(
        grid && grid->height(1.5f, 0.2f) == 0.0f && grid->height(0, 0) == 255.0f
        && !grid->height(2, 0)
    );
    const auto sky = core.block(data, "sky");

    CHECK(sky && sky->size() == 0x100);
}

// Checks the transition lump's parts and the boot pictures' still.
void lumps() {
    // A transition lump: header words, data at 0x100, then the parts.
    ByteWriter t;

    t.resize(0x200);
    t.put_at<u32>(0, 0x80);   // GS image at 0x80
    t.put_at<u32>(4, 0x100);  // base
    t.put_at<u32>(std::size_t{4} * 0x12, 0x00);
    t.put_at<u32>(std::size_t{4} * 0x13, 0x20);

    // Header words 0x14 to 0x18: five parts, 0x10 bytes apart.
    for (u32 v = 0; v < 5; ++v) {
        t.put_at<u32>(std::size_t{4} * (0x14 + v), 0x40 + 0x10 * v);
    }

    t.put_at<u32>(std::size_t{4} * 0x19, 0x90);
    t.put_at<u32>(0x120, 2);  // two pictures
    t.put_at<u32>(0x124, 0x8);
    t.put_at<u32>(0x128, 0xc);
    t.put_at<u32>(0x128 + 4, 0xabcd);
    const auto lump = TransitionLump::parse(wad_compress(t.bytes()));

    CHECK(lump.base() == 0x100);
    CHECK(lump.variant(0).size() == 0x10 && lump.variant(4).size() == 0x10);
    CHECK(lump.sky_block().size() == 0x20);
    CHECK(lump.picture(1).u32_at(0) == 0xabcd);
    CHECK(lump.gs_image().size() == 0x80);
    CHECK(lump.sound_bank().size() == 0x200 - 0x190);
    CHECK(throws([&] { (void)lump.picture(2); }));

    // Boot pictures: a header with one WAD-compressed NTSC still.
    const std::vector<u8> frame(std::size_t{kBootPictureWidth} * kBootPictureHeight * 4, 0x40);
    const std::vector<u8> packed = wad_compress(frame);
    ByteWriter irx;

    irx.resize(0x80);
    irx.put_at<u32>(0, 0x80);
    irx.put_at<u32>(4, static_cast<u32>(packed.size()));
    irx.put_bytes(packed);
    const auto pictures = BootPictures::parse(irx.bytes());
    const GsImage still = pictures.picture(BootPictureKind::Still, false, 0);

    CHECK(still.width == 512 && still.rgba == frame);
}

// Characterisation tests: they pin today's behaviour of the overlay walk, the relocation of data
// addresses, the core index, the title world and the scene chunks for the conventions refactor.

// The reference words of `words` that address_refs finds, as {word, address} pairs.
std::vector<std::pair<std::size_t, u32>> refs(std::initializer_list<u32> words) {
    const std::vector<u32> w(words);

    return address_refs(w, kRac1NtscGp);
}

// An overlay of seven sections whose text at `text` holds `words`; each of `starts` is listed in
// the moby table, so it is a function start.
LevelOverlay overlay_of(
    u32 text, const std::vector<u32>& words, std::initializer_list<u32> starts
) {
    std::vector<OverlaySection> sections(7);

    // Every section at its own address, with a word of data.
    for (std::size_t i = 0; i < sections.size(); ++i) {
        sections[i] = {0x150000 + 0x100 * static_cast<u32>(i), 1, 0x200000, {0, 0, 0, 0}};
    }

    ByteWriter table;

    // One moby table entry per start: class 1, the address, 0.
    for (const u32 s : starts) {
        table.put<s32>(1);
        table.put<u32>(s);
        table.put<u32>(0);
    }

    table.put<s32>(-1);
    table.put<u32>(0);
    table.put<u32>(0);
    sections[kVtblSection].data = table.bytes();
    ByteWriter code;

    // The text's words, in order.
    for (const u32 w : words) {
        code.put<u32>(w);
    }

    sections[kTextSection].dest = text;
    sections[kTextSection].data = code.bytes();

    return LevelOverlay(std::move(sections), kRac1NtscGp);
}

// A jump keeps only its opcode, as its target moves with the code.
void test_a_jump_is_masked_to_its_opcode() {
    const u32 w[] = {0x08001234, 0x0c004321};

    CHECK((mask_code(w, kRac1NtscGp) == std::vector<u32>{0x08000000, 0x0c000000}));
}

// A lui into register 0, or of a value that is not an address, is kept whole and pairs with
// nothing.
void test_a_lui_of_no_address_pairs_with_nothing() {
    const u32 w[] = {0x3c000017, 0x3c023f80};

    CHECK((mask_code(w, kRac1NtscGp) == std::vector<u32>{0x3c000017, 0x3c023f80}));
    // lui v0,0x17 then lui v0,0x3f80: the second forgets the first.
    CHECK(refs({0x3c020017, 0x3c023f80, 0x245142c0}).empty());
    // A lui into $zero leaves $zero's state unknown.
    CHECK(refs({0x3c000017, 0x241142c0}).empty());
}

// ori completes a high half with its immediate zero-extended, addiu with it sign-extended.
void test_ori_zero_extends_and_addiu_sign_extends() {
    using Refs = std::vector<std::pair<std::size_t, u32>>;

    // lui v0,0x17; ori s1,v0,0x8000 and lui v0,0x17; addiu s1,v0,0x8000.
    CHECK((refs({0x3c020017, 0x34518000}) == Refs{{1, 0x178000}}));
    CHECK((refs({0x3c020017, 0x24518000}) == Refs{{1, 0x168000}}));
}

// The move forms of addu, daddu and or carry a high half with either operand zero; other SPECIAL
// writes clear it.
void test_register_moves_carry_a_high_half() {
    using Refs = std::vector<std::pair<std::size_t, u32>>;

    // addu s2,zero,v0 then addiu s1,s2,0x42c0.
    CHECK((refs({0x3c020017, 0x00029021, 0x265142c0}) == Refs{{2, 0x1742c0}}));
    // addu s2,v0,v1: both operands are registers, so s2 is not a copy.
    CHECK(refs({0x3c020017, 0x00439021, 0x265142c0}).empty());
    // subu v0,v1,a0 overwrites v0.
    CHECK(refs({0x3c020017, 0x00641023, 0x245142c0}).empty());
    // daddu s2,zero,v0 and or s2,v0,zero are moves too.
    CHECK((refs({0x3c020017, 0x0002902d, 0x265142c0}) == Refs{{2, 0x1742c0}}));
    CHECK((refs({0x3c020017, 0x00409025, 0x265142c0}) == Refs{{2, 0x1742c0}}));
    // addu zero,v0,zero writes $zero, so v0 keeps its high half.
    CHECK((refs({0x3c020017, 0x00400021, 0x245142c0}) == Refs{{2, 0x1742c0}}));
}

// A coprocessor move to a general register and an MMI write clear what they write, nothing else.
void test_coprocessor_and_mmi_writes_clear_their_register() {
    using Refs = std::vector<std::pair<std::size_t, u32>>;

    // mfc1 v0,$f0 and an MMI with rd v0 overwrite v0.
    CHECK(refs({0x3c020017, 0x44020000, 0x245142c0}).empty());
    CHECK(refs({0x3c020017, 0x70001000, 0x245142c0}).empty());
    // mtc1 v0,$f0, mfc1 zero,$f0 and an MMI with rd 0 leave v0 alone.
    CHECK((refs({0x3c020017, 0x44820000, 0x245142c0}) == Refs{{2, 0x1742c0}}));
    CHECK((refs({0x3c020017, 0x44000000, 0x245142c0}) == Refs{{2, 0x1742c0}}));
    CHECK((refs({0x3c020017, 0x70000000, 0x245142c0}) == Refs{{2, 0x1742c0}}));
}

// A store through a tracked base is a reference and keeps the base; a load into $zero clears
// nothing.
void test_a_store_keeps_its_base_register() {
    using Refs = std::vector<std::pair<std::size_t, u32>>;

    // sw t0,0x10(v0) twice; addiu zero,v0,0x10 then sw again.
    CHECK((refs({0x3c020017, 0xac480010, 0xac480010}) == Refs{{1, 0x170010}, {2, 0x170010}}));
    CHECK((refs({0x3c020017, 0x24400010, 0xac480010}) == Refs{{1, 0x170010}, {2, 0x170010}}));
}

// A forward branch brings the registers set in its delay slot to its target, where the walk's own
// state wins.
void test_a_branch_carries_its_delay_slot_to_the_target() {
    using Refs = std::vector<std::pair<std::size_t, u32>>;

    // beq zero,zero,+2; lui v0,0x17 (delay slot); lui v0,0x3f80; addiu s1,v0,0x42c0 (target).
    CHECK((refs({0x10000002, 0x3c020017, 0x3c023f80, 0x245142c0}) == Refs{{3, 0x1742c0}}));
    // With lui v0,0x18 before the target, the walk's state wins.
    CHECK((refs({0x10000002, 0x3c020017, 0x3c020018, 0x245142c0}) == Refs{{3, 0x1842c0}}));
    // bc1t +2 is followed the same way.
    CHECK((refs({0x45010002, 0x3c020017, 0x3c023f80, 0x245142c0}) == Refs{{3, 0x1742c0}}));
    // Two branches to one target: the first one's state is kept.
    CHECK(
        (refs({0x10000004, 0x3c020017, 0x10000002, 0x3c020018, 0x3c023f80, 0x245142c0})
         == Refs{{5, 0x1742c0}})
    );
}

// A backward branch, or one past the code's end, carries nothing.
void test_a_branch_outside_the_code_carries_nothing() {
    CHECK(refs({0x1000ffff, 0x3c020017, 0x3c023f80, 0x245142c0}).empty());
    CHECK(refs({0x10000064, 0x3c020017, 0x3c023f80, 0x245142c0}).empty());
}

// With the same text a data address maps to itself, referenced or not; else an unreferenced one
// has no counterpart.
void test_data_of_an_unreferenced_address() {
    const std::vector<u32> code = {0x27bdfff0, 0x3c020017, 0x245142c0, 0x03e00008, 0};
    const LevelOverlay a = overlay_of(0x300000, code, {0x300000});
    const LevelOverlay b = overlay_of(0x301000, code, {0x301000});

    CHECK(Relocation(a, a).data(0x999) == 0x999u);
    CHECK(!Relocation(a, b).data(0x999));
}

// The reference is found at the same word of the counterpart, past an earlier one.
void test_data_follows_the_same_word_of_the_counterpart() {
    // lui v0,hi; addiu s1,v0,0x42c0; addiu s2,v0,0x5000; jr ra; nop.
    const LevelOverlay a = overlay_of(
        0x300000, {0x27bdfff0, 0x3c020017, 0x245142c0, 0x24525000, 0x03e00008, 0}, {0x300000}
    );
    const LevelOverlay b = overlay_of(
        0x301000, {0x27bdfff0, 0x3c020018, 0x245142c0, 0x24525000, 0x03e00008, 0}, {0x301000}
    );
    const Relocation r(a, b);

    CHECK(r.data(0x175000) == 0x185000u);
    CHECK(r.data(0x1742c0) == 0x1842c0u);
}

// A function of 27 words referring to an address at word 2; `last` is its word 20.
std::vector<u32> long_function(u32 lo, u32 last) {
    std::vector<u32> w(27, 0);

    w[0] = 0x27bdfff0;
    w[1] = 0x3c020017;
    w[2] = 0x24510000 | lo;
    w[20] = last;
    w[25] = 0x03e00008;

    return w;
}

// When the whole function differs, the 16 words past the reference still find it, once.
void test_data_falls_back_to_the_code_around_the_reference() {
    const LevelOverlay a = overlay_of(0x300000, long_function(0x42c0, 0), {0x300000});
    const LevelOverlay b = overlay_of(0x301000, long_function(0x42d0, 1), {0x301000});

    CHECK(Relocation(a, b).data(0x1742c0) == 0x1742d0u);
    // Found twice in the target, the code around the reference names no counterpart.
    std::vector<u32> twice = long_function(0x42d0, 1);
    const std::vector<u32> again = long_function(0x42e0, 1);

    twice.insert(twice.end(), again.begin(), again.end());
    const LevelOverlay c = overlay_of(0x301000, twice, {0x301000, 0x301000 + 27 * 4});

    CHECK(!Relocation(a, c).data(0x1742c0));
}

// A referencing function shorter than four words, or one the target lacks, finds nothing.
void test_data_without_a_matching_function() {
    // lui v0,0x17; addiu s1,v0,0x42c0; jr ra.
    const LevelOverlay short_ref =
        overlay_of(0x300000, {0x3c020017, 0x245142c0, 0x03e00008}, {0x300000});
    const LevelOverlay short_target =
        overlay_of(0x301000, {0x3c020017, 0x245142c0, 0x03e00008}, {0x301000});

    CHECK(!Relocation(short_ref, short_target).data(0x1742c0));
    const LevelOverlay a = overlay_of(0x300000, long_function(0x42c0, 0), {0x300000});
    const LevelOverlay other = overlay_of(0x301000, std::vector<u32>(27, 0x11111111), {0x301000});

    CHECK(!Relocation(a, other).data(0x1742c0));
}

// Every table and header offset bounds the blocks before it; a zero data size falls back to the
// size given.
void test_the_core_index_splits_every_kind_of_block() {
    ByteWriter idx;

    idx.resize(0x600);
    LevelCoreHeader h{};

    h.tfrags = 0x80;
    h.occlusion = 0x300;
    h.sky = 0x400;
    h.tie_classes = {1, 0x120};
    h.shrub_classes = {1, 0x140};
    h.textures_base_offset = 0x500;
    h.part_bank_offset = 0x580;
    h.fx_bank_offset = 0x600;
    h.ratchet_seqs = 0x200;
    h.gadget_count = 1;
    h.gadget_offset = 0x100;
    idx.put_at(0, h);
    idx.put_at(0x100, GadgetEntry{0x900, 5, 0, 0});
    idx.put_at(0x120, ClassEntry{0x680, 9, 0, 0, {}});
    idx.put_at(0x140, ShrubClassEntry{{0x6c0, 3, 0, 0, {}}, {}});
    idx.put_at<s32>(0x200, 0x700);
    const LevelCore core = parse_level_core(idx.bytes(), 0xa00);
    std::vector<std::string> names;

    names.reserve(core.blocks.size());

    // Name each block with its offset and size, in hex.
    for (const CoreBlock& b : core.blocks) {
        names.push_back(std::format("{}@{:x}+{:x}", b.name, b.offset, b.size));
    }

    CHECK(core.ratchet_seqs.size() == 256 && core.gadgets.size() == 1);
    CHECK(
        (names
         == std::vector<std::string>{
             "tfrags@80+280",
             "occlusion@300+100",
             "sky@400+100",
             "textures@500+80",
             "part_bank@580+80",
             "fx_bank@600+80",
             "tie_class/0009@680+40",
             "shrub_class/0003@6c0+40",
             "ratchet_seq/000@700+200",
             "gadget/0005@900+100"
         })
    );
}

// The tfrags run to the collision when there is no occlusion or sky, and have no block when they
// start past their end; a gadget count with no table offset reads no gadgets.
void test_the_tfrags_block_ends_at_the_next_section() {
    LevelCoreHeader h{};

    h.tfrags = 0x100;
    h.collision = 0x300;
    h.gadget_count = 1;
    const LevelCore to_collision =
        parse_level_core(ByteView(reinterpret_cast<const u8*>(&h), sizeof h), 0x400);

    CHECK(to_collision.gadgets.empty());
    CHECK(!to_collision.blocks.empty() && to_collision.blocks[0].name == "tfrags");
    CHECK(!to_collision.blocks.empty() && to_collision.blocks[0].size == 0x200);
    h.tfrags = 0x400;
    h.sky = 0x200;
    const LevelCore inverted =
        parse_level_core(ByteView(reinterpret_cast<const u8*>(&h), sizeof h), 0x800);

    CHECK(!inverted.blocks.empty() && inverted.blocks[0].name == "sky");
}

// A title world lump of 0x200 bytes with its data base at 0x100; `gs`, `scene` and `logo` are its
// header words 0, 0x20 and 0x21.
std::vector<u8> title_lump(s32 base, u32 gs, u32 scene, u32 logo) {
    ByteWriter t;

    t.resize(0x200);

    // Fill everything past the header with a pattern.
    for (std::size_t i = 0x88; i < 0x200; ++i) {
        t.bytes()[i] = static_cast<u8>(i);
    }

    t.put_at<u32>(0, gs);
    t.put_at<s32>(4, base);
    t.put_at<s32>(std::size_t{4} * 4, 0x10);  // tfrags
    t.put_at<s32>(std::size_t{4} * 5, 0x20);  // sky
    t.put_at<u32>(std::size_t{4} * 0x1f, 0x40);
    t.put_at<u32>(std::size_t{4} * 0x20, scene);
    t.put_at<u32>(std::size_t{4} * 0x21, logo);

    return std::move(t.bytes());
}

// The title world is cut at its data base into an index in the level layout and the data.
void test_a_title_world_splits_at_its_data_base() {
    const std::vector<u8> lump = title_lump(0x100, 0x90, 0x10, 0x30);
    const TitleWorld w = TitleWorld::parse(lump);

    CHECK(w.data.size() == 0x100 && w.data[0] == lump[0x100]);
    CHECK(w.index.size() == TitleWorld::kIndexTables + 0x100);
    CHECK(w.core.header.assets_decompressed_size == 0x100);
    CHECK(w.gs.size() == 0x70 && w.gs[0] == lump[0x90]);
    CHECK(w.gameplay.size() == 0xc0 && w.gameplay[0] == lump[0x140]);
    CHECK(w.scene.size() == 0x20 && w.scene[0] == lump[0x110]);
    std::vector<std::string> names;

    names.reserve(w.core.blocks.size());

    // Name each block with its offset and size, in hex.
    for (const CoreBlock& b : w.core.blocks) {
        names.push_back(std::format("{}@{:x}+{:x}", b.name, b.offset, b.size));
    }

    CHECK((names == std::vector<std::string>{"tfrags@10+10", "sky@20+e0"}));
}

// A GS image past the base and a logo before the scene leave both empty.
void test_a_title_world_with_inverted_parts_reads_them_empty() {
    const TitleWorld w = TitleWorld::parse(title_lump(0x100, 0x180, 0x10, 0x08));

    CHECK(w.gs.empty() && w.scene.empty());
}

// A data base of zero or past the lump's end is refused.
void test_a_title_world_with_a_bad_base_throws() {
    CHECK(throws([] { TitleWorld::parse(title_lump(0, 0x90, 0x10, 0x30)); }));
    CHECK(throws([] { TitleWorld::parse(title_lump(0x300, 0x90, 0x10, 0x30)); }));
}

// A negative camera or position track offset is refused.
void test_a_scene_chunk_with_a_negative_offset_throws() {
    CHECK(throws([] {
        std::vector<u8> c = synth_chunk({200, 1, 1, 4, {}, false});

        std::memset(c.data() + 0x10, 0xff, 4);
        parse_scene_chunk(std::move(c), 1, SceneRegion::Ntsc);
    }));
    CHECK(throws([] {
        std::vector<u8> c = synth_chunk({200, 1, 1, 4, {}, false});
        const u32 actor = ByteView(c).u32_at(0x14);

        std::memset(c.data() + actor + 12, 0xff, 4);
        parse_scene_chunk(std::move(c), 1, SceneRegion::Ntsc);
    }));
}

// A negative text offset leaves that language's subtitle empty; text with no NUL is refused.
void test_subtitle_text_offsets() {
    std::vector<u8> c = synth_chunk({200, 1, 1, 4, {}, true});
    const std::size_t base = ByteView(c).u32_at(4);

    std::memset(c.data() + base + 4, 0xff, 2);
    const SceneChunk s = parse_scene_chunk(c, 1, SceneRegion::Ntsc);

    CHECK(s.subtitles.size() == 1 && s.subtitles[0].text[0].empty());
    CHECK(s.subtitles.size() == 1 && s.subtitles[0].text[1] == "Hello");
    c.back() = 'x';
    CHECK(throws([&] { parse_scene_chunk(c, 1, SceneRegion::Ntsc); }));
}

}  // namespace

// Runs the lump reader checks.
// NOLINTNEXTLINE(bugprone-exception-escape): a test; an exception ends it, and ctest counts a failure
int main() {
    messages();
    volumes();
    saves();
    scenes();
    overlay_masking();
    core_index();
    lumps();
    test_a_jump_is_masked_to_its_opcode();
    test_a_lui_of_no_address_pairs_with_nothing();
    test_ori_zero_extends_and_addiu_sign_extends();
    test_register_moves_carry_a_high_half();
    test_coprocessor_and_mmi_writes_clear_their_register();
    test_a_store_keeps_its_base_register();
    test_a_branch_carries_its_delay_slot_to_the_target();
    test_a_branch_outside_the_code_carries_nothing();
    test_data_of_an_unreferenced_address();
    test_data_follows_the_same_word_of_the_counterpart();
    test_data_falls_back_to_the_code_around_the_reference();
    test_data_without_a_matching_function();
    test_the_core_index_splits_every_kind_of_block();
    test_the_tfrags_block_ends_at_the_next_section();
    test_a_title_world_splits_at_its_data_base();
    test_a_title_world_with_inverted_parts_reads_them_empty();
    test_a_title_world_with_a_bad_base_throws();
    test_a_scene_chunk_with_a_negative_offset_throws();
    test_subtitle_text_offsets();

    return openrac::test::result();
}
