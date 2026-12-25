// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The mobys' joint matrices (LevelScene): kept, compared with the frame before and uploaded.

#include <algorithm>
#include <cstring>

#include "common/stats.h"
#include "polaris/core/settings/render_opt.h"
#include "polaris/features/scene/level_renderer.h"
#include "polaris/features/scene/level_renderer_internal.h"

namespace openrac::scene {

using namespace render_detail;

void LevelScene::remember_mobys(const std::vector<Instance>& instances) {
    auto& layout = m_moby_layout;
    const auto& groups = m_groups[static_cast<std::size_t>(Layer::Mobys)];

    layout.keys.resize(instances.size());
    layout.group.resize(instances.size());
    layout.slot.resize(instances.size());
    layout.spheres.resize(instances.size());
    layout.filled.assign(groups.size(), 0);
    layout.sphere_off = moby_sphere_culling_off();

    // Each instance's group, by its key (build_groups' lists are the groups, in order), and its
    // place in it, in the order build_groups appended it.
    for (std::size_t n = 0; n < instances.size(); ++n) {
        const std::uint32_t key = group_key(instances[n]);
        const std::size_t group = m_group_of_key.at(key);

        layout.keys[n] = key;
        layout.group[n] = static_cast<std::uint32_t>(group);
        layout.slot[n] = layout.filled[group]++;
        layout.spheres[n] = instances[n].world_sphere;
    }

    layout.valid = true;
}

void LevelScene::rewrite_moby(std::size_t n, const Instance& instance) {
    auto& layout = m_moby_layout;
    DrawGroup& g = m_groups[static_cast<std::size_t>(Layer::Mobys)][layout.group[n]];
    const std::uint32_t slot = layout.slot[n];
    const InstanceData data = instance_data(instance);
    const auto& sphere = instance.world_sphere;

    // NOLINTBEGIN(bugprone-suspicious-memory-comparison): the bits sent, on purpose
    const bool moved = std::memcmp(&g.cpu_instances[slot], &data, sizeof(data)) != 0
                       || std::memcmp(layout.spheres[n].data(), sphere.data(), sizeof(sphere)) != 0;
    // NOLINTEND(bugprone-suspicious-memory-comparison)
    g.cpu_instances[slot] = data;

    // Floating mobys keep their ids in step with their place.
    if (g.floats_on_water) {
        g.floating_ids[slot] = instance.temporal_id;
    }

    g.occlusion[slot] = instance.occlusion;

    // The same pose and sphere give the same bounds as before.
    if (moved) {
        g.caster_bounds[slot] =
            instance_bounds(m_models[g.model], data, sphere, layout.sphere_off, g.floats_on_water);
        layout.spheres[n] = sphere;
    }

    // The GPU's form also carries the PVS word, which may change with the same pose.
    g.gpu_bounds[slot] = gpu_cull_bounds(g.caster_bounds[slot], data, g.occlusion[slot]);
}

bool LevelScene::rewrite_mobys(const std::vector<Instance>& instances) {
    auto& layout = m_moby_layout;
    auto& groups = m_groups[static_cast<std::size_t>(Layer::Mobys)];

    // No layout, one of another count of mobys, or bounds made with the sphere switch otherwise
    // (OPENRAC_MOBY_SPHERE_CULL_OFF changed since): they are grouped again.
    if (!layout.valid || instances.size() != layout.keys.size()
        || layout.filled.size() != groups.size()
        || layout.sphere_off != moby_sphere_culling_off()) {
        return false;
    }

    // A moby of another class, blend or shadow role at a place: the membership changed.
    for (std::size_t n = 0; n < instances.size(); ++n) {
        // Another key at this place: grouped again.
        if (group_key(instances[n]) != layout.keys[n]) {
            return false;
        }
    }

    // Each moby's attributes into its place; its bounds again only when its pose or sphere moved.
    for (std::size_t n = 0; n < instances.size(); ++n) {
        rewrite_moby(n, instances[n]);
    }

    // Each group's instances sent, and what build_groups derives from them made again.
    for (DrawGroup& g : groups) {
        fill_group(g, g.cpu_instances, renderer::gpu::Usage::Stream);
        g.shadow_solid_instances = solid_shadow_instances(g.cpu_instances);
        merge_group_box(
            g, std::none_of(g.cpu_instances.begin(), g.cpu_instances.end(), [](const auto& data) {
                return data.moby_light[3] > 1.5f;
            })
        );
        g.camera_valid = false;
        g.pvs_valid = false;
    }

    return true;
}

void LevelScene::set_moby_instances(
    const std::vector<Instance>& instances, const std::vector<JointColumns>& matrices
) {
    upload_palette(matrices);
    set_instances(Layer::Mobys, instances);
}

void LevelScene::set_palette(const std::vector<JointColumns>& matrices) {
    if (upload_palette(matrices) && !m_folded_moby_source.empty()) {
        // A caller may change the palette without replacing the instances. Reevaluate folded
        // transforms before any pass can see the new skin with the old world matrix.
        m_camera_visibility[static_cast<std::size_t>(Layer::Mobys)].recording = 0;

        if (!renderer::render_opt::enabled(renderer::render_opt::Opt::MobyPoseInPlace)
            || !rewrite_mobys(m_folded_moby_source)) {
            regroup_layer(Layer::Mobys, m_folded_moby_source);
        }
    }
}

bool LevelScene::upload_palette(const std::vector<JointColumns>& matrices) {
    // The CPU time of the joint palette's upload, every frame the mobys move.
    const stats::Scope pass("moby palette");

    // No joints this frame: the texture keeps the last palette.
    if (matrices.empty()) {
        return false;
    }

    // Whole rows: the matrices, then zeros to the end of the last row.
    constexpr std::size_t kPerRow = kPaletteWidth / 4;
    const std::size_t rows = (matrices.size() + kPerRow - 1) / kPerRow;

    stats::gauge("moby palette rows", double(rows));

    // The texture holds these joints already, bit for bit (a still palette): nothing is sent.
    if (renderer::render_opt::enabled(renderer::render_opt::Opt::MobyPoseInPlace)
        && rows <= m_palette_rows && same_palette(matrices, m_palette_data, rows * kPerRow)) {
        stats::gauge("moby palette changed rows", 0);
        stats::gauge("moby palette uploaded rows", 0);
        stats::gauge("moby palette upload calls", 0);
        return false;
    }

    // With the same row count, only the rows that changed are sent.
    if (renderer::render_opt::enabled(renderer::render_opt::Opt::MobyPoseInPlace)
        && rows <= m_palette_rows && m_palette_data.size() == rows * kPerRow) {
        send_changed_palette_rows(copy_changed_rows(matrices, m_palette_data, rows), rows);
        return true;
    }

    send_whole_palette(matrices, rows);

    return true;
}

PaletteRuns LevelScene::copy_changed_rows(
    const std::vector<JointColumns>& matrices, std::vector<JointColumns>& held, std::size_t rows
) {
    constexpr std::size_t kPerRow = kPaletteWidth / 4;
    std::array<JointColumns, kPerRow> last{};
    const auto tail = matrices.size() - ((rows - 1) * kPerRow);

    std::copy_n(matrices.data() + ((rows - 1) * kPerRow), tail, last.data());
    PaletteRuns found;

    // Compare each row with what the texture holds; the last row is padded with zeros.
    for (std::size_t row = 0; row < rows; ++row) {
        const auto* source = row + 1 == rows ? last.data() : matrices.data() + (row * kPerRow);
        auto* previous = held.data() + (row * kPerRow);

        // An unchanged row is not sent.
        // NOLINTNEXTLINE(bugprone-suspicious-memory-comparison): the bits sent, on purpose
        if (std::memcmp(source, previous, sizeof(last)) == 0) {
            continue;
        }

        std::copy_n(source, kPerRow, previous);
        ++found.changed_rows;
        found.add(row);
    }

    return found;
}

void PaletteRuns::add(std::size_t row) {
    // Up to eight runs of changed rows are kept; past that, the count says there were more.
    if (count > runs.size()) {
        return;
    }

    // A row right after the last run extends it.
    if (count != 0 && runs[count - 1].second == row) {
        runs[count - 1].second = row + 1;
    } else if (count < runs.size()) {
        // A new run, while there is room for one.
        runs[count++] = {row, row + 1};
    } else {
        // No room: count it, so the upload falls back to whole rows.
        ++count;
    }
}

void LevelScene::send_changed_palette_rows(const PaletteRuns& found, std::size_t rows) {
    constexpr std::size_t kPerRow = kPaletteWidth / 4;

    static const bool& full_upload =
        stats::probe("OPENRAC_VK_PALETTE_PARTIAL_OFF", "Upload complete Vulkan joint palettes");

    stats::gauge("moby palette changed rows", double(found.changed_rows));
    // Limit transfer calls when dirty rows are scattered or cover most of the palette.
    const bool sparse =
        !full_upload && found.count <= found.runs.size() && found.changed_rows <= rows / 2;

    const auto upload_rows = [&](std::size_t first, std::size_t end) {
        m_palette.update(
            {.y = static_cast<int>(first),
             .width = kPaletteWidth,
             .height = static_cast<int>(end - first)},
            std::as_bytes(
                std::span(m_palette_data).subspan(first * kPerRow, (end - first) * kPerRow)
            )
        );
    };

    // Few runs of few rows: send each run; else send every row in one call.
    if (sparse) {
        // One upload call per run.
        for (const auto& [first, end] : std::span(found.runs).first(found.count)) {
            upload_rows(first, end);
        }
    } else {
        upload_rows(0, rows);
    }

    stats::gauge("moby palette uploaded rows", double(sparse ? found.changed_rows : rows));
    stats::gauge("moby palette upload calls", double(sparse ? found.count : 1));
}

void LevelScene::send_whole_palette(const std::vector<JointColumns>& matrices, std::size_t rows) {
    constexpr std::size_t kPerRow = kPaletteWidth / 4;

    stats::gauge("moby palette changed rows", double(rows));
    stats::gauge("moby palette uploaded rows", double(rows));
    stats::gauge("moby palette upload calls", 1);
    m_palette_data.assign(rows * kPerRow, JointColumns{});
    std::copy(matrices.begin(), matrices.end(), m_palette_data.begin());

    // The texture keeps its storage while the palettes fit in it: only its texels are sent. It is
    // read texel for texel.
    if (rows > m_palette_rows) {
        m_palette.make(
            {.width = kPaletteWidth,
             .height = static_cast<int>(rows),
             .format = renderer::gpu::Format::Rgba32Float,
             .sampler = renderer::gpu::kNearest},
            renderer::gpu::bytes_of(m_palette_data)
        );
        m_palette_rows = rows;
    } else {
        m_palette.update(
            {.width = kPaletteWidth, .height = static_cast<int>(rows)},
            renderer::gpu::bytes_of(m_palette_data)
        );
    }
}

}  // namespace openrac::scene
