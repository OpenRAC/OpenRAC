// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Loads the water asset and the ocean spectrum, and evaluates the spectrum for a time.

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <fstream>
#include <numbers>
#include <span>
#include <stdexcept>
#include <string_view>

#include "common/json.h"
#include "common/log.h"
#include "polaris/enhanced/renderer/water_internal.h"

namespace openrac::enhanced::water_detail {
namespace {
constexpr double kTau = 2 * std::numbers::pi;

// Inverse radix-two transform of one complex positive-frequency bin.
std::array<std::complex<double>, kOceanSide> ocean_basis() {
    std::array<std::complex<double>, kOceanSide> basis{};

    // Bin one in bit-reversed order occupies the middle of the array.
    basis[kOceanSide / 2] = 1.;

    // An inverse FFT of one bin, in place: each span joins its even and odd halves.
    for (unsigned span = 2; span <= kOceanSide; span *= 2) {
        // Each group of the span.
        for (unsigned first = 0; first < kOceanSide; first += span) {
            // Join the pair with its twiddle factor.
            for (unsigned j = 0; j < span / 2; ++j) {
                const auto even = basis[first + j];
                const auto odd = basis[first + j + span / 2] * std::polar(1., kTau * j / span);

                basis[first + j] = even + odd;
                basis[first + j + span / 2] = even - odd;
            }
        }
    }

    return basis;  // Unit bin amplitude uses the unnormalized inverse convention.
}

// Returns a bounded number before converting authored data to GPU floats.
// Returns the patch side of a band in world units: 17 for the fine band, 96 for the broad swell.
double band_tile(bool fine) {
    return fine ? 17. : 96.;
}

float ocean_number(const json::Value& value, double low, double high) {
    const double number = value.number(std::numeric_limits<double>::quiet_NaN());

    // A value outside its range is a bad profile.
    if (!std::isfinite(number) || number < low || number > high) {
        throw std::runtime_error("invalid ocean response value");
    }

    return static_cast<float>(number);
}

// Runs a radix-two FFT in place along one row or column of `field`: the cells from `start`,
// `stride` apart.
void transform_line(std::array<std::complex<double>, kOceanCells>& field, int start, int stride) {
    // A radix-two FFT along one row or column; first the bit-reversal permutation.
    for (int i = 1, j = 0; i < kOceanSide; ++i) {
        int bit = kOceanSide / 2;

        // Step to the next bit-reversed index.
        for (; j & bit; bit /= 2) {
            j ^= bit;
        }

        j ^= bit;

        // Swap each pair once.
        if (i < j) {
            std::swap(field[start + i * stride], field[start + j * stride]);
        }
    }

    // Then the butterflies, one span size at a time.
    for (int span = 2; span <= kOceanSide; span *= 2) {
        // Each twiddle factor of the span.
        for (int j = 0; j < span / 2; ++j) {
            const auto phase = std::polar(1., kTau * j / span);

            // Each butterfly that uses this twiddle factor.
            for (int i = j; i < kOceanSide; i += span) {
                auto& even = field[start + i * stride];
                auto& odd = field[start + (i + span / 2) * stride];
                const auto rotated = odd * phase;

                odd = even - rotated;
                even += rotated;
            }
        }
    }
}

// Returns `value` within [lo, hi]; `fallback` when it is absent.
float ocean_option(const json::Value& value, float fallback, float lo, float hi) {
    return value.is_null() ? fallback : ocean_number(value, lo, hi);
}

// Reads the three channels of `value` into `rgb`, each within [0, max].
void read_ocean_rgb(const json::Value& value, std::array<float, 3>& rgb, float max) {
    // Missing material properties retain the existing ocean appearance.
    if (value.is_null()) {
        return;
    }

    const auto& channels = value.items();

    // A colour has three channels.
    if (channels.size() != rgb.size()) {
        throw std::runtime_error("expected three ocean material channels");
    }

    // Each channel within its range.
    for (std::size_t i = 0; i < rgb.size(); ++i) {
        rgb[i] = ocean_number(channels[i], 0, max);
    }
}

// Returns one dry rectangle of the ocean profile: its low and high corners.
Texel ocean_dry_rectangle(const json::Value& value) {
    const auto& bounds = value.items();

    // A rectangle has four bounds.
    if (bounds.size() != 4) {
        throw std::runtime_error("invalid ocean dry rectangle");
    }

    Texel rect{};

    // Each bound within range.
    for (std::size_t j = 0; j < rect.size(); ++j) {
        rect[j] = ocean_number(bounds[j], -100000, 100000);
    }

    // The rectangle's min must be below its max.
    if (rect[0] >= rect[2] || rect[1] >= rect[3]) {
        throw std::runtime_error("inverted ocean dry rectangle");
    }

    return rect;
}

// Parses the wave response at `path`; throws when it does not parse or has another version.
json::Value read_ocean_response(const std::filesystem::path& path) {
    json::Value wave;
    std::string error;

    // A response that does not parse is an error.
    if (!json::parse_file(path.string(), wave, error)) {
        throw std::runtime_error("invalid Pokitaru wave response");
    }

    const auto version = wave["version"].number();

    // Only versions 1 to 3 are read.
    if (version != 1 && version != 2 && version != 3) {
        throw std::runtime_error("unsupported Pokitaru wave response version");
    }

    return wave;
}

// Parses ocean-profile.json beside the response at `path`, which version 3 may take; null when
// there is none.
json::Value read_external_profile(const std::filesystem::path& path, double version) {
    json::Value external_profile;
    std::string error;
    const auto profile_path = path.parent_path() / "ocean-profile.json";

    // Version 3 may take an ocean profile from beside the response.
    if (version == 3 && std::filesystem::exists(profile_path)
        && (!json::parse_file(profile_path.string(), external_profile, error)
            || external_profile.type() != json::Value::Type::Object)) {
        throw std::runtime_error("invalid ocean-profile.json");
    }

    return external_profile;
}

// Throws unless `patch` is the 0.5-unit grid of the spectrum's size; version 3 may leave it out.
void check_ocean_grid(const json::Value& patch, double version) {
    const bool has_patch = !patch.is_null();

    // The coastal patch must be the 0.5-unit grid of the spectrum's size; version 3 may leave it
    // out.
    if ((!has_patch && version != 3)
        || (has_patch
            && (patch["size"].number() != kOceanSide || patch["cell"].number() != .5
                || patch["origin"].items().size() != 2
                || patch["bank"].items().size() != kOceanCells
                || patch["depth"].items().size() != kOceanCells))) {
        throw std::runtime_error("unsupported ocean response grid");
    }
}

// The header of a water bake.
struct BakeHeader {
    unsigned bodies = 0;                 // Water bodies.
    unsigned cells = 0;                  // Atlas cells.
    std::array<char, 32> fingerprint{};  // Shared with the mesh file.
};

// Reads the header of the water bake `file`; throws unless it is ORWATER1 version 3 with 1 to 64
// bodies and at most 4 Mi cells.
BakeHeader read_bake_header(std::ifstream& file) {
    std::array<char, 8> magic{};
    unsigned version = 0;
    unsigned bodies = 0;
    unsigned cells = 0;
    std::array<char, 32> fingerprint{};

    file.read(magic.data(), 8);
    file.read(reinterpret_cast<char*>(&version), 4);
    file.read(reinterpret_cast<char*>(&bodies), 4);
    file.read(reinterpret_cast<char*>(&cells), 4);
    file.read(fingerprint.data(), 32);

    // The header must be ORWATER1 version 3 with 1 to 64 bodies and at most 4 Mi cells.
    if (!file || std::string_view(magic.data(), 8) != "ORWATER1" || version != 3 || bodies == 0
        || bodies > 64 || cells == 0 || cells > 4 * 1024 * 1024) {
        throw std::runtime_error("invalid water bake header");
    }

    return {bodies, cells, fingerprint};
}

// Throws unless every hydraulics texel is finite and in its range.
void check_hydraulics(const std::vector<Texel>& hydraulics) {
    // Each hydraulics texel must be finite and in its range.
    for (const auto& h : hydraulics) {
        // A texel out of range is a bad bake.
        if (!std::isfinite(h[0]) || h[0] < .25f || h[0] > 1.5f || !std::isfinite(h[1])
            || !std::isfinite(h[2]) || !std::isfinite(h[3]) || h[3] < 0.f || std::abs(h[1]) > 1.f
            || std::abs(h[2]) > 1.f) {
            throw std::runtime_error("invalid water hydraulics");
        }
    }
}

// Throws unless every value of `texels` is finite.
void check_finite(std::span<const Texel> texels) {
    // Each texel.
    for (const auto& texel : texels) {
        // Each value.
        for (const float x : texel) {
            // A non-finite value is a bad bake.
            if (!std::isfinite(x)) {
                throw std::runtime_error("nonfinite water bake");
            }
        }
    }
}

// Throws unless the body grids are axis-aligned, follow one another and fill the atlas of `cells`
// cells, each boundary cell naming its own grid.
void check_grids(
    const std::vector<Texel>& bodies,
    const std::vector<Texel>& coast,
    unsigned body_count,
    unsigned cells
) {
    std::size_t expected = 0;

    // Each body's grid follows the last in the atlas.
    for (unsigned i = 0; i < body_count; ++i) {
        const auto* b = bodies.data() + static_cast<std::size_t>(i) * 5;
        const float width = b[1][3];
        const float height = b[2][3];

        // A grid is up to 4096 whole cells a side and axis-aligned, with a whole 1 to 7 at [0][3].
        if (width < 1 || height < 1 || width > 4096 || height > 4096 || std::floor(width) != width
            || std::floor(height) != height || b[3][3] != float(expected) || b[4][2] != .5f
            || b[0][3] < 1 || b[0][3] > 7 || std::floor(b[0][3]) != b[0][3]
            || std::abs(b[0][0]) > 100000 || std::abs(b[0][1]) > 100000 || b[0][2] != 0
            || b[1][0] != 1 || b[1][1] != 0 || b[1][2] != 0 || b[2][0] != 0 || b[2][1] != 1
            || b[2][2] != 0 || b[3][0] != 0 || b[3][1] != 0 || b[3][2] != 1) {
            throw std::runtime_error("invalid water grid");
        }

        const auto first = expected;

        expected += std::size_t(width) * std::size_t(height);

        // The grids must fit in the atlas.
        if (expected > cells) {
            throw std::runtime_error("water grid outside atlas");
        }

        // Each boundary cell of the grid names this grid.
        for (auto cell = first; cell < expected; ++cell) {
            // A cell naming another grid is a bad bake.
            if (coast[cell][3] != float(i)) {
                throw std::runtime_error("water boundary belongs to another grid");
            }
        }
    }

    // The grids must fill the atlas.
    if (expected != cells) {
        throw std::runtime_error("incomplete water atlas");
    }
}

// Throws unless every boundary cell's values are in range.
void check_boundaries(const std::vector<Texel>& coast, unsigned body_count) {
    // Each boundary cell's values must be in range.
    for (const auto& cell : coast) {
        // A cell out of range is a bad bake.
        if (cell[0] < -2048 || cell[0] > 2048 || cell[1] < 0 || cell[2] < 0 || cell[2] > 1
            || cell[3] < 0 || cell[3] >= float(body_count) || std::floor(cell[3]) != cell[3]) {
            throw std::runtime_error("invalid water boundary");
        }
    }
}

// The coastal patch of a wave response and what its cells are built from.
struct OceanGrid {
    const std::vector<json::Value>& banks;                 // Bank flag per cell.
    const std::vector<json::Value>& depths;                // Floor depth per cell, or null.
    const std::array<const json::Value*, 2>& corrections;  // Correction grid per mode, or null.
    double version;                                        // Response version.
    float depth;                                           // Offshore depth.
    float z;                                               // Mean surface height.
    bool has_patch;                                        // False when there is no patch.
};

// Returns the distance from cell (cx, cy) to the nearest bank within three cells; 2 when none.
float bank_distance(const OceanGrid& grid, int cx, int cy) {
    float distance = 2.f;

    // The distance to the nearest bank, searched within three cells.
    for (int dy = -3; dy <= 3; ++dy) {
        // Each neighbour in the window.
        for (int dx = -3; dx <= 3; ++dx) {
            const int px = cx + dx;
            const int py = cy + dy;

            // Only bank cells inside the patch count.
            if (grid.has_patch && px >= 0 && py >= 0 && px < int(kOceanSide) && py < int(kOceanSide)
                && grid.banks[unsigned(py) * kOceanSide + unsigned(px)].boolean()) {
                distance = std::min(distance, .5f * std::hypot(float(dx), float(dy)));
            }
        }
    }

    return distance;
}

// Returns the coastal corrections of cell `i`: a pair per mode that has a correction grid.
Texel ocean_correction(const OceanGrid& grid, unsigned i) {
    Texel pixel{};

    // Add each mode's correction.
    for (std::size_t mode = 0; mode < grid.corrections.size(); ++mode) {
        // A mode without a correction adds nothing.
        if (grid.corrections[mode] == nullptr) {
            continue;
        }

        const auto& value = grid.corrections[mode]->items()[i];

        // Version 3 leaves unchanged cells null.
        if (grid.version == 3 && value.is_null()) {
            continue;
        }

        const auto& pair = value.items();

        // A correction is a pair.
        if (pair.size() != 2) {
            throw std::runtime_error("invalid Pokitaru coastal response cell");
        }

        pixel[2 * mode] = ocean_number(pair[0], -16, 16);
        pixel[2 * mode + 1] = ocean_number(pair[1], -16, 16);
    }

    return pixel;
}

// Adds the coast, hydraulics and correction texels of every cell of `grid`.
void add_ocean_cells(
    const OceanGrid& grid,
    std::vector<Texel>& coast,
    std::vector<Texel>& hydraulics,
    std::vector<Texel>& pixels
) {
    // Build the coastal texels, one per cell.
    for (unsigned i = 0; i < kOceanCells; ++i) {
        // Each cell must say whether it is a bank.
        if (grid.has_patch && grid.banks[i].type() != json::Value::Type::Bool) {
            throw std::runtime_error("invalid Pokitaru coastal response cell");
        }

        const bool bank = grid.has_patch && grid.banks[i].boolean();

        const auto floor = !grid.has_patch || grid.depths[i].is_null()
                               ? grid.depth
                               : ocean_number(grid.depths[i], .001, 10000);
        // Coast channels supply the local solver and the existing optical shore fade.
        const int cx = int(i % kOceanSide);
        const int cy = int(i / kOceanSide);
        const float distance = bank_distance(grid, cx, cy);

        coast.push_back({(bank ? -1.f : 1.f) * (512.f + grid.z), distance, 0, 0});
        hydraulics.push_back({std::clamp(floor, .25f, 1.5f), 0, 0, floor});
        pixels.push_back(ocean_correction(grid, i));
    }
}
}  // namespace

OceanSpectrum::OceanSpectrum(
    double depth, bool fine, double tile_override, double rms_override, double heading
)
    : tile(tile_override > 0. ? tile_override : band_tile(fine)) {
    // Deterministic, separate bands for broad swell and wind-driven detail.
    std::uint32_t state = fine ? 923819u : 385961u;
    const double low = fine ? 1.65 : .24;
    const double high = fine ? 9.5 : 1.05;
    const double wind_x = std::cos(heading * kTau / 360.);
    const double wind_y = std::sin(heading * kTau / 360.);

    const auto random = [&] {
        state = state * 1664525u + 1013904223u;
        return (state + .5) / 4294967296.;
    };
    double energy = 0;

    // Draw the initial amplitude of every frequency.
    for (int y = 0; y < kOceanSide; ++y) {
        // One frequency per cell.
        for (int x = 0; x < kOceanSide; ++x) {
            // The constant term and the Nyquist row and column carry no wave.
            if ((x == 0 && y == 0) || x == kOceanSide / 2 || y == kOceanSide / 2) {
                continue;
            }

            const double kx = kTau * (x < kOceanSide / 2 ? x : x - kOceanSide) / tile;
            const double ky = kTau * (y < kOceanSide / 2 ? y : y - kOceanSide) / tile;
            const double k = std::hypot(kx, ky);
            const double alignment = std::max(0., (wind_x * kx + wind_y * ky) / k);
            const double directional = .14 + .86 * std::pow(alignment, 4);

            const double power =
                directional * std::exp(-std::pow(low / k, 4) - std::pow(k / high, 2)) / (k * k * k);
            const double radius = std::sqrt(-power * std::log(random()));
            const int i = y * kOceanSide + x;

            seed[i] = std::polar(radius, kTau * random());
            frequency[i] = std::sqrt(9.81 * k * std::tanh(k * depth));
            energy += radius * radius;
            slope_variance += radius * radius * k * k;
        }
    }

    // Normalize the independent cascades to different RMS heights.
    const double band_rms = fine ? .006 : .085;
    const double rms = rms_override >= 0. ? rms_override : band_rms;

    gain = rms / std::sqrt(2 * energy);
    slope_variance *= 2 * gain * gain;
}

void OceanSpectrum::evaluate(double clock) {
    // Advance every frequency to the time `clock`.
    for (int y = 0; y < kOceanSide; ++y) {
        // One frequency per cell.
        for (int x = 0; x < kOceanSide; ++x) {
            const int i = y * kOceanSide + x;

            const int opposite =
                ((kOceanSide - y) % kOceanSide) * kOceanSide + (kOceanSide - x) % kOceanSide;
            const auto phase = std::polar(1., -frequency[i] * clock);

            field[i] = seed[i] * phase + std::conj(seed[opposite] * phase);
        }
    }

    // Transform rows and columns separately to recover a real-valued height field.

    // Transform every row.
    for (int i = 0; i < kOceanSide; ++i) {
        transform_line(field, i * kOceanSide, 1);
    }

    // Then every column.
    for (int i = 0; i < kOceanSide; ++i) {
        transform_line(field, i, kOceanSide);
    }

    const auto height = [&](int x, int y) {
        return float(gain * field[(y % kOceanSide) * kOceanSide + x % kOceanSide].real());
    };
    const float inverse_baseline = float(kOceanSide / (2 * tile));

    // Write height and slopes for every cell.
    for (int y = 0; y < kOceanSide; ++y) {
        // One texel per cell.
        for (int x = 0; x < kOceanSide; ++x) {
            pixels[y * kOceanSide + x] =
                {height(x, y),
                 (height(x + 1, y) - height(x + kOceanSide - 1, y)) * inverse_baseline,
                 (height(x, y + 1) - height(x, y + kOceanSide - 1)) * inverse_baseline,
                 0};
        }
    }

    time = clock;
}

void Water::load_ocean(const std::filesystem::path& path) {
    const auto wave = read_ocean_response(path);
    const auto version = wave["version"].number();
    const auto& patch = wave["patch"];
    const auto& origin = patch["origin"].items();
    const bool has_patch = !patch.is_null();
    const auto external_profile = read_external_profile(path, version);
    const auto& profile = external_profile.is_null() ? wave["ocean"] : external_profile;

    check_ocean_grid(patch, version);
    const auto x = has_patch ? ocean_number(origin[0], -100000, 100000) : 0.f;
    const auto y = has_patch ? ocean_number(origin[1], -100000, 100000) : 0.f;

    const auto z =
        ocean_number(has_patch ? patch["mean_height"] : profile["mean_height"], -510, 100000);
    const auto depth = ocean_number(wave["offshore_depth"], .1, 10000);

    m_ocean_depth = depth;
    const auto& modes = wave["modes"].items();
    const auto mode_count = version == 1 ? std::size_t{1} : modes.size();

    // Versions 1 and 2 need at least one mode; version 3 has at most two, none without a patch.
    if ((version != 3 && mode_count == 0) || mode_count > m_ocean_modes.size()
        || (version == 3 && (mode_count > 2 || (!has_patch && mode_count != 0)))) {
        throw std::runtime_error("unsupported Pokitaru spectrum size");
    }

    // Version 3 carries the material and the cascades.
    if (version == 3) {
        read_ocean_profile(profile, depth);
    }

    std::array<const json::Value*, 2> corrections{};
    const unsigned correction_count = read_ocean_modes(wave, mode_count, corrections);

    m_ocean_mode_count = int(mode_count);
    m_ocean_grid = {x, y, .5f, float(kOceanSide)};
    m_bodies =
        {{x, y, 0, 1}, {1, 0, 0, kOceanSide}, {0, 1, 0, kOceanSide}, {0, 0, 1, 0}, {0, 0, .5f, 0}};
    m_ocean_pixels.reserve(kOceanCells + kOceanSide);
    const OceanGrid grid{
        patch["bank"].items(), patch["depth"].items(), corrections, version, depth, z, has_patch
    };

    add_ocean_cells(grid, m_coast, m_hydraulics, m_ocean_pixels);

    // The inverse FFT's basis follows the cells.
    for (const auto value : ocean_basis()) {
        m_ocean_pixels.push_back({float(value.real()), float(value.imag()), 0, 0});
    }

    m_mesh = std::make_unique<WaterMesh>();
    log::info(
        "Pokitaru ocean: {} authored modes, {} coastal responses, {} FFT cascades, patch at {}, {}",
        mode_count,
        correction_count,
        m_ocean_spectra[0] ? m_ocean_spectra.size() : 0,
        x,
        y
    );
}

void Water::read_ocean_profile(const json::Value& profile, float depth) {
    m_ocean_horizon = ocean_option(profile["horizon"], 4096, 512, 16384);
    m_ocean_near = ocean_option(profile["near_radius"], 32, 16, 128);
    m_ocean_choppiness = ocean_option(profile["choppiness"], .85f, 0, 2);
    read_ocean_material(profile["material"]);
    const float heading = ocean_option(profile["wind_heading"], 163.739795f, -360, 360);
    const auto& dry = profile["dry_rects"].items();

    // Dry rectangles fit in a fixed table.
    if (dry.size() > m_ocean_dry_regions.size()) {
        throw std::runtime_error("too many ocean dry rectangles");
    }

    // Read each dry rectangle.
    for (std::size_t i = 0; i < dry.size(); ++i) {
        m_ocean_dry_regions[i] = ocean_dry_rectangle(dry[i]);
    }

    m_ocean_dry_count = int(dry.size());

    // One spectrum per cascade: chop, then fine.
    for (std::size_t i = 0; i < m_ocean_spectra.size(); ++i) {
        const bool fine = i != 0;
        const auto& cascade = profile[fine ? "fine" : "chop"];
        const float tile = ocean_option(cascade["tile"], fine ? 17.f : 96.f, 4, 256);
        const float rms = ocean_option(cascade["rms"], fine ? .006f : .085f, 0, .25f);

        m_ocean_spectra[i] = std::make_unique<OceanSpectrum>(depth, fine, tile, rms, heading);
    }
}

void Water::read_ocean_material(const json::Value& material) {
    // The material must be an object when it is given.
    if (!material.is_null() && material.type() != json::Value::Type::Object) {
        throw std::runtime_error("invalid ocean material");
    }

    read_ocean_rgb(material["colour"], m_ocean_material.colour, 1);
    read_ocean_rgb(material["absorption"], m_ocean_material.absorption, 4);
    m_ocean_material.roughness =
        ocean_option(material["roughness"], m_ocean_material.roughness, .04f, 1);
    m_ocean_material.reflectivity =
        ocean_option(material["reflectivity"], m_ocean_material.reflectivity, 0, 1);
    m_ocean_material.reflection_strength =
        ocean_option(material["reflection_strength"], m_ocean_material.reflection_strength, 0, 4);
}

unsigned Water::read_ocean_modes(
    const json::Value& wave, std::size_t mode_count, std::array<const json::Value*, 2>& corrections
) {
    const auto version = wave["version"].number();
    const auto& modes = wave["modes"].items();
    unsigned correction_count = 0;

    // Read each wave mode.
    for (std::size_t i = 0; i < mode_count; ++i) {
        const auto& mode = version == 1 ? wave : modes[i];
        const auto heading = ocean_number(mode["heading"], -360, 360) * kTau / 360.;
        const auto k = ocean_number(mode["wavenumber"], .001, 3);
        const auto period = ocean_number(mode["period"], .25, 60);

        m_ocean_modes[i] =
            {float(std::cos(heading)), float(std::sin(heading)), k, float(kTau / period)};
        m_ocean_amplitudes[i / 4][i % 4] =
            version == 1 ? .09f : ocean_number(mode["amplitude"], .001, .25);
        const auto& field = mode["correction"];

        // Version 1 always has a coastal correction; later versions may leave it out.
        if (version == 1 || !field.is_null()) {
            // The correction covers every cell of a mode with a slot.
            if (i >= corrections.size() || field.items().size() != kOceanCells) {
                throw std::runtime_error("unsupported Pokitaru coastal correction grid");
            }

            corrections[i] = &field;
            ++correction_count;
        }
    }

    return correction_count;
}

Water::Water(scene::LevelScene& scene, const std::filesystem::path& path) : m_scene(scene) {
    // The response is an explicit opt-in asset beside the level manifest.
    if (path.filename() == "ocean.wave") {
        load_ocean(path);
        return;
    }

    std::ifstream file(path, std::ios::binary);
    const auto header = read_bake_header(file);

    m_bodies.resize(static_cast<std::size_t>(header.bodies) * 5);
    m_coast.resize(header.cells);
    m_hydraulics.resize(header.cells);
    file.read(
        reinterpret_cast<char*>(m_bodies.data()), std::streamsize(m_bodies.size() * sizeof(Texel))
    );
    file.read(
        reinterpret_cast<char*>(m_coast.data()), std::streamsize(m_coast.size() * sizeof(Texel))
    );
    file.read(
        reinterpret_cast<char*>(m_hydraulics.data()), std::streamsize(header.cells * sizeof(Texel))
    );
    check_hydraulics(m_hydraulics);

    // The file must end where the data does.
    if (!file || file.peek() != std::char_traits<char>::eof()) {
        throw std::runtime_error("invalid water bake size");
    }

    // Bodies and coast must be finite.
    check_finite(m_bodies);
    check_finite(m_coast);
    check_grids(m_bodies, m_coast, header.bodies, header.cells);
    check_boundaries(m_coast, header.bodies);
    m_mesh = std::make_unique<WaterMesh>(path, header.fingerprint);
    log::info("enhanced pool water: {} bodies, {} simulation cells", header.bodies, header.cells);
}
}  // namespace openrac::enhanced::water_detail
