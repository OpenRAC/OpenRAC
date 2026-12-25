// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Native collision and gameplay decoding for level interior preparation, without JSON handoffs.

#include "polaris/enhanced/tools/baker/sources/interior_inputs.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <fstream>
#include <iterator>
#include <span>
#include <sstream>
#include <stdexcept>

#include "assets/disc/checksum.h"
#include "assets/world/gameplay.h"
#include "common/json.h"
#include "polaris/enhanced/tools/baker/output/report_storage.h"
#include "polaris/enhanced/tools/baker/pipeline/bake_json.h"
#include "polaris/enhanced/tools/baker/sources/activation.h"
#include "polaris/enhanced/tools/baker/sources/interior_sources.h"
#include "polaris/features/scene/level.h"

namespace openrac::lighting {
namespace {
bool surface_colour(const scene::Vertex& vertex, const std::array<float, 3>& colour) {
    // Every channel must match the colour.
    for (std::size_t channel = 0; channel < colour.size(); ++channel) {
        // One channel off is enough.
        if (std::abs(vertex.colour[channel] - colour[channel]) >= 1e-5f) {
            return false;
        }
    }

    return true;
}

// Copies one world-space collision triangle with its existing water/support classification.
interiors::Triangle collision_triangle(const scene::LevelData& mesh, std::size_t first) {
    // Linear vertex colours emitted by extractor/collision.py for surface IDs 0 and 6.
    static const std::array<float, 3> water{std::pow(.2f, 2.2f), std::pow(.45f, 2.2f), 1};
    constexpr std::array<float, 3> kShipPassThrough{.11858777f, .89328889f, .02589750f};
    interiors::Triangle triangle;
    bool is_water = true;
    bool is_ship_pass_through = true;

    // Collision primitives contain three indexed corners per triangle.
    for (std::size_t corner = 0; corner < triangle.vertices.size(); ++corner) {
        const auto& vertex = mesh.vertices.at(mesh.indices.at(first + corner));

        // Nonfinite collision could corrupt Embree bounds before inference can reject it.
        if (!std::all_of(
                std::begin(vertex.position), std::end(vertex.position), [](float component) {
                    return std::isfinite(component);
                }
            )) {
            throw std::runtime_error("nonfinite interior collision coordinate");
        }

        std::copy_n(
            vertex.position, triangle.vertices[corner].size(), triangle.vertices[corner].begin()
        );
        is_water = is_water && surface_colour(vertex, water);
        is_ship_pass_through = is_ship_pass_through && surface_colour(vertex, kShipPassThrough);
    }

    triangle.support = !is_water;
    triangle.ship_pass_through = is_ship_pass_through;

    return triangle;
}

// Reuses the scene loader's node transforms and bounded GLB decoding, without graphics resources.
std::vector<interiors::Triangle> read_collision(const std::filesystem::path& path) {
    scene::LevelData mesh;
    std::string error;
    const auto model = scene::load_model(path, mesh, error);

    // Invalid exported geometry must stop preparation before any output is published.
    if (!model) {
        throw std::runtime_error(error);
    }

    std::vector<interiors::Triangle> triangles;

    // Read the triangles of each primitive.
    for (const auto& primitive : mesh.models.at(*model).primitives) {
        // Truncated triangle lists cannot provide trustworthy support or enclosure.
        if (primitive.index_count % 3 != 0) {
            throw std::runtime_error("truncated interior collision triangle");
        }

        // Preserve primitive and triangle order for deterministic floor inference.
        for (std::size_t index = 0; index < primitive.index_count; index += 3) {
            triangles.push_back(collision_triangle(mesh, primitive.first_index + index));
        }
    }

    return triangles;
}

// Converts one validated authored boundary while retaining its source index.
interiors::Transition convert_transition(const assets::EnvTransition& source, unsigned index) {
    interiors::Transition transition;

    transition.id = index;

    // The authored inverse matrix contains four row vectors.
    for (std::size_t row = 0; row < source.inverse.size(); ++row) {
        // JSON preparation rejected nonfinite transforms before native inference too.
        if (!std::all_of(
                source.inverse[row].begin(), source.inverse[row].end(), [](float component) {
                    return std::isfinite(component);
                }
            )) {
            throw std::runtime_error("nonfinite interior transition transform");
        }

        std::copy(
            source.inverse[row].begin(),
            source.inverse[row].end(),
            transition.inverse.begin() + row * source.inverse[row].size()
        );
    }

    transition.light = source.hero_light;

    // Each endpoint's packed ambient colour stores RGB in its low three bytes.
    for (std::size_t side = 0; side < transition.ambient.size(); ++side) {
        const auto colour = source.hero_colour[side];

        transition.ambient[side] = {colour & 255u, (colour >> 8) & 255u, (colour >> 16) & 255u};
    }

    return transition;
}

// Reads the exported gameplay file whole.
std::vector<std::uint8_t> read_gameplay(const std::filesystem::path& path) {
    std::ifstream stream(path, std::ios::binary);

    // The asset reader borrows this owned gameplay buffer only within this function.
    if (!stream) {
        throw std::runtime_error("missing exported gameplay for interior preparation");
    }

    // Exported gameplay uses the same 64 MiB ceiling as the bounded disc decoder.
    if (std::filesystem::file_size(path) > 64ull * 1024u * 1024u) {
        throw std::runtime_error("interior gameplay exceeds the export limit");
    }

    return {std::istreambuf_iterator<char>(stream), {}};
}

// Converts the validated asset reader's transition records to the inference interface.
std::vector<interiors::Transition> read_transitions(
    std::span<const std::uint8_t> bytes, assets::Game game
) {
    const assets::GameplayFile gameplay(game, bytes);
    const auto authored = assets::read_env_transitions(gameplay);
    std::vector<interiors::Transition> transitions;

    // Read each transition.
    for (std::size_t index = 0; index < authored.transitions.size(); ++index) {
        const auto& source = authored.transitions[index];

        // Fog-only transitions do not define a lighting mood.
        if (!source.lerps_hero_light()) {
            continue;
        }

        transitions.push_back(convert_transition(source, static_cast<unsigned>(index)));
    }

    return transitions;
}

// Up Your Arsenal gives most levels no lighting transition: each placed moby carries the light of
// its room instead.
std::vector<interiors::LightingSource> read_placed_sources(std::span<const std::uint8_t> bytes) {
    constexpr int kMaximumChannel = 255;
    // Above the floor the moby stands on, where the inference looks for a room.
    const float raise = interiors::Settings{}.height * .5f;
    std::vector<interiors::LightingSource> sources;

    for (const auto& placed : assets::read_placed_moby_lights(bytes)) {
        const auto& colour = placed.colour;
        const bool lit = std::ranges::any_of(colour, [](int channel) { return channel != 0; });
        const bool valid =
            placed.light >= 0 && placed.light < static_cast<int>(kInteriorLightSetCount)
            && std::ranges::all_of(
                colour, [](int channel) { return channel >= 0 && channel <= kMaximumChannel; }
            )
            && std::ranges::all_of(
                placed.position, [](float component) { return std::isfinite(component); }
            );

        // A black or unset light says nothing of the room.
        if (!lit || !valid) {
            continue;
        }

        interiors::LightingSource source;

        source.position = {placed.position[0], placed.position[1], placed.position[2] + raise};
        source.light = placed.light;
        std::ranges::transform(colour, source.ambient.begin(), [](int channel) {
            return static_cast<unsigned>(channel);
        });
        sources.push_back(source);
    }

    return sources;
}

// Writes the authored lighting boundaries for standalone inspection and reproducible diagnostics.
void write_transitions(std::ostream& out, const std::vector<interiors::Transition>& transitions) {
    // Write each transition.
    for (std::size_t index = 0; index < transitions.size(); ++index) {
        const auto& transition = transitions[index];

        // Separate records without a trailing comma.
        if (index != 0) {
            out << ',';
        }

        out << "{\"id\":" << transition.id << ",\"inverse\":[";

        // Write its inverse matrix.
        for (std::size_t component = 0; component < transition.inverse.size(); ++component) {
            // The first matrix component follows the opening bracket directly.
            if (component != 0) {
                out << ',';
            }

            out << transition.inverse[component];
        }

        out << "],\"light\":[" << transition.light[0] << ',' << transition.light[1]
            << "],\"ambient\":[";

        // Write its ambient colours.
        for (std::size_t side = 0; side < transition.ambient.size(); ++side) {
            // Each boundary has two endpoint colours in source order.
            if (side != 0) {
                out << ',';
            }

            const auto& ambient = transition.ambient[side];

            out << '[' << ambient[0] << ',' << ambient[1] << ',' << ambient[2] << ']';
        }

        out << "]}";
    }
}

// Serializes collision and lighting-boundary diagnostics in the existing inspection schema.
std::string describe_input(const InteriorInput& input) {
    std::ostringstream out;

    // Nine significant digits round-trip every stored float coordinate.
    out.precision(9);
    out << "{\"format\":1,\"game\":\"" << input.game << "\",\"level\":" << input.level
        << ",\"source_sha256\":\"" << input.source_sha256 << "\",\"triangles\":[";

    // Write each triangle.
    for (std::size_t index = 0; index < input.triangles.size(); ++index) {
        const auto& triangle = input.triangles[index];

        // Separate records without a trailing comma.
        if (index != 0) {
            out << ',';
        }

        out << '[';

        // Its corners.
        for (const auto& vertex : triangle.vertices) {
            // Each coordinate.
            for (const float component : vertex) {
                out << component << ',';
            }
        }

        out << (triangle.support ? 1 : 0) << ']';
    }

    out << "],\"transitions\":[";
    write_transitions(out, input.transitions);
    out << "]}\n";

    return out.str();
}

// Returns the game the gameplay file of `game` ("rac1", "rac2" or "rac3") is read as; any other
// name reads as Ratchet & Clank.
assets::Game gameplay_game(std::string_view game) {
    // Up Your Arsenal.
    if (game == "rac3") {
        return assets::Game::Rac3;
    }

    // Going Commando.
    if (game == "rac2") {
        return assets::Game::Rac2;
    }

    return assets::Game::Rac1;
}
}  // namespace

bool uses_placed_lighting(std::string_view game) {
    return game == "rac3";
}

Result<std::string> bake_source_identity(const std::filesystem::path& path) {
    // Read failures must not become reusable cache identities.
    try {
        assets::disc::Sha256 hash;

        bake_json::hash_file(hash, path);
        return assets::disc::to_hex(hash.finish());
    } catch (const std::exception& error) {
        return unexpected(Error{error.what()});
    }
}

std::filesystem::path bake_input(
    const std::filesystem::path& original, const std::filesystem::path& overrides
) {
    // An edited input in the overrides wins.
    if (!overrides.empty()) {
        const auto edited = overrides / "bake-inputs" / original.filename();

        // Only when the file exists.
        if (std::filesystem::is_regular_file(edited)) {
            return edited;
        }
    }

    return original;
}

Result<std::string> interior_source_identity(
    const std::filesystem::path& level,
    const std::filesystem::path& gameplay,
    const std::filesystem::path& overrides
) {
    // A thrown error is returned as the result's error.
    try {
        assets::disc::Sha256 hash;

        bake_json::hash_file(hash, gameplay);
        bake_json::hash_file(hash, bake_input(level / "collision.glb", overrides));
        return assets::disc::to_hex(hash.finish());
    } catch (const std::exception& error) {
        return unexpected(Error{error.what()});
    }
}

Result<std::vector<interiors::Triangle>> load_coverage_collision(
    const std::filesystem::path& level, const std::filesystem::path& overrides
) {
    // A thrown error is returned as the result's error.
    try {
        return read_collision(bake_input(level / "collision.glb", overrides));
    } catch (const std::exception& error) {
        return unexpected(Error{error.what()});
    }
}

Result<InteriorInput> load_interior_input(
    const std::filesystem::path& level,
    const std::filesystem::path& gameplay,
    const std::filesystem::path& overrides
) {
    // A thrown error is returned as the result's error.
    try {
        json::Value manifest;
        std::string error;

        // Only the same supported export identities accepted by the baker reach inference.
        if (!json::parse_file((level / "manifest.json").string(), manifest, error)) {
            return unexpected(Error{error});
        }

        // This adapter reads the environment transitions of the validated gameplay schemas: RAC1's
        // (PAL and NTSC), RAC2's and RAC3's (assets/world/gameplay.cpp places their transitions).
        if (!bake_identity_supported(manifest["game"].string(), manifest["version"].string())
            || !manifest["level"].is_number() || manifest["level"].number() < 0
            || manifest["level"].number() > highest_level(manifest["game"].string())
            || std::floor(manifest["level"].number()) != manifest["level"].number()) {
            return unexpected(Error{"unsupported interior level identity"});
        }

        auto source = interior_source_identity(level, gameplay, overrides);

        // The source must identify.
        if (!source) {
            return unexpected(source.error());
        }

        InteriorInput input;

        input.game = manifest["game"].string() + "-" + manifest["version"].string();
        input.level = static_cast<int>(manifest["level"].number(-1));
        input.source_sha256 = *source;
        input.triangles = read_collision(bake_input(level / "collision.glb", overrides));
        const auto& game = manifest["game"].string();

        const auto bytes = read_gameplay(gameplay);

        input.transitions = read_transitions(bytes, gameplay_game(game));

        if (uses_placed_lighting(game)) {
            input.placed_sources = read_placed_sources(bytes);
        }

        return input;
    } catch (const std::exception& error) {
        return unexpected(Error{error.what()});
    }
}

Result<void> write_interior_input(const std::filesystem::path& output, const InteriorInput& input) {
    try {
        write_report(output, describe_input(input));
        return {};
    } catch (const std::exception& error) {
        return unexpected(Error{error.what()});
    }
}
}  // namespace openrac::lighting
