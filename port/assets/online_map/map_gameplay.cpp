// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Rebuilds the gameplay data's object, area and settings sections for a custom map
// (map_gameplay.h). The file starts with one word for each section, its offset or 0. An object's
// own settings sit in a block of the pvar data; a list of links names the words in those blocks
// that hold another object's number, and a list of pointers the words the game turns into
// addresses. Both must follow when objects come and go.

#include "assets/online_map/map_gameplay.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <numeric>
#include <set>

namespace openrac::assets::online_map {
namespace {

// The sections' words in the header (measured on every level: 40 words, the first section after
// them).
constexpr std::size_t kHeaderWords = 40;
constexpr std::size_t kSettings = 0x00;
constexpr std::size_t kLightSets = 0x04;
constexpr std::size_t kObjects = 0x4C;
constexpr std::size_t kGroups = 0x50;
constexpr std::size_t kShared = 0x54;
constexpr std::size_t kLinks = 0x58;
constexpr std::size_t kBlocks = 0x5C;
constexpr std::size_t kBlockData = 0x60;
constexpr std::size_t kPointers = 0x64;
constexpr std::size_t kAreas = 0x68;  // One word for each kind of area from here.

// A table's own header, and what sections start at a multiple of.
constexpr std::size_t kTableHead = 0x10;
constexpr std::size_t kAlign = 0x10;

// An object's record: its size and its fields' offsets (extractor/games.py, GC_UYA_FIELDS).
constexpr std::size_t kObjectBytes = 0x88;
constexpr std::size_t kSpawnId = 0x10;
constexpr std::size_t kClass = 0x28;
constexpr std::size_t kScale = 0x2C;
constexpr std::size_t kDrawDistance = 0x30;
constexpr std::size_t kUpdateDistance = 0x34;
constexpr std::size_t kPlace = 0x40;
constexpr std::size_t kTurn = 0x4C;
constexpr std::size_t kGroup = 0x58;
constexpr std::size_t kBlock = 0x68;
constexpr std::size_t kColour = 0x74;
constexpr std::size_t kLight = 0x80;

// How many spawn ids there are; the game remembers an object by its own.
constexpr s32 kSpawnIds = 2048;

// The object that sets a multiplayer map up, and where its block names other objects and the
// spawn points (OpenRAC Editor's multiplayer.py).
constexpr s32 kSetupClass = 4202;
constexpr std::size_t kSetupSpawns = 0x200;
constexpr std::size_t kSpawnSlots = 64;
constexpr std::array<std::size_t, 12> kSetupObjects{
    0x40, 0x44, 0x60, 0x64, 0x68, 0x6C, 0x70, 0x74, 0x78, 0x7C, 0x1B0, 0x1B4
};

// An area's record: its size, then its last word, which stays.
constexpr std::size_t kAreaBytes = 0x80;
constexpr std::size_t kAreaTail = 0x7C;

// Returns `value` rounded up to a multiple of kAlign.
std::size_t aligned(std::size_t value) {
    return (value + kAlign - 1) / kAlign * kAlign;
}

// Writes `value` at `at` of `out`; throws when it does not fit.
template <typename T>
void put(std::vector<u8>& out, std::size_t at, T value) {
    ByteView(out).check(at, sizeof(T), "gameplay data");
    std::memcpy(out.data() + at, &value, sizeof(T));
}

// Adds the bytes of `value` at the end of `out`.
template <typename T>
void append(std::vector<u8>& out, T value) {
    out.resize(out.size() + sizeof(T));
    std::memcpy(out.data() + out.size() - sizeof(T), &value, sizeof(T));
}

// Throws the error `what` unless `good`.
void need(bool good, const char* what) {
    // The first thing that does not fit ends the work.
    if (!good) {
        fail("{}", what);
    }
}

// A place in an object's block: the block's number and the offset in it.
struct BlockWord {
    s32 block = 0;
    s32 offset = 0;
};

// Where a block of the pvar data is.
struct BlockPlace {
    s32 start = 0;
    s32 size = 0;
};

// The gameplay data being changed.
class Gameplay {
public:
    // Takes a copy of the base map's data.
    explicit Gameplay(ByteView base) : m_bytes(base.to_vector()) {
        base.check(0, kHeaderWords * sizeof(s32), "gameplay data");
    }

