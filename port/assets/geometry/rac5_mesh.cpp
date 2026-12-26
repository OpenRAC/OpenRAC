// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors

#include "assets/geometry/rac5_mesh.h"

#include <optional>
#include <span>

#include "assets/geometry/vif.h"

namespace openrac::assets::rac5 {
namespace {

// UNPACK's formats, as in bits 3..0 of its command.
constexpr u8 kPairs16 = 0x5;
constexpr u8 kTriples16 = 0x9;
constexpr u8 kFours32 = 0xC;
constexpr u8 kFours16 = 0xD;
constexpr u8 kFours8 = 0xE;

// What an array holds.
enum class Field : u8 {
    Uv,
    UvAndWeights,
    Normal,
    NormalAndBone,
    Colour,
    Weights,
    Position
};

// One array of a packet: its place among a vertex's quadwords, its format and what it holds.
struct Array {
    u16 place;
    u8 format;
    bool is_unsigned;
    Field field;
};

// The form of a kind of mesh, and the scales of its numbers.
struct Form {
    u8 quadwords;  // a vertex, in the memory of the vertex program
    std::span<const Array> arrays;
    f32 uv_scale;
    f32 position_scale;
    f32 position_offset;
};

constexpr f32 kByteScale = 1.0f / 127.0f;
constexpr f32 kWhole = 1.0f;

constexpr std::array kStaticArrays{
    Array{1, kPairs16, false, Field::Uv},
    Array{2, kFours8, true, Field::Colour},
    Array{3, kFours16, false, Field::Position},
};
constexpr std::array kSkinnedArrays{
    Array{1, kFours8, false, Field::Weights},
    Array{2, kFours8, false, Field::NormalAndBone},
    Array{3, kFours16, false, Field::UvAndWeights},
    Array{5, kTriples16, false, Field::Position},
};
constexpr std::array kShrubArrays{
    Array{1, kPairs16, false, Field::Uv},
    Array{2, kFours8, false, Field::Normal},
    Array{3, kTriples16, false, Field::Position},
};
constexpr std::array kTieArrays{
    Array{1, kPairs16, false, Field::Uv},
    Array{2, kFours8, false, Field::Normal},
    Array{3, kFours8, true, Field::Colour},
    Array{4, kTriples16, false, Field::Position},
};

// The form of `kind`.
Form form_of(MeshKind kind) {
    switch (kind) {
        case MeshKind::Static:
            return {3, kStaticArrays, 1.0f / 256.0f, kWhole, 0.0f};
        case MeshKind::Skinned:
            return {5, kSkinnedArrays, 1.0f / 1024.0f, 1.0f / 16'384.0f, -1.0f};
        case MeshKind::Shrub:
            return {3, kShrubArrays, 1.0f / 1024.0f, 1.0f / 32'768.0f, 0.0f};
        case MeshKind::Tie:
            return {4, kTieArrays, 1.0f / 1024.0f, kWhole, 0.0f};
    }

    fail("a kind of mesh that Size Matters does not have: {}", static_cast<int>(kind));
}

// Component `component` of element `index` of an array, as a number.
f32 component_of(
    const vif::Code& code, bool is_unsigned, std::size_t index, std::size_t component
) {
    const std::size_t at = index * code.element_size();

    // Elements are 8 or 16 bits here.
    if (code.vl() == 2) {
        const u8 value = code.data.u8_at(at + component);
        return is_unsigned ? static_cast<f32>(value) : static_cast<f32>(static_cast<s8>(value));
    }

    return static_cast<f32>(code.data.s16_at(at + component * 2));
}

// Puts one array into the vertices.
void read_array(const vif::Code& code, const Array& array, const Form& form, MeshPacket& packet) {
    // Every array has one element a vertex.
    for (std::size_t n = 0; n < packet.vertices.size(); n++) {
        MeshVertex& vertex = packet.vertices[n];
        std::array<f32, 4> value{};

        // The components the format has.
        for (std::size_t c = 0; c <= code.vn(); c++) {
            value[c] = component_of(code, array.is_unsigned, n, c);
        }

        switch (array.field) {
            case Field::UvAndWeights:
                vertex.weights[4] = value[2] * kByteScale;
                vertex.weights[5] = value[3] * kByteScale;
                [[fallthrough]];
            case Field::Uv:
                vertex.uv = {value[0] * form.uv_scale, value[1] * form.uv_scale};
                break;
            case Field::NormalAndBone:
                // The number is where the bone's five quadwords start.
                if (value[3] < 0.0f || value[3] >= 5.0f * kMeshBones) {
                    fail("vertex {} names the bone at {}", n, value[3]);
                }

                vertex.bone = static_cast<u8>(static_cast<int>(value[3]) / 5);
                [[fallthrough]];
            case Field::Normal:
                vertex
                    .normal = {value[0] * kByteScale, value[1] * kByteScale, value[2] * kByteScale};
                break;
            case Field::Colour:
                // 0x80 is the full colour.
                for (std::size_t c = 0; c < 4; c++) {
                    vertex.colour[c] = value[c] / 128.0f;
                }
                break;
            case Field::Weights:
                // The first four bones.
                for (std::size_t c = 0; c < 4; c++) {
                    vertex.weights[c] = value[c] * kByteScale;
                }
                break;
            case Field::Position:
                // Three axes; only static meshes have a fourth number.
                for (std::size_t c = 0; c < 3; c++) {
                    vertex.position[c] = value[c] * form.position_scale + form.position_offset;
                }

                vertex.projected_alpha = code.vn() == 3 ? value[3] / 256.0f : 1.0f;
                break;
        }
    }
}

// Reads the GIF tag: the number of vertices and the bits of PRIM.
MeshPacket read_tag(const vif::Code& code) {
    const u32 low = code.data.u32_at(0);
    const u32 high = code.data.u32_at(4);
    const u32 primitive = (high >> 15) & 0x7FF;

    // Strips of triangles, whose kind is 4.
    if ((primitive & 7) != 4) {
        fail("a packet that draws primitives of kind {}, not a triangle strip", primitive & 7);
    }

    MeshPacket packet;
    packet.vertices.resize(low & 0x7FFF);
    packet.textured = (primitive & 0x10) != 0;
    packet.fogged = (primitive & 0x20) != 0;
    packet.blended = (primitive & 0x40) != 0;

    return packet;
}

// Reads the packet of `kind` that `codes` make.
MeshPacket read_packet(MeshKind kind, std::span<const vif::Code> codes) {
    const Form form = form_of(kind);
    std::optional<MeshPacket> packet;
    std::size_t arrays = 0;
    std::size_t step = 0;

    // The tag comes first, then the arrays in the order of their places.
    for (const vif::Code& code : codes) {
        // The quadwords from one element to the next.
        if (code.cmd == vif::kStcycl) {
            step = code.imm & 0xFF;
        }

        // Only what goes to the packet's own buffer: the rest are constants of the vertex program.
        if (!code.is_unpack() || !code.flg()) {
            continue;
        }

        // The tag, a quadword by itself.
        if (code.addr() == 0) {
            // One tag a list.
            if (packet || (code.cmd & 0xF) != kFours32 || code.count() != 1) {
                fail("a mesh packet with another tag at {:#x}", code.offset);
            }

            packet = read_tag(code);
            continue;
        }

        // An array the kind has, as long as the strip.
        if (!packet || arrays == form.arrays.size() || code.addr() != form.arrays[arrays].place
            || (code.cmd & 0x1F) != form.arrays[arrays].format || step != form.quadwords
            || code.usn() != form.arrays[arrays].is_unsigned
            || code.count() != packet->vertices.size()) {
            fail(
                "a mesh packet of kind {} with an array it does not have at {:#x} (command {:#x}, "
                "place {})",
                static_cast<int>(kind),
                code.offset,
                code.cmd,
                code.addr()
            );
        }

        read_array(code, form.arrays[arrays], form, *packet);
        arrays++;
    }

    // A packet has all of its kind's arrays.
    if (!packet || arrays != form.arrays.size()) {
        fail(
            "a mesh packet of kind {} with {} of its {} arrays",
            static_cast<int>(kind),
            arrays,
            form.arrays.size()
        );
    }

    return *packet;
}

// Whether `code` ends a packet: the vertex program starts on what was sent before it.
bool ends_packet(const vif::Code& code) {
    return code.cmd == vif::kMscal || code.cmd == vif::kMscalf || code.cmd == vif::kMscnt;
}

// Whether `code` puts something into the packet's own buffer.
bool fills_packet(const vif::Code& code) {
    return code.is_unpack() && code.flg();
}

}  // namespace

MeshPacket read_mesh_packet(MeshKind kind, ByteView list) {
    return read_packet(kind, vif::parse(list));
}

std::vector<MeshPacket> read_mesh(MeshKind kind, ByteView block) {
    const std::vector<vif::Code> codes = vif::parse(block);
    std::vector<MeshPacket> packets;
    auto first = codes.begin();

    // A packet is what comes between two ends; a block may begin with codes that belong to none.
    for (auto code = codes.begin(); code != codes.end(); ++code) {
        if (!ends_packet(*code)) {
            continue;
        }

        const std::span<const vif::Code> sent(first, code);

        // Setting constants alone draws nothing.
        if (std::ranges::any_of(sent, fills_packet)) {
            packets.push_back(read_packet(kind, sent));
        }

        first = std::next(code);
    }

    // The console would keep these for the next block, which no mesh of the game does.
    if (std::ranges::any_of(first, codes.end(), fills_packet)) {
        fail("a mesh of kind {} whose last packet is not drawn", static_cast<int>(kind));
    }

    return packets;
}

}  // namespace openrac::assets::rac5
