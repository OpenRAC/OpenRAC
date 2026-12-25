// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Reads and writes terrain.glb (terrain_file.h): glTF 2.0 in one file, a JSON chunk and a binary
// chunk. The extractor gives every part its own accessors and packs each accessor tightly.

#include "assets/online_map/terrain_file.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <format>
#include <string_view>

#include "common/json.h"

namespace openrac::assets::online_map {
namespace {

// The file: magic, version, size; then chunks of size, kind and bytes.
constexpr u32 kMagic = 0x4654'6C67;
constexpr u32 kVersion = 2;
constexpr std::size_t kHeadBytes = 12;
constexpr std::size_t kChunkHead = 8;
constexpr u32 kJsonChunk = 0x4E4F'534A;
constexpr u32 kDataChunk = 0x004E'4942;

// glTF's numbers for a float, a u32, a triangle list, and how a picture is read.
constexpr int kFloat = 5126;
constexpr int kUnsigned = 5125;
constexpr int kTriangles = 4;
constexpr int kRepeat = 10'497;
constexpr int kHold = 33'071;

// The name of a piece the game shows and hides.
constexpr std::string_view kPieceName = "Terrain_";

// Where the parts of a corner stand in GroundCorner, in floats.
constexpr std::size_t kPlaceFloats = 3;
constexpr std::size_t kNormalFloats = 3;
constexpr std::size_t kPictureFloats = 2;
constexpr std::size_t kColourFloats = 4;

// Returns `value` as a place in a list. Throws when it is no whole number from 0.
std::size_t place_of(const json::Value& value) {
    constexpr double kLargest = 4'294'967'295.0;
    const double number = value.number(-1.0);

    // Also refuses what is not a number at all.
    if (!(number >= 0.0 && number <= kLargest) || number != std::floor(number)) {
        fail("terrain.glb: a place that is no number");
    }

    return static_cast<std::size_t>(number);
}

// The parts of the file being read.
struct Source {
    json::Value document;
    ByteView data;

    // Returns the bytes of accessor `index`: `count` items of `width` numbers of the kind `type`.
    [[nodiscard]] ByteView accessor(
        const json::Value& index, int type, std::size_t width, std::size_t& count
    ) const {
        const json::Value& accessor = document["accessors"][place_of(index)];
        const json::Value& view = document["bufferViews"][place_of(accessor["bufferView"])];

        // Another kind of number, or numbers with gaps between them.
        if (static_cast<int>(accessor["componentType"].number()) != type
            || !accessor["byteOffset"].is_null() || !view["byteStride"].is_null()) {
            fail("terrain.glb: corners in a form the extractor does not write");
        }

        count = place_of(accessor["count"]);

        // Checked before the product, which could overflow a 32-bit size.
        if (count > data.size()) {
            fail("terrain.glb: more corners than bytes");
        }

        return data.sub(
            view["byteOffset"].is_null() ? 0 : place_of(view["byteOffset"]),
            count * width * sizeof(f32),
            "terrain.glb"
        );
    }
};

// Splits the file `bytes` into its two chunks.
Source open_file(ByteView bytes) {
    // Not a glTF file, or of another version.
    if (bytes.read<u32>(0, "terrain.glb") != kMagic
        || bytes.read<u32>(sizeof(u32), "terrain.glb") != kVersion) {
        fail("terrain.glb is no glTF file");
    }

    const std::size_t text_size = bytes.read<u32>(kHeadBytes, "terrain.glb");
    const ByteView text = bytes.sub(kHeadBytes + kChunkHead, text_size, "terrain.glb");
    const std::size_t data_at = kHeadBytes + kChunkHead + text_size;

    // The chunks come in this order.
    if (bytes.read<u32>(kHeadBytes + sizeof(u32), "terrain.glb") != kJsonChunk
        || bytes.read<u32>(data_at + sizeof(u32), "terrain.glb") != kDataChunk) {
        fail("terrain.glb lacks its data");
    }

    Source out;
    std::string error;
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): bytes read as text
    const std::string_view json_text(reinterpret_cast<const char*>(text.data()), text.size());