    // Returns where the section of header word `word` starts, 0 when the level has none.
    [[nodiscard]] std::size_t start(std::size_t word) const {
        const s32 at = view().read<s32>(word, "gameplay data");

        need(at >= 0 && static_cast<std::size_t>(at) <= m_bytes.size(), "a section past the end");

        return static_cast<std::size_t>(at);
    }

    // Returns where that section ends: the next one's start, or the end.
    [[nodiscard]] std::size_t end(std::size_t word) const {
        const std::size_t own = start(word);
        std::size_t out = m_bytes.size();

        // The nearest start after its own.
        for (std::size_t n = 0; n < kHeaderWords; ++n) {
            const std::size_t other = start(n * sizeof(s32));

            out = other > own ? std::min(out, other) : out;
        }

        return out;
    }

    // Returns the section's bytes; empty when the level has none.
    [[nodiscard]] ByteView section(std::size_t word) const {
        const std::size_t at = start(word);

        return at == 0 ? ByteView() : view().sub(at, end(word) - at);
    }

    // Puts `data` in the section's place when it fits there, else at the end of the file.
    void replace(std::size_t word, const std::vector<u8>& data) {
        const std::size_t at = start(word);
        const std::size_t limit = end(word);

        need(at != 0, "the base map lacks a section");

        // It fits: the rest of its room becomes zeros.
        if (data.size() <= limit - at) {
            const auto from = m_bytes.begin() + static_cast<std::ptrdiff_t>(at);

            std::fill(from, m_bytes.begin() + static_cast<std::ptrdiff_t>(limit), u8{0});
            std::copy(data.begin(), data.end(), from);
            return;
        }

        m_bytes.resize(aligned(m_bytes.size()));
        put(m_bytes, word, static_cast<s32>(m_bytes.size()));
        m_bytes.insert(m_bytes.end(), data.begin(), data.end());
        m_bytes.resize(aligned(m_bytes.size()));
    }

    // Returns the whole data.
    [[nodiscard]] ByteView view() const { return m_bytes; }

