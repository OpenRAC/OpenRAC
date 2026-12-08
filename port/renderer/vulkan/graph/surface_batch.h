// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Private scoped chain hooks used by existing graph and GL-shaped recording entry points.
#pragma once
#include <functional>
#include <variant>

#include "common/result.h"

namespace openrac::vkgl {
class GraphExecution;

namespace detail {
class SurfaceBatch;
struct PreparedDispatch;
// Distinguishes mutable compute setup from commands whose bindings and captures are already stable.
enum class SurfaceWork {
    Compute,
    Prepared,
    Raster,
    Ordered
};
// A surface callback, taking a pass index or nothing.
using SurfaceCallback = std::variant<std::function<void(unsigned)>, std::function<void()>>;

// Borrows setup callbacks; a deferred node copies the original callable without wrapping it.
struct SurfaceRecord {
    // Borrows a callback that takes the pass index.
    explicit SurfaceRecord(const std::function<void(unsigned)>& record) : m_indexed(&record) {}

    // Borrows a callback that takes no argument.
    explicit SurfaceRecord(const std::function<void()>& record) : m_plain(&record) {}

    // Returns whether the borrowed callback is non-empty.
    explicit operator bool() const { return m_indexed ? bool(*m_indexed) : bool(*m_plain); }

    // Calls the callback, passing `index` when it takes one.
    void operator()(unsigned index) const {
        // Call whichever callback was given.
        if (m_indexed) {
            (*m_indexed)(index);
        } else {
            (*m_plain)();
        }
    }

    // Returns a copy of the callback that outlives the borrow.
    [[nodiscard]] SurfaceCallback own() const {
        return m_indexed ? SurfaceCallback{*m_indexed} : SurfaceCallback{*m_plain};
    }

private:
    const std::function<void(unsigned)>* m_indexed = nullptr;  // The indexed callback, or null.
    const std::function<void()>* m_plain = nullptr;            // The plain callback, or null.
};

// Returns true only while a scoped chain collects its resource and binding declarations.
bool collecting_surface_chain();
// Executes pending declarations before a synchronous native provider returns its dispatch result.
[[nodiscard]] Result<void> flush_surface_chain();
// Adds borrowed graph declarations and owned execution packets to the current scoped chain.
[[nodiscard]] Result<void> collect_surface_graph(
    GraphExecution& source, SurfaceRecord record, SurfaceWork kind
);
// Captures immutable dispatch bindings; false leaves the ordinary immediate path active.
bool collect_surface_dispatch(PreparedDispatch& packet);
// Rejects unrepresented graphics/submission work before it can bypass a deferred producer.
void require_surface_execution();
}  // namespace detail
}  // namespace openrac::vkgl