    // Damaged JSON.
    if (!json::parse(json_text, out.document, error)) {
        fail("terrain.glb: {}", error);
    }

    out.data =
        bytes.sub(data_at + kChunkHead, bytes.read<u32>(data_at, "terrain.glb"), "terrain.glb");

    return out;
}

// Copies item `item` of `from` into `out`.
template <std::size_t Width>
void read_item(ByteView from, std::size_t item, std::array<f32, Width>& out) {
    out = from.read<std::array<f32, Width>>(item * sizeof(out), "terrain.glb");
}

// Adds the corners and triangles of the part `part` to `out`.
void read_part(const Source& source, const json::Value& part, BaseGround& out) {
    const json::Value& attributes = part["attributes"];
    const std::size_t first = out.corners.size();
    std::array<std::size_t, 5> counts{};

    const ByteView places =
        source.accessor(attributes["POSITION"], kFloat, kPlaceFloats, counts[0]);
    const ByteView normals =
        source.accessor(attributes["NORMAL"], kFloat, kNormalFloats, counts[1]);
    const ByteView picture_places =
        source.accessor(attributes["TEXCOORD_0"], kFloat, kPictureFloats, counts[2]);
    const ByteView colours =
        source.accessor(attributes["COLOR_0"], kFloat, kColourFloats, counts[3]);
    const ByteView indices = source.accessor(part["indices"], kUnsigned, 1, counts[4]);

    // Each corner has all four.
    if (counts[1] != counts[0] || counts[2] != counts[0] || counts[3] != counts[0]) {
        fail("terrain.glb: a part with a corner that is not whole");
    }

    for (std::size_t n = 0; n < counts[0]; ++n) {
        GroundCorner& corner = out.corners.emplace_back();

        read_item(places, n, corner.place);
        read_item(normals, n, corner.normal);
        read_item(picture_places, n, corner.picture_place);
        read_item(colours, n, corner.colour);
    }

    for (std::size_t n = 0; n < counts[4] / 3 * 3; ++n) {
        const u32 corner = indices.read<u32>(n * sizeof(u32), "terrain.glb");

        // A triangle past the part's corners.
        if (corner >= counts[0]) {
            fail("terrain.glb: a triangle without its corner");
        }

        out.triangles.push_back(static_cast<u32>(first + corner));
    }
}

// Returns the piece number in a node's `name`, or -1 for another name.
int piece_of(std::string_view name) {
    int number = -1;

    // Other nodes have no number.
    if (!name.starts_with(kPieceName)) {
        return -1;
    }

    name.remove_prefix(kPieceName.size());

    const auto [end, error] = std::from_chars(name.data(), name.data() + name.size(), number);

    return error == std::errc{} && end == name.data() + name.size() ? number : -1;
}

// Returns the SHA-256 the map file knows a base ground by: of each triangle's places in turn.
disc::Sha256Digest digest_of(const BaseGround& ground) {
    disc::Sha256 hash;

    for (const u32 corner : ground.triangles) {
        std::array<f32, 3> place = ground.corners[corner].place;

        // Adding 0 turns -0 into 0: the same place in other bytes.
        for (f32& axis : place) {
            axis += 0.0f;
        }

        const auto bytes = std::bit_cast<std::array<u8, sizeof(place)>>(place);

        hash.update(bytes);
    }

    return hash.finish();
}

// The file being written.
class Writer {
public:
    // Adds `ground` to the file and returns its bytes.
    std::vector<u8> write(const CustomGround& ground) {
        write_materials(ground);

        // The parts of one piece are one node.
        for (std::size_t n = 0; n < ground.parts.size(); ++n) {
            const bool starts = n == 0 || ground.parts[n].piece != ground.parts[n - 1].piece;

            if (starts) {
                start_piece(ground.parts[n].piece, ground.base_pieces);
            }

            write_part(ground.parts[n], starts);
        }

        // Ends the last piece.
        if (m_pieces != 0) {
            m_meshes += "]}";
        }

        return finish();
    }

private:
    // Adds the materials, each with its own picture and sampler.
    void write_materials(const CustomGround& ground) {
        for (std::size_t n = 0; n < ground.materials.size(); ++n) {
            const GroundMaterial& material = ground.materials[n];
            const char* comma = n == 0 ? "" : ",";

            // The extractor's own material and filters, so the ground looks alike.
            m_materials += std::format(
                R"({}{{"doubleSided":true,"pbrMetallicRoughness":{{"baseColorTexture":{{"index":{}}},)"
                R"("metallicFactor":0,"roughnessFactor":1}}}})",
                comma,
                n
            );
            m_textures += std::format(R"({}{{"source":{},"sampler":{}}})", comma, n, n);
            m_images += std::format(R"({}{{"uri":"{}"}})", comma, material.picture);
            m_samplers += std::format(
                R"({}{{"magFilter":9729,"minFilter":9987,"wrapS":{},"wrapT":{}}})",
                comma,
                material.hold_across ? kHold : kRepeat,
                material.hold_down ? kHold : kRepeat
            );
        }
    }