    // Returns the whole data to write into.
    [[nodiscard]] std::vector<u8>& bytes() { return m_bytes; }

private:
    std::vector<u8> m_bytes;
};

// Returns the records of the table at `word`, `size` bytes each.
std::vector<std::vector<u8>> read_table(
    const Gameplay& gameplay, std::size_t word, std::size_t size
) {
    const ByteView section = gameplay.section(word);
    std::vector<std::vector<u8>> out;

    // A kind the level has none of.
    if (section.empty()) {
        return out;
    }

    const s32 count = section.read<s32>(0, "table");

    need(count >= 0, "a table with a negative count");

    for (std::size_t n = 0; n < static_cast<std::size_t>(count); ++n) {
        out.push_back(section.sub(kTableHead + n * size, size, "table").to_vector());
    }

    return out;
}

// Returns the table at `word` with `records`, the rest of its header kept.
std::vector<u8> write_table(
    const Gameplay& gameplay, std::size_t word, const std::vector<std::vector<u8>>& records
) {
    std::vector<u8> out = gameplay.section(word).sub(0, kTableHead, "table").to_vector();

    put(out, 0, static_cast<s32>(records.size()));

    for (const std::vector<u8>& record : records) {
        out.insert(out.end(), record.begin(), record.end());
    }

    return out;
}

// The objects of a map and what belongs to them, taken apart.
struct ObjectSections {
    std::vector<std::vector<u8>> records;
    std::vector<std::vector<u16>> groups;  // Each group's objects, by their numbers.
    std::vector<BlockWord> links;
    std::vector<BlockWord> pointers;
    std::vector<BlockPlace> blocks;
    std::vector<u8> data;  // All blocks' bytes.
};

// Reads a list of block words, which ends at a negative block.
std::vector<BlockWord> read_words(const Gameplay& gameplay, std::size_t word) {
    const ByteView section = gameplay.section(word);
    std::vector<BlockWord> out;

    // The end mark ends the list; the reads end it with an error when there is none.
    for (std::size_t at = 0; !section.empty(); at += sizeof(BlockWord)) {
        const BlockWord entry = section.read<BlockWord>(at, "links");

        // The end mark.
        if (entry.block < 0) {
            break;
        }

        out.push_back(entry);
    }

    return out;
}

// Returns the list `words` with its end mark.
std::vector<u8> write_words(const std::vector<BlockWord>& words) {
    std::vector<u8> out;

    for (const BlockWord& entry : words) {
        append(out, entry);
    }

    append(out, BlockWord{-1, -1});

    return out;
}

// Reads the groups: a count, the members' size, an offset for each group, then the members, the
// last of a group with its top bit set.
std::vector<std::vector<u16>> read_groups(const Gameplay& gameplay) {
    const ByteView section = gameplay.section(kGroups);
    std::vector<std::vector<u16>> out;

    // A level without groups.
    if (section.empty()) {
        return out;
    }

    const s32 count = section.read<s32>(0, "groups");

    need(count >= 0 && static_cast<std::size_t>(count) <= section.size() / sizeof(s32), "groups");

    const std::size_t members = kTableHead + static_cast<std::size_t>(count) * sizeof(s32);

    for (std::size_t n = 0; n < static_cast<std::size_t>(count); ++n) {
        const s32 offset = section.read<s32>(kTableHead + n * sizeof(s32), "groups");
        std::vector<u16> group;

        // The top bit ends a group; a group with no list has a negative offset.
        for (std::size_t at = 0; offset >= 0; at += sizeof(u16)) {
            const u16 member =
                section.read<u16>(members + static_cast<std::size_t>(offset) + at, "groups");

            group.push_back(member & 0x7FFF);

            // The group's last object.
            if ((member & 0x8000) != 0) {
                break;
            }
        }

        out.push_back(std::move(group));
    }

    return out;
}

// Returns the groups section of `groups`.
std::vector<u8> write_groups(const std::vector<std::vector<u16>>& groups) {
    std::vector<u8> members;
    std::vector<s32> offsets;

    for (const std::vector<u16>& group : groups) {
        offsets.push_back(group.empty() ? -1 : static_cast<s32>(members.size()));

        for (std::size_t n = 0; n < group.size(); ++n) {
            const u32 last = n + 1 == group.size() ? 0x8000u : 0u;

            append(members, static_cast<u16>(group[n] | last));
        }
    }

    // The members' size takes in the zeros that end the section at a multiple of 16.
    const std::size_t before = kTableHead + offsets.size() * sizeof(s32);

    members.resize(aligned(before + members.size()) - before);

    std::vector<u8> out;

    append(out, static_cast<s32>(groups.size()));
    append(out, static_cast<s32>(members.size()));
    append(out, u64{0});

    for (const s32 offset : offsets) {
        append(out, offset);
    }

    out.insert(out.end(), members.begin(), members.end());

    return out;
}

// Reads the objects and their sections, and checks that every number in them has its target.
ObjectSections read_objects(const Gameplay& gameplay) {
    ObjectSections out;

    out.records = read_table(gameplay, kObjects, kObjectBytes);
    out.groups = read_groups(gameplay);
    out.links = read_words(gameplay, kLinks);
    out.pointers = read_words(gameplay, kPointers);
    out.data = gameplay.section(kBlockData).to_vector();

    // The table of blocks has no count: as many as its room holds.
    const ByteView table = gameplay.section(kBlocks);

    for (std::size_t n = 0; n < table.size() / sizeof(BlockPlace); ++n) {
        out.blocks.push_back(table.read<BlockPlace>(n * sizeof(BlockPlace), "blocks"));
    }

    const ByteView shared = gameplay.section(kShared);

    // No online map has shared blocks, so copying an object never has to copy one.
    need(shared.empty() || shared.read<s32>(sizeof(s32), "shared") == 0, "shared blocks");

    for (const std::vector<BlockWord>* words : {&out.links, &out.pointers}) {
        for (const BlockWord& entry : *words) {
            const auto block = static_cast<std::size_t>(entry.block);

            need(block < out.blocks.size() && entry.offset >= 0, "a link without its block");

            // Both parts were checked against the data's size, so the sum is small.
            ByteView(out.data).check(
                static_cast<std::size_t>(out.blocks[block].start)
                    + static_cast<std::size_t>(entry.offset),
                sizeof(s32),
                "links"
            );
        }
    }

    return out;
}

// Returns the value of T at `at` of the object record `record`.
template <typename T>
T field(const std::vector<u8>& record, std::size_t at) {
    return ByteView(record).read<T>(at, "object");
}

// Copies block `number` with its links and pointers to the end of the data. Returns the copy's
// number, or -1 when `number` names none.
s32 copy_block(ObjectSections& sections, s32 number) {
    // An object without settings of its own.
    if (number < 0) {
        return -1;
    }

    need(static_cast<std::size_t>(number) < sections.blocks.size(), "an object without its block");

    const BlockPlace old = sections.blocks[static_cast<std::size_t>(number)];

    need(old.start >= 0 && old.size >= 0, "a block out of place");

    const std::vector<u8> bytes =
        ByteView(sections.data)
            .sub(static_cast<std::size_t>(old.start), static_cast<std::size_t>(old.size), "block")
            .to_vector();
    const auto copy = static_cast<s32>(sections.blocks.size());

    sections.data.resize(aligned(sections.data.size()));
    sections.blocks.push_back({static_cast<s32>(sections.data.size()), old.size});
    sections.data.insert(sections.data.end(), bytes.begin(), bytes.end());

    for (std::vector<BlockWord>* words : {&sections.links, &sections.pointers}) {
        // Only the words that were there before the copy.
        const std::size_t count = words->size();

        for (std::size_t n = 0; n < count; ++n) {
            const BlockWord entry = (*words)[n];

            // One of this block's words: the copy has it too.
            if (entry.block == number) {
                words->push_back({copy, entry.offset});
            }
        }
    }

    return copy;
}

// The object that sets the map up.
struct Setup {
    std::size_t number = 0;  // Its place in the table.
    std::size_t block = 0;   // Where its block starts in the pvar data.
    std::set<s32> named;     // The objects its block names.
};

// Finds the setup object of `sections`; the map needs exactly one.
Setup find_setup(const ObjectSections& sections) {
    std::optional<Setup> out;

    for (std::size_t n = 0; n < sections.records.size(); ++n) {
        // Every other object.
        if (field<s32>(sections.records[n], kClass) != kSetupClass) {
            continue;
        }

        need(!out.has_value(), "two setup objects");
        out = Setup{n, 0, {}};
    }

    need(out.has_value(), "no setup object");

    const s32 block = field<s32>(sections.records[out->number], kBlock);

    need(
        block >= 0 && static_cast<std::size_t>(block) < sections.blocks.size(),
        "a setup object without its block"
    );

    const BlockPlace place = sections.blocks[static_cast<std::size_t>(block)];

    need(
        place.start >= 0
            && place.size >= static_cast<s32>(kSetupSpawns + kSpawnSlots * sizeof(s32)),
        "a setup object without spawn points"
    );
    out->block = static_cast<std::size_t>(place.start);

    for (const std::size_t word : kSetupObjects) {
        out->named.insert(ByteView(sections.data).read<s32>(out->block + word, "setup"));
    }

    return *out;
}

// Writes the values of `object` into `record`. `lights` are the light sets objects can name.
void write_values(std::vector<u8>& record, const Object& object, const std::set<s32>& lights) {
    need(lights.contains(object.light), "a light the base map does not have");
    put(record, kPlace, object.place);
    put(record, kTurn, object.turn);
    put(record, kScale, object.scale);
    put(record, kDrawDistance, object.draw_distance);
    put(record, kUpdateDistance, object.update_distance);
    put(record, kGroup, static_cast<s32>(object.group));
    put(record, kLight, object.light);

    // Each colour has a word of its own.
    for (std::size_t n = 0; n < object.colour.size(); ++n) {
        put(record, kColour + n * sizeof(s32), static_cast<s32>(object.colour[n]));
    }
}

// Rebuilds the table of objects with the map's changes.
class ObjectEdit {
public:
    // Takes the base map's sections apart. `map` must outlive the edit.
    ObjectEdit(const Objects& map, const Gameplay& gameplay)
        : m_map(map),
          m_sections(read_objects(gameplay)),
          m_setup(find_setup(m_sections)) {
        need(m_sections.records.size() == map.base_count, "the map is for another base map");

        const ByteView light_sets = gameplay.section(kLightSets);
        const s32 sets = light_sets.empty() ? 0 : light_sets.read<s32>(0, "lights");

        // The base map's own objects have a few values that name no set.
        for (const std::vector<u8>& record : m_sections.records) {
            m_lights.insert(field<s32>(record, kLight));
            m_spawn_ids.insert(field<s32>(record, kSpawnId));
        }

        for (s32 n = 0; n < std::min(sets, 64); ++n) {
            m_lights.insert(n);
        }
    }

