// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Reads a multiplayer map file (map_file.h). Every read goes through Reader, which cannot leave its
// block, and every count is checked against the bytes that are left before anything is allocated.

#include "assets/online_map/map_file.h"

#include <algorithm>
#include <cmath>
#include <string_view>

namespace openrac::assets::online_map {
namespace {

// The file's first bytes.
constexpr std::string_view kMagic = "ORACMAP1";

// The header's size, a table row's size and what blocks start at a multiple of.
constexpr std::size_t kHeaderBytes = 96;
constexpr std::size_t kRowBytes = 16;
constexpr std::size_t kBlockAlign = 16;

// The room for a name, and the longest map name the game's box shows.
constexpr std::size_t kNameBytes = 32;
constexpr std::size_t kLongestName = 20;

// The most of each thing (the format's limits).
constexpr std::size_t kMostBlocks = 16;
constexpr std::size_t kFewestSpawns = 8;
constexpr std::size_t kMostSpawns = 64;
constexpr std::size_t kMostInstances = 4096;
constexpr std::size_t kMostPictures = 64;
constexpr std::size_t kMostMaterials = 512;
constexpr std::size_t kMostPoints = 1'000'000;
constexpr std::size_t kMostTriangles = 1'000'000;
constexpr std::size_t kMostDraws = 8192;
constexpr std::size_t kMostPieces = 4096;
constexpr u16 kSmallestSide = 8;
constexpr u16 kLargestSide = 512;

// How far from the middle of the world anything can be. The game's own maps stay under 1,024, and
// the collision's cells end at 131,072.
constexpr f32 kFarthest = 100'000.0f;

// The size of a menu picture's palette: 256 colours of 4 bytes.
constexpr std::size_t kPaletteBytes = 1024;

// Bytes of one record in the file.
constexpr std::size_t kObjectBytes = 56;
constexpr std::size_t kAreaBytes = 52;
constexpr std::size_t kInstanceBytes = 52;
constexpr std::size_t kStepBytes = 4;
constexpr std::size_t kPointBytes = 24;
constexpr std::size_t kDrawBytes = 12;
constexpr std::size_t kRunBytes = 8;
constexpr std::size_t kTriangleBytes = 12;

// Reads one block from its start to its end.
class Reader {
public:
    // Reads `bytes`, which errors call `name`.
    Reader(std::string_view name, ByteView bytes) : m_name(name), m_bytes(bytes) {}

    // Refuses the file, saying `what`, unless `good`.
    void need(bool good, std::string_view what) const {
        // The first wrong value ends the read.
        if (!good) {
            fail("{}: {}", m_name, what);
        }
    }

    // Returns the next value of T.
    template <typename T>
    T next() {
        const T value = m_bytes.read<T>(m_at, m_name);

        m_at += sizeof(T);

        return value;
    }

    // Returns the next float, which is a number no larger than `most` either way.
    f32 number(f32 most = kFarthest) {
        const f32 value = next<f32>();

        // A NaN fails this comparison too.
        need(std::abs(value) <= most, "a number that is not finite or is too large");

        return value;
    }

    // Fills `out` with the next floats, each no larger than `most` either way.
    template <std::size_t Count>
    void numbers(std::array<f32, Count>& out, f32 most = kFarthest) {
        for (f32& value : out) {
            value = number(most);
        }
    }

    // Fills `out` with the next bytes.
    template <std::size_t Count>
    void bytes(std::array<u8, Count>& out) {
        for (u8& value : out) {
            value = next<u8>();
        }
    }

    // Returns the next `length` bytes.
    ByteView take(std::size_t length) {
        const ByteView taken = m_bytes.sub(m_at, length, m_name);

        m_at += length;

        return taken;
    }

    // Skips `length` bytes, which must be zero.
    void zeros(std::size_t length) {
        const std::span<const u8> skipped = take(length).span();

        need(
            std::all_of(skipped.begin(), skipped.end(), [](u8 value) { return value == 0; }),
            "bytes that must be zero are not"
        );
    }

    // Skips the zeros up to a multiple of `to`.
    void align(std::size_t to) { zeros((to - m_at % to) % to); }

    // Checks that `count` records of `size` bytes can still follow.
    void room(std::size_t count, std::size_t size) const {
        need(count <= (m_bytes.size() - m_at) / size, "it ends too early");
    }