    // Starts the node and the mesh of piece `piece`.
    void start_piece(int piece, int base_pieces) {
        // Any other name than the game's pieces have is always drawn.
        const std::string name = piece < base_pieces ? std::format("{}{:03d}", kPieceName, piece)
                                                     : std::format("Custom_{:03d}", piece);

        // Ends the piece before.
        if (m_pieces != 0) {
            m_meshes += "]},";
            m_nodes += ",";
            m_scene += ",";
        }

        m_nodes += std::format(R"({{"name":"{}","mesh":{}}})", name, m_pieces);
        m_scene += std::to_string(m_pieces);
        m_meshes += std::format(R"({{"name":"{}","primitives":[)", name);
        ++m_pieces;
    }

    // Adds `part` to the piece started last; `first` when it is the piece's first.
    void write_part(const GroundPart& part, bool first) {
        const std::size_t place = write_places(part);
        const std::size_t normal = write_floats(part, &GroundCorner::normal);
        const std::size_t picture = write_floats(part, &GroundCorner::picture_place);
        const std::size_t colour = write_floats(part, &GroundCorner::colour);

        for (const u32 corner : part.triangles) {
            put(corner);
        }

        const std::size_t indices = add_accessor(kUnsigned, "SCALAR", 1, part.triangles.size(), "");

        m_meshes += std::format(
            R"({}{{"attributes":{{"POSITION":{},"NORMAL":{},"TEXCOORD_0":{},"COLOR_0":{}}},)"
            R"("indices":{},"material":{},"mode":{}}})",
            first ? "" : ",",
            place,
            normal,
            picture,
            colour,
            indices,
            part.material,
            kTriangles
        );
    }

    // Adds the corners' places, with the box around them, which glTF asks for.
    std::size_t write_places(const GroundPart& part) {
        std::array<f32, 3> low = part.corners.front().place;
        std::array<f32, 3> high = low;

        for (const GroundCorner& corner : part.corners) {
            for (std::size_t axis = 0; axis < low.size(); ++axis) {
                low[axis] = std::min(low[axis], corner.place[axis]);
                high[axis] = std::max(high[axis], corner.place[axis]);
            }

            put(corner.place);
        }

        return add_accessor(
            kFloat,
            "VEC3",
            kPlaceFloats,
            part.corners.size(),
            std::format(
                R"(,"min":[{},{},{}],"max":[{},{},{}])",
                low[0],
                low[1],
                low[2],
                high[0],
                high[1],
                high[2]
            )
        );
    }

    // Adds the corners' numbers `member`.
    template <std::size_t Width>
    std::size_t write_floats(
        const GroundPart& part, std::array<f32, Width> GroundCorner::* member
    ) {
        for (const GroundCorner& corner : part.corners) {
            put(corner.*member);
        }

        return add_accessor(kFloat, std::format("VEC{}", Width), Width, part.corners.size(), "");
    }