    // Makes the changes and writes the sections into `gameplay`.
    void apply(Gameplay& gameplay) {
        m_base = m_sections.records;
        change();
        remove();
        add();
        relink();
        gameplay.replace(kObjects, write_table(gameplay, kObjects, m_sections.records));
        gameplay.replace(kLinks, write_words(m_sections.links));
        gameplay.replace(kPointers, write_words(m_sections.pointers));

        // A level without groups stays without.
        if (!m_sections.groups.empty()) {
            gameplay.replace(kGroups, write_groups(m_sections.groups));
        }

        std::vector<u8> table;

        for (const BlockPlace& block : m_sections.blocks) {
            append(table, block);
        }

        gameplay.replace(kBlocks, table);
        gameplay.replace(kBlockData, m_sections.data);
    }

private:
    // Whether the map's setup names object `number`, or it is the setup.
    [[nodiscard]] bool fixed(std::size_t number) const {
        return number == m_setup.number || m_setup.named.contains(static_cast<s32>(number));
    }

    // Checks that `group` is one of the map's, or -1.
    void check_group(s16 group) const {
        need(group < static_cast<int>(m_sections.groups.size()), "a group the base map lacks");
    }

    // Gives `record` the class and a copy of the settings of the base map's object `source`.
    void take_after(std::vector<u8>& record, u16 source) {
        const std::vector<u8>& model = m_base[source];

        need(!fixed(source), "a copy of the map's setup");
        put(record, kClass, field<s32>(model, kClass));
        put(record, kBlock, copy_block(m_sections, field<s32>(model, kBlock)));
    }

