// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Builds the ground from the base map's triangles and the maker's, and copies the base map's lists
// of buildings and plants with the changes in them (map_scene.h).

#include "assets/online_map/map_scene.h"

#include <cmath>
#include <format>
#include <fstream>
#include <iterator>
#include <system_error>
#include <unordered_map>

#include "assets/online_map/png_file.h"
#include "assets/online_map/terrain_file.h"
#include "common/json.h"

namespace openrac::assets::online_map {
namespace {

namespace fs = std::filesystem;

// The most triangles a custom ground draws; the game's fullest online map has 45,810.
constexpr std::size_t kMostDrawn = 1'000'000;

// The byte of a point's colour that is 1.0.
constexpr f32 kColourOne = 128.0f;

// Reads the whole file `path`. Throws when it cannot.
std::vector<u8> read_file(const fs::path& path) {
    std::ifstream file(path, std::ios::binary);
    std::vector<u8> out((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());

    // Missing, or a read error.
    if (!file.is_open() || file.bad()) {
        fail("the game's own file {} cannot be read", path.filename().string());
    }

    return out;
}

// Writes `bytes` as the file `path`. Throws when the disk refuses.
template <typename Bytes>
void write_file(const fs::path& path, const Bytes& bytes) {
    std::ofstream file(path, std::ios::binary);

    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): the stream writes char
    file.write(
        reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size())
    );
    file.close();

    // A full disk shows here.
    if (!file) {
        fail("the map's files cannot be written: the disk may be full");
    }
}

// Turns the map's ground into parts ready to be written.
class GroundMaker {
public:
    // Starts a ground from the map's `ground` over the `base` one.
    GroundMaker(const Ground& ground, const BaseGround& base) : m_ground(ground), m_base(base) {
        find_normals();
    }

    // Returns the parts of every draw.
    CustomGround make() {
        CustomGround out;
        std::size_t drawn = 0;

        out.base_pieces = m_base.pieces;

        for (const Draw& draw : m_ground.draws) {
            GroundPart part;

            part.piece = draw.piece;
            part.material = draw.material;
            m_known.clear();
            add_runs(draw, part, drawn);

            for (const std::array<u32, 3>& triangle : draw.triangles) {
                for (const u32 corner : triangle) {
                    add_corner(corner, part);
                }
            }

            drawn += draw.triangles.size();
            check_drawn(drawn);

            // glTF has no part without corners.
            if (!part.triangles.empty()) {
                out.parts.push_back(std::move(part));
            }
        }

        return out;
    }

private:
    // Throws when the ground draws more triangles than the game takes.
    static void check_drawn(std::size_t drawn) {
        if (drawn > kMostDrawn) {
            fail("the map's ground has too many triangles");
        }
    }

    // Adds the base map's triangles that `draw` names to `part`, and counts them in `drawn`.
    void add_runs(const Draw& draw, GroundPart& part, std::size_t& drawn) {
        const std::size_t triangles = m_base.triangles.size() / 3;

        for (const Run& run : draw.runs) {
            // Compared one by one, so the sum cannot overflow.
            if (run.first > triangles || run.count > triangles - run.first) {
                fail("the map's ground names a triangle that is not there");
            }

            // Before any is added: many runs can name the same triangles.
            drawn += run.count;
            check_drawn(drawn);

            for (std::size_t n = run.first * std::size_t{3};
                 n < (run.first + run.count) * std::size_t{3};
                 ++n) {
                add_corner(kBaseCorner | static_cast<u32>(n), part);
            }
        }
    }

    // Returns the corner of the base ground that `number` names, without its mark.
    [[nodiscard]] u32 base_corner(u32 number) const {
        const std::size_t corner = number & ~kBaseCorner;

        // Past the last triangle.
        if (corner >= m_base.triangles.size()) {
            fail("the map's ground names a corner that is not there");
        }

        return m_base.triangles[corner];
    }

    // Returns where the point or corner `number` is.
    [[nodiscard]] const std::array<f32, 3>& place_of(u32 number) const {
        return (number & kBaseCorner) != 0 ? m_base.corners[base_corner(number)].place
                                           : m_ground.points.at(number).place;
    }

    // Adds the point or corner `number` to the triangles of `part`, its data only once.
    void add_corner(u32 number, GroundPart& part) {
        const bool from_base = (number & kBaseCorner) != 0;
        const u32 key = from_base ? kBaseCorner | base_corner(number) : number;

        const auto [known, is_new] = m_known.emplace(key, static_cast<u32>(part.corners.size()));

        // Its first use in this part.
        if (is_new) {
            part.corners.push_back(
                from_base ? m_base.corners[key & ~kBaseCorner] : own_corner(number)
            );
        }

        part.triangles.push_back(known->second);
    }

