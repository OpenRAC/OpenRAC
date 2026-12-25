// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// What the files of the texture pool share (texture_pool.h).

#pragma once

#include <cstdint>
#include <string_view>
#include <vector>

#include "polaris/assets/textures/sharp_cells.h"
#include "polaris/assets/textures/texture_pack.h"
#include "polaris/assets/textures/texture_pool.h"
#include "polaris/core/frame/ui_records.h"
#include "polaris/gpu/device.h"
#include "polaris/gpu/format.h"
#include "polaris/gpu/rect.h"

namespace openrac::renderer {

// The texels of a grid `w` x `h`.
inline std::size_t cells(int w, int h) {
    return static_cast<std::size_t>(w) * static_cast<std::size_t>(h);
}

// A texture pack's picture of `image` (texture_pack::replace). A texture a built-in painted (the
// key prompts, sharp_cells.h) is looked up as the game made it, so the pack's font fits whatever
// keys are bound, and its painted cells are drawn over the pack's picture (draw_cells). `cells`
// gets the painted cells and `game` the texture as the game made it; both stay empty when it was
// not painted.
bool replace_painted(
    Rgba8Image& image,
    const texture_pack::Origin& origin,
    texture_pack::Replacement* replaced,
    std::vector<sharp_cells::Found>& cells,
    Rgba8Image& game
);

// The GPU's format of a texture in `format`'s blocks, which is not None.
gpu::Format stored_format(BlockFormat format);

// A built-in's sharper picture of a texture it painted (the key prompts), with the keys drawn from
// a pack's glyph atlas over it; only on the GPU. Null when no page matches. `what` and `id` name
// the texture in the log.
std::shared_ptr<const Rgba8Image> sharp_upload(
    const Rgba8Image& image,
    const std::vector<sharp_cells::Found>& painted,
    bool dump,
    std::string_view what,
    std::uint64_t id
);

}  // namespace openrac::renderer