    // Changes the objects that stay.
    void change() {
        for (const Object& object : m_map.changed) {
            std::vector<u8>& record = m_sections.records[object.number];
            const s32 group = field<s32>(record, kGroup);

            check_group(object.group);

            // Another class: it takes the settings of an object of that class.
            if (object.source != object.number) {
                need(!fixed(object.number), "another class for a part of the map's setup");
                take_after(record, object.source);
            }

            // Another group: it moves between the lists.
            if (object.group != group) {
                leave_group(group, object.number);
                join_group(object.group, object.number);
            }

            write_values(record, object, m_lights);
        }
    }

    // Takes object `number` out of `group`'s list.
    void leave_group(s32 group, u16 number) {
        // It was in none.
        if (group >= 0 && static_cast<std::size_t>(group) < m_sections.groups.size()) {
            std::erase(m_sections.groups[static_cast<std::size_t>(group)], number);
        }
    }

    // Puts object `number` into `group`'s list.
    void join_group(s32 group, u16 number) {
        // -1 is no group.
        if (group >= 0) {
            m_sections.groups[static_cast<std::size_t>(group)].push_back(number);
        }
    }

    // Takes the deleted objects out and gives the others their new numbers.
    void remove() {
        std::vector<std::vector<u8>> kept;

        for (std::size_t n = 0; n < m_sections.records.size(); ++n) {
            const bool gone = std::binary_search(m_map.deleted.begin(), m_map.deleted.end(), n);

            // Out of the table: nothing may name it any more (relink).
            if (gone) {
                need(!fixed(n), "a part of the map's setup is deleted");
                m_places.push_back(-1);
                continue;
            }

            m_places.push_back(static_cast<s32>(kept.size()));
            kept.push_back(std::move(m_sections.records[n]));
        }

        m_sections.records = std::move(kept);

        for (std::vector<u16>& group : m_sections.groups) {
            std::vector<u16> members;

            for (const u16 member : group) {
                need(member < m_places.size(), "a group with an object that is not there");

                // The deleted ones leave their group.
                if (m_places[member] >= 0) {
                    members.push_back(static_cast<u16>(m_places[member]));
                }
            }

            group = std::move(members);
        }
    }