    // Returns the maker's point `number` as a corner.
    [[nodiscard]] GroundCorner own_corner(u32 number) const {
        const Point& point = m_ground.points.at(number);
        GroundCorner out;

        out.place = point.place;
        out.normal = m_normals[number];
        out.picture_place = point.picture_place;

        for (std::size_t n = 0; n < out.colour.size(); ++n) {
            out.colour[n] = static_cast<f32>(point.colour[n]) / kColourOne;
        }

        return out;
    }

    // Gives each of the maker's points the middle direction of the triangles around it. The file
    // has none.
    void find_normals() {
        m_normals.resize(m_ground.points.size());

        for (const Draw& draw : m_ground.draws) {
            for (const std::array<u32, 3>& triangle : draw.triangles) {
                add_normal(triangle);
            }
        }

        for (std::array<f32, 3>& normal : m_normals) {
            const f32 length = std::hypot(normal[0], normal[1], normal[2]);

            // A point of no triangle, or only of thin ones, looks up.
            if (!(length > 0.0f) || !std::isfinite(length)) {
                normal = {0.0f, 0.0f, 1.0f};
                continue;
            }

            for (f32& axis : normal) {
                axis /= length;
            }
        }
    }

    // Adds the direction of `triangle`, longer for a larger one, to its own points.
    void add_normal(const std::array<u32, 3>& triangle) {
        const std::array<f32, 3>& a = place_of(triangle[0]);
        const std::array<f32, 3>& b = place_of(triangle[1]);
        const std::array<f32, 3>& c = place_of(triangle[2]);
        std::array<f32, 3> direction{};

        // The cross product of two of its sides.
        for (std::size_t axis = 0; axis < 3; ++axis) {
            const std::size_t next = (axis + 1) % 3;
            const std::size_t last = (axis + 2) % 3;

            direction[axis] = (b[next] - a[next]) * (c[last] - a[last])
                              - (b[last] - a[last]) * (c[next] - a[next]);
        }

        for (const u32 number : triangle) {
            // A corner of the base ground keeps its own.
            if ((number & kBaseCorner) != 0) {
                continue;
            }

            for (std::size_t axis = 0; axis < 3; ++axis) {
                m_normals[number][axis] += direction[axis];
            }
        }
    }

