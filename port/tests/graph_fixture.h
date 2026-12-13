// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Submits synthetic fixture draws and dispatches that have no production pass.
#pragma once

#include <functional>

namespace openrac::test {
// Runs `draw` inside a render graph pass of its own on Vulkan when no graph is active, else
// directly.
void fixture_draw(const std::function<void()>& draw);
// Runs `dispatch` inside a compute pass of its own on Vulkan when no graph or surface chain is
// active, else directly.
void fixture_dispatch(const std::function<void()>& dispatch);

// Calls `draw` with `args` through fixture_draw.
template <class Draw, class... Args>
void graph_draw(Draw draw, Args... args) {
    fixture_draw([&] { draw(args...); });
}

// Calls `dispatch` with `args` through fixture_dispatch.
template <class Dispatch, class... Args>
void graph_dispatch(Dispatch dispatch, Args... args) {
    fixture_dispatch([&] { dispatch(args...); });
}
}  // namespace openrac::test