    // Adds the new objects at the end of the table.
    void add() {
        s32 spawn_id = 0;

        for (const Object& object : m_map.added) {
            std::vector<u8> record = m_base[object.number];

            check_group(object.group);
            take_after(record, object.source);
            write_values(record, object, m_lights);

            // The lowest spawn id nothing has: the same on every player's machine.
            while (m_spawn_ids.contains(spawn_id)) {
                ++spawn_id;
            }

            need(spawn_id < kSpawnIds, "no spawn id is left for an added object");
            m_spawn_ids.insert(spawn_id);
            put(record, kSpawnId, spawn_id);
            join_group(object.group, static_cast<u16>(m_sections.records.size()));
            m_sections.records.push_back(std::move(record));
        }
    }

    // Gives the links the objects' new numbers. A deleted object that something still names
    // refuses the map: the game would follow the link to nothing.
    void relink() {
        std::set<s32> used;

        for (const std::vector<u8>& record : m_sections.records) {
            used.insert(field<s32>(record, kBlock));
        }

        for (const BlockWord& entry : m_sections.links) {
            const std::size_t at =
                static_cast<std::size_t>(
                    m_sections.blocks[static_cast<std::size_t>(entry.block)].start
                )
                + static_cast<std::size_t>(entry.offset);
            const s32 number = ByteView(m_sections.data).read<s32>(at, "links");

            // A link to nothing, as the level has it.
            if (number < 0) {
                continue;
            }

            need(static_cast<std::size_t>(number) < m_places.size(), "a link to nothing");
            const s32 place = m_places[static_cast<std::size_t>(number)];

            need(
                place >= 0 || !used.contains(entry.block), "it deletes an object another one needs"
            );
            put(m_sections.data, at, place);
        }
    }