    const Ground& m_ground;
    const BaseGround& m_base;
    std::vector<std::array<f32, 3>> m_normals;  // One for each of the maker's points.
    std::unordered_map<u32, u32> m_known;       // Where the current part has a corner already.
};

// Writes the ground and the maker's pictures.
void write_ground(const Ground& ground, const fs::path& level, const fs::path& out) {
    const std::vector<u8> bytes = read_file(level / "terrain.glb");
    const BaseGround base = read_terrain(bytes);

    // Made from another ground: another disc, or an older extractor.
    if (base.digest != ground.base_digest) {
        fail("the map's ground does not fit this game's own");
    }

    CustomGround custom = GroundMaker(ground, base).make();

    for (const Material& material : ground.materials) {
        GroundMaterial& look = custom.materials.emplace_back();
        const int number = material.picture & ~kOwnPicture;

        look.hold_across = material.hold_across;
        look.hold_down = material.hold_down;
        look.picture = std::format(
            "textures/{}_{:04d}.png",
            (material.picture & kOwnPicture) != 0 ? "custom" : "terrain",
            number
        );

        // One of the base map's that is not there.
        if ((material.picture & kOwnPicture) == 0 && !fs::is_regular_file(level / look.picture)) {
            fail("the map's ground names a picture that is not there");
        }
    }

    fs::create_directories(out / "textures");

    for (std::size_t n = 0; n < ground.pictures.size(); ++n) {
        write_file(
            out / "textures" / std::format("custom_{:04d}.png", n), make_png(ground.pictures[n])
        );
    }

    write_file(out / "terrain.glb", write_terrain(custom));
}

// Appends `text` to `out` as a JSON string.
void put_text(std::string_view text, std::string& out) {
    out += '"';

    for (const char letter : text) {
        // Quotes, backslashes and control characters are the letters JSON does not take as they are.
        if (letter == '"' || letter == '\\' || static_cast<unsigned char>(letter) < ' ') {
            out += std::format("\\u{:04x}", static_cast<unsigned char>(letter));
        } else {
            out += letter;
        }
    }

    out += '"';
}

// Appends `value` to `out` as JSON.
void put_value(const json::Value& value, std::string& out) {
    const char* comma = "";

    switch (value.type()) {
        case json::Value::Type::Null:
            out += "null";
            break;
        case json::Value::Type::Bool:
            out += value.boolean() ? "true" : "false";
            break;
        case json::Value::Type::Number:
            out += std::format("{}", value.number());
            break;
        case json::Value::Type::String:
            put_text(value.string(), out);
            break;

        case json::Value::Type::Array:
            out += '[';

            for (const json::Value& item : value.items()) {
                out += comma;
                put_value(item, out);
                comma = ",";
            }

            out += ']';
            break;

        case json::Value::Type::Object:
            out += '{';

            for (const auto& [key, member] : value.members()) {
                out += comma;
                put_text(key, out);
                out += ':';
                put_value(member, out);
                comma = ",";
            }

            out += '}';
            break;
    }
}

// Appends the building or plant `base` to `out` with the number `index`, moved to `matrix` when
// there is one.
void put_instance(
    const json::Value& base, std::size_t index, const std::array<f32, 12>* matrix, std::string& out
) {
    out += std::format(R"({{"index":{})", index);

    for (const auto& [key, member] : base.members()) {
        // The number is written above.
        if (key == "index") {
            continue;
        }

        out += ',';
        put_text(key, out);
        out += ':';

        // Everything but its place stays the game's.
        if (key != "matrix" || matrix == nullptr) {
            put_value(member, out);
            continue;
        }

        out += '[';

        // Three axes and the place, each with a fourth number: 0, and 1 for the place.
        for (std::size_t row = 0; row < 4; ++row) {
            out += std::format(
                "{}{},{},{},{}",
                row == 0 ? "" : ",",
                (*matrix)[row * 3],
                (*matrix)[row * 3 + 1],
                (*matrix)[row * 3 + 2],
                row == 3 ? 1 : 0
            );
        }

        out += ']';
    }

    out += '}';
}

// Appends the list `base` of buildings or plants to `out` with the changes in `part`.
void put_instances(const Instances& part, const json::Value& base, std::string& out) {
    const std::vector<json::Value>& items = base.items();
    std::vector<const std::array<f32, 12>*> moved(items.size(), nullptr);
    std::vector<bool> removed(items.size(), false);
    std::size_t count = 0;

    // Made for another list.
    if (items.size() != part.base_count) {
        fail("the map's buildings or plants do not fit this game's own");
    }

    // The reader checked every number against the count.
    for (const u16 number : part.removed) {
        removed.at(number) = true;
    }

    for (const Instance& instance : part.changed) {
        moved.at(instance.number) = &instance.matrix;
    }

    out += '[';

    for (std::size_t n = 0; n < items.size(); ++n) {
        if (!removed[n]) {
            out += count == 0 ? "" : ",";
            put_instance(items[n], count++, moved[n], out);
        }
    }

    for (const Instance& instance : part.added) {
        out += count == 0 ? "" : ",";
        put_instance(items.at(instance.number), count++, &instance.matrix, out);
    }

    out += ']';
}

// Writes the list of buildings and plants. A kind that is not in it stays the base map's.
void write_placements(const MapFile& map, const fs::path& level, const fs::path& out) {
    json::Value base;
    std::string error;

    // The extractor's file is missing or damaged.
    if (!json::parse_file((level / "placements.json").string(), base, error)) {
        fail("the game's own file placements.json cannot be read");
    }

    std::string text = R"({"format":)";

    put_value(base["format"], text);

    if (map.ties.has_value()) {
        text += R"(,"ties":)";
        put_instances(*map.ties, base["ties"], text);
    }

    if (map.shrubs.has_value()) {
        text += R"(,"shrubs":)";
        put_instances(*map.shrubs, base["shrubs"], text);
    }

    text += '}';
    write_file(out / "placements.json", text);
}

}  // namespace

bool has_scene(const MapFile& map) {
    return map.ground.has_value() || map.ties.has_value() || map.shrubs.has_value();
}

Result<void> write_scene(const MapFile& map, const fs::path& level, const fs::path& out) {
    // Every number that does not fit the base map throws, and so does a full disk.
    try {
        fs::create_directories(out);

        if (map.ground.has_value()) {
            write_ground(*map.ground, level, out);
        }

        if (map.ties.has_value() || map.shrubs.has_value()) {
            write_placements(map, level, out);
        }
    } catch (const std::exception& error) {
        return unexpected({error.what()});
    }

    return {};
}

}  // namespace openrac::assets::online_map