    // Appends `value` to the data.
    template <typename T>
    void put(const T& value) {
        const auto bytes = std::bit_cast<std::array<u8, sizeof(T)>>(value);

        m_data.insert(m_data.end(), bytes.begin(), bytes.end());
    }

    // Names the last `count` items of `width` numbers in the data and returns their accessor.
    std::size_t add_accessor(
        int type, std::string_view shape, std::size_t width, std::size_t count, std::string_view box
    ) {
        const std::size_t size = count * width * sizeof(u32);
        const char* comma = m_accessor_count == 0 ? "" : ",";

        m_views += std::format(
            R"({}{{"buffer":0,"byteOffset":{},"byteLength":{}}})", comma, m_data.size() - size, size
        );
        m_accessors += std::format(
            R"({}{{"bufferView":{},"componentType":{},"count":{},"type":"{}"{}}})",
            comma,
            m_accessor_count,
            type,
            count,
            shape,
            box
        );

        return m_accessor_count++;
    }

    // Returns the whole file.
    std::vector<u8> finish() {
        std::string text = std::format(
            R"({{"asset":{{"version":"2.0","generator":"OpenRAC custom map"}},"scene":0,)"
            R"("scenes":[{{"nodes":[{}]}}],"nodes":[{}],"meshes":[{}],"materials":[{}],)"
            R"("textures":[{}],"images":[{}],"samplers":[{}],"accessors":[{}],"bufferViews":[{}],)"
            R"("buffers":[{{"byteLength":{}}}]}})",
            m_scene,
            m_nodes,
            m_meshes,
            m_materials,
            m_textures,
            m_images,
            m_samplers,
            m_accessors,
            m_views,
            m_data.size()
        );

        // Chunks end at a multiple of four, the text's with spaces.
        text.resize((text.size() + 3) / 4 * 4, ' ');

        const std::vector<u8> data = std::move(m_data);
        const std::size_t size = kHeadBytes + kChunkHead + text.size() + kChunkHead + data.size();

        m_data.clear();
        m_data.reserve(size);

        for (const u32 word : {kMagic, kVersion, static_cast<u32>(size)}) {
            put(word);
        }

        put(static_cast<u32>(text.size()));
        put(kJsonChunk);
        m_data.insert(m_data.end(), text.begin(), text.end());
        put(static_cast<u32>(data.size()));
        put(kDataChunk);
        m_data.insert(m_data.end(), data.begin(), data.end());

        return std::move(m_data);
    }

    std::string m_scene;  // The lists of the JSON text, without their brackets.
    std::string m_nodes;
    std::string m_meshes;
    std::string m_materials;
    std::string m_textures;
    std::string m_images;
    std::string m_samplers;
    std::string m_accessors;
    std::string m_views;
    std::vector<u8> m_data;  // The binary chunk.
    std::size_t m_accessor_count = 0;
    std::size_t m_pieces = 0;
};

}  // namespace

BaseGround read_terrain(ByteView bytes) {
    const Source source = open_file(bytes);
    BaseGround out;

    for (const json::Value& node : source.document["nodes"].items()) {
        // A node with no ground of its own.
        if (node["mesh"].is_null()) {
            continue;
        }

        // The extractor writes every place as it is in the level.
        for (const char* moved : {"matrix", "translation", "rotation", "scale"}) {
            if (!node[moved].is_null()) {
                fail("terrain.glb: a piece moved from its place");
            }
        }

        out.pieces = std::max(out.pieces, piece_of(node["name"].string()) + 1);

        const json::Value& mesh = source.document["meshes"][place_of(node["mesh"])];

        for (const json::Value& part : mesh["primitives"].items()) {
            read_part(source, part, out);
        }
    }

    out.digest = digest_of(out);

    return out;
}

std::vector<u8> write_terrain(const CustomGround& ground) {
    return Writer().write(ground);
}

}  // namespace openrac::assets::online_map