    const Objects& m_map;                 // The changes; the caller's.
    ObjectSections m_sections;            // The sections as they change.
    Setup m_setup;                        // The setup object, in the base map's numbers.
    std::set<s32> m_lights;               // The light values an object can have.
    std::set<s32> m_spawn_ids;            // The spawn ids in use.
    std::vector<std::vector<u8>> m_base;  // The base map's records.
    std::vector<s32> m_places;            // Each base object's new number, -1 for a deleted one.
};

// The length of the axis at `axis`.
double length_of(const std::array<double, 3>& axis) {
    return std::sqrt(axis[0] * axis[0] + axis[1] * axis[1] + axis[2] * axis[2]);
}

// Returns the turn, in the game's three angles, of an area with the unit axes `axes`.
std::array<f32, 3> turn_of(const std::array<std::array<double, 3>, 3>& axes) {
    // Closer to straight up or down than this, the other two angles are one.
    constexpr double kStraight = 0.999999;

    const double up = std::clamp(-axes[0][2], -1.0, 1.0);

    // Straight up or down: all the turn goes to the first angle.
    if (std::abs(up) >= kStraight) {
        return {
            static_cast<f32>(std::atan2(-axes[2][1], axes[1][1])),
            static_cast<f32>(std::asin(up)),
            0.0f
        };
    }

    return {
        static_cast<f32>(std::atan2(axes[1][2], axes[2][2])),
        static_cast<f32>(std::asin(up)),
        static_cast<f32>(std::atan2(axes[0][1], axes[0][0]))
    };
}

// Writes `area` into the record `out`: the axes and the centre, the inverse and the angles.
void write_area(std::vector<u8>& out, const Area& area) {
    // An area flatter than this has no inverse.
    constexpr double kFlat = 1.0e-9;
    // The rows of the record are four words; the fourth stays.
    constexpr std::size_t kRow = 4 * sizeof(f32);
    constexpr std::size_t kInverse = 0x40;
    constexpr std::size_t kAngles = 0x70;

    std::array<std::array<double, 3>, 3> axes{};
    std::array<std::array<double, 3>, 3> units{};

    for (std::size_t row = 0; row < 3; ++row) {
        for (std::size_t column = 0; column < 3; ++column) {
            axes[row][column] = static_cast<double>(area.axes[row * 3 + column]);
        }

        const double length = length_of(axes[row]);

        need(length > kFlat, "an area with no size");

        for (std::size_t column = 0; column < 3; ++column) {
            units[row][column] = axes[row][column] / length;
        }

        put(out,
            row * kRow,
            std::array<f32, 3>{area.axes[row * 3], area.axes[row * 3 + 1], area.axes[row * 3 + 2]});
    }

    put(out, 3 * kRow, area.centre);

    // The cofactors of row and column, by the two that are left of each.
    const auto cofactor = [&axes](std::size_t row, std::size_t column) {
        const std::size_t down = (row + 1) % 3;
        const std::size_t below = (row + 2) % 3;
        const std::size_t right = (column + 1) % 3;
        const std::size_t beyond = (column + 2) % 3;
        return axes[down][right] * axes[below][beyond] - axes[down][beyond] * axes[below][right];
    };
    const double volume =
        axes[0][0] * cofactor(0, 0) + axes[0][1] * cofactor(0, 1) + axes[0][2] * cofactor(0, 2);

    need(std::abs(volume) > kFlat, "an area with no size");

    for (std::size_t row = 0; row < 3; ++row) {
        std::array<f32, 3> inverse{};

        for (std::size_t column = 0; column < 3; ++column) {
            inverse[column] = static_cast<f32>(cofactor(column, row) / volume);
            need(std::isfinite(inverse[column]), "an area with no size");
        }

        put(out, kInverse + row * kRow, inverse);
    }

    put(out, kAngles, turn_of(units));
}

// Returns the record an added area starts from: the area it copies, or an empty one.
std::vector<u8> new_area(const std::vector<std::vector<u8>>& table, u16 number) {
    // The fourth word of the centre's row in nearly every area of the disc.
    constexpr f32 kCentreWord = 0.01f;
    constexpr std::size_t kCentreWordAt = 0x3C;

    // A copy keeps the words an area's place does not give.
    if (number != kNoArea) {
        need(number < table.size(), "a copy of an area that is not there");
        return table[number];
    }

    std::vector<u8> out(kAreaBytes);

    put(out, kCentreWordAt, kCentreWord);
    put(out, kAreaTail, u32{0});

    return out;
}

// Puts the map's areas into the four area tables.
void apply_areas(const Areas& areas, Gameplay& gameplay) {
    // More areas of one kind than any level has.
    constexpr std::size_t kMostAreas = 4096;

    for (std::size_t kind = 0; kind < kAreaKinds; ++kind) {
        const std::size_t word = kAreas + kind * sizeof(s32);
        std::vector<std::vector<u8>> table = read_table(gameplay, word, kAreaBytes);
        const std::vector<std::vector<u8>> base = table;
        bool changed = false;

        for (const Area& area : areas.changed) {
            // Another kind's.
            if (static_cast<std::size_t>(area.kind) != kind) {
                continue;
            }

            need(area.number < base.size(), "it changes an area that is not there");
            write_area(table[area.number], area);
            changed = true;
        }

        for (const Area& area : areas.added) {
            // Another kind's.
            if (static_cast<std::size_t>(area.kind) != kind) {
                continue;
            }

            std::vector<u8> record = new_area(base, area.number);

            write_area(record, area);
            table.push_back(std::move(record));
            changed = true;
        }

        need(table.size() <= std::max(kMostAreas, base.size()), "too many areas");

        // A table nothing changed keeps its bytes, also when the level has none.
        if (changed) {
            gameplay.replace(word, write_table(gameplay, word, table));
        }
    }
}

// Writes the spawn points into the setup object's block.
void apply_spawns(const std::vector<u16>& spawns, Gameplay& gameplay) {
    const std::size_t boxes = read_table(gameplay, kAreas, kAreaBytes).size();
    const Setup setup = find_setup(read_objects(gameplay));
    const std::size_t at = gameplay.start(kBlockData) + setup.block + kSetupSpawns;

    for (std::size_t n = 0; n < kSpawnSlots; ++n) {
        const bool used = n < spawns.size();

        need(!used || spawns[n] < boxes, "a spawn point without its box");
        put(gameplay.bytes(), at + n * sizeof(s32), used ? static_cast<s32>(spawns[n]) : s32{-1});
    }
}

// Writes the sky, the fog and the death height.
void apply_settings(const Settings& settings, Gameplay& gameplay) {
    // Two colours of three words each, then the five values.
    constexpr std::size_t kFogColour = 3 * sizeof(s32);
    constexpr std::size_t kValues = 6 * sizeof(s32);

    const std::size_t at = gameplay.start(kSettings);

    need(at != 0, "the base map lacks its settings");

    for (std::size_t n = 0; n < 3; ++n) {
        put(gameplay.bytes(), at + n * sizeof(s32), static_cast<s32>(settings.background[n]));
        put(gameplay.bytes(), at + kFogColour + n * sizeof(s32), static_cast<s32>(settings.fog[n]));
    }

    put(gameplay.bytes(), at + kValues, settings.values);
}

}  // namespace

Result<std::vector<u8>> apply_gameplay(const MapFile& map, ByteView base) {
    // Every number that does not fit the base map throws.
    try {
        Gameplay gameplay(base);

        // Objects first: the other parts change nothing they read.
        if (map.objects.has_value()) {
            ObjectEdit(*map.objects, gameplay).apply(gameplay);
        }

        // Areas before the spawn points, which can name an added box.
        if (map.areas.has_value()) {
            apply_areas(*map.areas, gameplay);
        }

        // No list keeps the base map's.
        if (!map.spawns.empty()) {
            apply_spawns(map.spawns, gameplay);
        }

        // No settings keep the base map's.
        if (map.settings.has_value()) {
            apply_settings(*map.settings, gameplay);
        }

        const std::size_t size = gameplay.view().size();

        need(
            size <= kLargestGameplay && size <= base.size() + kMostAddedGameplay,
            "more objects than the game has room for"
        );

        return gameplay.view().to_vector();
    } catch (const std::exception& error) {
        return unexpected({error.what()});
    }
}

}  // namespace openrac::assets::online_map