    // Checks that nothing is left.
    void end() const { need(m_at == m_bytes.size(), "bytes after its end"); }

private:
    std::string_view m_name;  // The block's tag, a literal of this file or the caller's text.
    ByteView m_bytes;         // The block, in the caller's bytes.
    std::size_t m_at = 0;     // Where the next read starts.
};

// Reads a name of kNameBytes: at most `longest` characters from space to ~, then zeros.
std::string read_name(Reader& in, std::size_t longest) {
    const ByteView raw = in.take(kNameBytes);
    std::size_t length = 0;

    // The name ends at the first zero.
    while (length < raw.size() && raw.span()[length] != 0) {
        in.need(
            raw.span()[length] >= ' ' && raw.span()[length] <= '~',
            "a name with a letter it cannot show"
        );
        ++length;
    }

    in.need(length <= longest, "a name that is too long");

    // Zeros to the end, so nothing hides behind a name.
    for (std::size_t n = length; n < raw.size(); ++n) {
        in.need(raw.span()[n] == 0, "bytes behind a name");
    }

    std::string name(length, '\0');

    std::transform(raw.data(), raw.data() + length, name.begin(), [](u8 letter) {
        return static_cast<char>(letter);
    });
    in.need(
        name.empty() || (name.front() != ' ' && name.back() != ' '),
        "a name with a space at its end"
    );

    return name;
}

// Reads `count` rising numbers below `below`, and the zeros after them.
std::vector<u16> read_rising(Reader& in, std::size_t count, std::size_t below) {
    std::vector<u16> numbers;

    in.room(count, sizeof(u16));
    numbers.reserve(count);

    for (std::size_t n = 0; n < count; ++n) {
        const u16 number = in.next<u16>();

        in.need(number < below, "it takes out something that is not there");
        in.need(numbers.empty() || numbers.back() < number, "numbers that do not rise");
        numbers.push_back(number);
    }

    in.align(sizeof(u32));

    return numbers;
}

// Checks that the changed `records` rise, are below `below` and are not in `gone`.
template <typename Record>
void check_changed(
    const Reader& in,
    const std::vector<Record>& records,
    const std::vector<u16>& gone,
    std::size_t below
) {
    int last = -1;

    for (const Record& record : records) {
        in.need(record.number < below, "it changes something that is not there");
        in.need(static_cast<int>(record.number) > last, "changes that do not rise");
        in.need(
            !std::binary_search(gone.begin(), gone.end(), record.number),
            "it changes something it takes out"
        );
        last = record.number;
    }
}

// Reads one object of a map with `count` of them.
Object read_object(Reader& in, std::size_t count) {
    // The largest scale and distance (the game's own are far smaller).
    constexpr f32 kLargestScale = 1000.0f;
    constexpr s32 kLargestDistance = 100'000;
    // The largest angle: a few turns, so a sine stays exact.
    constexpr f32 kLargestTurn = 100.0f;

    Object out;

    out.number = in.next<u16>();
    out.source = in.next<u16>();
    out.group = in.next<s16>();
    in.zeros(sizeof(u16));
    in.numbers(out.place);
    in.numbers(out.turn, kLargestTurn);
    out.scale = in.number(kLargestScale);
    out.draw_distance = in.next<s32>();
    out.update_distance = in.next<s32>();
    out.light = in.next<s32>();
    in.bytes(out.colour);
    in.zeros(sizeof(u8) + sizeof(u32));
    in.need(out.number < count && out.source < count, "an object that takes after nothing");
    in.need(out.group >= -1, "a group below -1");
    in.need(out.scale > 0.0f, "an object with no size");
    in.need(
        out.draw_distance >= -1 && out.draw_distance <= kLargestDistance
            && out.update_distance >= -1 && out.update_distance <= kLargestDistance,
        "a distance out of range"
    );

    return out;
}

// Reads the OBJS block.
Objects read_objects(Reader& in) {
    Objects out;

    out.base_count = in.next<u16>();
    const std::size_t deleted = in.next<u16>();
    const std::size_t changed = in.next<u16>();
    const std::size_t added = in.next<u16>();

    in.need(deleted <= out.base_count, "it takes out more than there is");
    in.need(out.base_count - deleted + added <= kMostObjects, "too many objects");
    out.deleted = read_rising(in, deleted, out.base_count);
    in.room(changed + added, kObjectBytes);

    for (std::size_t n = 0; n < changed; ++n) {
        out.changed.push_back(read_object(in, out.base_count));
    }

    for (std::size_t n = 0; n < added; ++n) {
        out.added.push_back(read_object(in, out.base_count));
    }

    check_changed(in, out.changed, out.deleted, out.base_count);

    return out;
}

// Reads one area.
Area read_area(Reader& in) {
    Area out;
    const u8 kind = in.next<u8>();

    in.need(kind < kAreaKinds, "an unknown kind of area");
    out.kind = static_cast<AreaKind>(kind);
    in.zeros(sizeof(u8));
    out.number = in.next<u16>();
    in.numbers(out.axes);
    in.numbers(out.centre);

    return out;
}

// Reads the AREA block.
Areas read_areas(Reader& in) {
    Areas out;
    const std::size_t changed = in.next<u16>();
    const std::size_t added = in.next<u16>();
    int last = -1;

    in.room(changed + added, kAreaBytes);

    for (std::size_t n = 0; n < changed; ++n) {
        const Area area = read_area(in);
        // Kind first, then number, as one rising value.
        const int place = static_cast<int>(area.kind) * 0x10000 + area.number;

        in.need(place > last, "changes that do not rise");
        last = place;
        out.changed.push_back(area);
    }

    for (std::size_t n = 0; n < added; ++n) {
        out.added.push_back(read_area(in));
    }

    return out;
}

// Reads the SPWN block.
std::vector<u16> read_spawns(Reader& in) {
    const std::size_t count = in.next<u16>();
    std::vector<u16> out;

    in.need(count >= kFewestSpawns && count <= kMostSpawns, "too few or too many spawn points");

    for (std::size_t n = 0; n < count; ++n) {
        const u16 box = in.next<u16>();

        in.need(std::find(out.begin(), out.end(), box) == out.end(), "a spawn point twice");
        out.push_back(box);
    }

    return out;
}

// Reads the SETT block.
Settings read_settings(Reader& in) {
    // Fog distances are kept 1,024 times larger than the world's.
    constexpr f32 kLargestValue = 1.0e9f;

    Settings out;

    in.bytes(out.background);
    in.zeros(sizeof(u8));
    in.bytes(out.fog);
    in.zeros(sizeof(u8));
    in.numbers(out.values, kLargestValue);

    return out;
}

// Reads the COLL block.
Collision read_collision(Reader& in) {
    // The kind of a step is in the top two bits of its first word.
    constexpr u32 kKindShift = 30;
    constexpr u32 kLengthMask = (1u << kKindShift) - 1;

    Collision out;

    in.bytes(out.digest);
    out.size = in.next<u32>();
    const std::size_t count = in.next<u32>();
    u64 made = 0;

    in.need(out.size <= kLargestFile, "too large a ground");
    in.room(count, kStepBytes);
    out.steps.reserve(count);

    for (std::size_t n = 0; n < count; ++n) {
        const u32 word = in.next<u32>();
        Step step;

        in.need(word >> kKindShift <= static_cast<u32>(StepKind::Zeros), "an unknown step");
        step.kind = static_cast<StepKind>(word >> kKindShift);
        step.length = word & kLengthMask;
        in.need(step.length > 0, "an empty step");
        made += step.length;
        // Checked at each step, so no copy can grow past the size.
        in.need(made <= out.size, "steps longer than the size");

        switch (step.kind) {
            // The maker's bytes follow, then zeros to a multiple of 4.
            case StepKind::Own: {
                const std::span<const u8> own = in.take(step.length).span();

                in.align(sizeof(u32));
                step.from = static_cast<u32>(out.own.size());
                out.own.insert(out.own.end(), own.begin(), own.end());
                break;
            }

            // The offset in the base map's block follows.
            case StepKind::Copy:
                step.from = in.next<u32>();
                break;

            // Nothing follows.
            case StepKind::Zeros:
                break;
        }

        out.steps.push_back(step);
    }

    in.need(made == out.size, "steps shorter than the size");

    return out;
}

// Whether a picture can have a side of `pixels`.
bool side_allowed(u16 pixels) {
    return pixels >= kSmallestSide && pixels <= kLargestSide && std::has_single_bit(pixels);
}

// Reads the pictures and materials of the TERR block.
void read_looks(Reader& in, std::size_t pictures, std::size_t materials, Ground& out) {
    // An RGBA pixel's bytes.
    constexpr std::size_t kPixelBytes = 4;

    for (std::size_t n = 0; n < pictures; ++n) {
        Picture picture;

        picture.width = in.next<u16>();
        picture.height = in.next<u16>();
        in.need(side_allowed(picture.width) && side_allowed(picture.height), "a picture's size");
        picture.pixels =
            in.take(std::size_t{picture.width} * picture.height * kPixelBytes).to_vector();
        out.pictures.push_back(std::move(picture));
    }

    for (std::size_t n = 0; n < materials; ++n) {
        Material material;

        material.picture = in.next<u16>();
        const u8 across = in.next<u8>();
        const u8 down = in.next<u8>();
        const bool own = (material.picture & kOwnPicture) != 0;

        // A base picture's number is checked against the player's own level later.
        in.need(!own || (material.picture ^ kOwnPicture) < pictures, "a picture that is not there");
        in.need(across <= 1 && down <= 1, "an unknown wrap");
        material.hold_across = across == 1;
        material.hold_down = down == 1;
        out.materials.push_back(material);
    }
}

// Reads the draws of the TERR block and the runs and triangles behind them.
void read_draws(Reader& in, std::size_t runs, std::size_t triangles, Ground& out) {
    std::vector<std::array<std::size_t, 2>> counts;
    std::size_t left_runs = runs;
    std::size_t left_triangles = triangles;

    for (Draw& draw : out.draws) {
        // The draw before this one, or this one when it is the first.
        const Draw& before = &draw == out.draws.data() ? draw : *(&draw - 1);

        draw.piece = in.next<u16>();
        draw.material = in.next<u16>();
        const std::size_t own_runs = in.next<u32>();
        const std::size_t own_triangles = in.next<u32>();

        in.need(draw.piece < kMostPieces && draw.piece >= before.piece, "pieces that do not rise");
        in.need(draw.material < out.materials.size(), "a material that is not there");
        in.need(
            own_runs <= left_runs && own_triangles <= left_triangles, "draws that do not add up"
        );
        left_runs -= own_runs;
        left_triangles -= own_triangles;
        counts.push_back({own_runs, own_triangles});
    }

    in.need(left_runs == 0 && left_triangles == 0, "draws that do not add up");
    in.room(runs, kRunBytes);

    for (std::size_t n = 0; n < out.draws.size(); ++n) {
        out.draws[n].runs.resize(counts[n][0]);

        for (Run& run : out.draws[n].runs) {
            run = {in.next<u32>(), in.next<u32>()};
            in.need(run.count > 0, "an empty run");
        }
    }

    in.room(triangles, kTriangleBytes);

    for (std::size_t n = 0; n < out.draws.size(); ++n) {
        out.draws[n].triangles.resize(counts[n][1]);

        for (std::array<u32, 3>& triangle : out.draws[n].triangles) {
            for (u32& point : triangle) {
                point = in.next<u32>();
                in.need(
                    (point & kBaseCorner) != 0 || point < out.points.size(),
                    "a point that is not there"
                );
            }
        }
    }
}

// Reads the TERR block.
Ground read_ground(Reader& in) {
    // The largest place in a picture: how often it can repeat.
    constexpr f32 kLargestPicturePlace = 100'000.0f;

    Ground out;

    in.bytes(out.base_digest);
    const std::size_t pictures = in.next<u16>();
    const std::size_t materials = in.next<u16>();
    const std::size_t points = in.next<u32>();
    const std::size_t draws = in.next<u32>();
    const std::size_t runs = in.next<u32>();
    const std::size_t triangles = in.next<u32>();

    in.need(
        pictures <= kMostPictures && materials <= kMostMaterials && points <= kMostPoints
            && draws <= kMostDraws && triangles <= kMostTriangles,
        "more than the game takes"
    );
    read_looks(in, pictures, materials, out);
    in.room(points, kPointBytes);
    out.points.resize(points);

    for (Point& point : out.points) {
        in.numbers(point.place);
        in.numbers(point.picture_place, kLargestPicturePlace);
        in.bytes(point.colour);
    }

    in.room(draws, kDrawBytes);
    out.draws.resize(draws);
    read_draws(in, runs, triangles, out);

    return out;
}

// Reads the TIES or SHRB block.
Instances read_instances(Reader& in) {
    Instances out;

    out.base_count = in.next<u16>();
    const std::size_t removed = in.next<u16>();
    const std::size_t changed = in.next<u16>();
    const std::size_t added = in.next<u16>();

    in.need(removed <= out.base_count, "it takes out more than there is");
    in.need(out.base_count - removed + added <= kMostInstances, "too many of them");
    out.removed = read_rising(in, removed, out.base_count);
    in.room(changed + added, kInstanceBytes);

    // The changed ones, then the added ones.
    for (std::size_t n = 0; n < changed + added; ++n) {
        Instance instance;

        instance.number = in.next<u16>();
        in.zeros(sizeof(u16));
        in.numbers(instance.matrix);
        in.need(instance.number < out.base_count, "one that takes after nothing");
        (n < changed ? out.changed : out.added).push_back(instance);
    }

    check_changed(in, out.changed, out.removed, out.base_count);

    return out;
}

// Reads the PHOT or PLAN block, a picture of `pixels` pixels.
MenuPicture read_menu_picture(Reader& in, std::size_t pixels) {
    MenuPicture out;

    out.palette = in.take(kPaletteBytes).to_vector();
    out.pixels = in.take(pixels).to_vector();

    return out;
}

// Reads block `tag` into `out`. Returns whether the block changes how the map plays or looks: the
// menu pictures alone make no map.
bool read_block(std::string_view tag, Reader& in, MapFile& out) {
    // One branch for each tag of the format.
    if (tag == "OBJS") {
        out.objects = read_objects(in);
    } else if (tag == "AREA") {
        out.areas = read_areas(in);
    } else if (tag == "SPWN") {
        out.spawns = read_spawns(in);
    } else if (tag == "SETT") {
        out.settings = read_settings(in);
    } else if (tag == "COLL") {
        out.collision = read_collision(in);
    } else if (tag == "TERR") {
        out.ground = read_ground(in);
    } else if (tag == "TIES") {
        out.ties = read_instances(in);
    } else if (tag == "SHRB") {
        out.shrubs = read_instances(in);
    } else if (tag == "PHOT") {
        out.photo = read_menu_picture(in, kPhotoWidth * kPhotoHeight);
        return false;
    } else if (tag == "PLAN") {
        out.plan = read_menu_picture(in, kPlanSide * kPlanSide);
        return false;
    } else {
        // A block a later version of the format added.
        fail("This map needs a newer OpenRAC");
    }

    return true;
}

// Reads the whole file. Throws AssetError at the first wrong value.
MapFile read_file(ByteView bytes) {
    Reader head("header", bytes);
    MapFile out;
    const ByteView magic = head.take(kMagic.size());

    head.need(
        std::equal(magic.data(), magic.data() + magic.size(), kMagic.begin()), "not a map file"
    );
    head.need(bytes.size() <= kLargestFile, "too large a file");
    head.need(head.next<u32>() == bytes.size(), "a file of another size than it says");
    out.base = head.next<u16>();
    head.need(out.base >= kFirstBase && out.base <= kLastBase, "no such base map");
    head.zeros(sizeof(u16));
    out.name = read_name(head, kLongestName);
    head.need(!out.name.empty(), "no name");
    out.maker = read_name(head, kNameBytes - 1);

    const std::size_t blocks = head.next<u32>();
    std::size_t at = kHeaderBytes + blocks * kRowBytes;
    std::vector<std::string> seen;
    bool changes = false;

    head.need(blocks > 0 && blocks <= kMostBlocks, "no blocks or too many");
    head.zeros(12);  // The header's last three words.

    // The blocks stand in the table's order with only zeros between them.
    for (std::size_t n = 0; n < blocks; ++n) {
        const std::span<const u8> letters = head.take(4).span();
        const std::string tag(letters.begin(), letters.end());
        const std::size_t offset = head.next<u32>();
        const std::size_t size = head.next<u32>();

        head.zeros(sizeof(u32));
        head.need(offset == at, "a block out of its place");
        head.need(std::find(seen.begin(), seen.end(), tag) == seen.end(), "a block twice");
        seen.push_back(tag);

        Reader block(tag, bytes.sub(offset, size, "block"));

        changes = read_block(tag, block, out) || changes;
        block.end();
        at = offset + size;

        // The last block ends the file; before another there are zeros.
        if (n + 1 < blocks) {
            const std::size_t gap = (kBlockAlign - at % kBlockAlign) % kBlockAlign;

            Reader("header", bytes.sub(at, gap, "gap")).zeros(gap);
            at += gap;
        }
    }

    head.need(at == bytes.size(), "bytes after the last block");
    head.need(changes, "it changes nothing");

    return out;
}

}  // namespace

Result<MapFile> read_map(ByteView bytes) {
    // Every wrong value throws; running out of memory refuses the file too.
    try {
        return read_file(bytes);
    } catch (const std::exception& error) {
        return unexpected({error.what()});
    }
}

}  // namespace openrac::assets::online_map
