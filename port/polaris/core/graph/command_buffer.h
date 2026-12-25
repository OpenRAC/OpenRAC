// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Owned transfer packets and pipeline command contracts for graph executors.
#pragma once

#include <array>

#include "polaris/core/graph/frame_graph.h"

namespace openrac::renderer::graph {

// A copy of a byte range from one graph buffer to an offset in another.
struct BufferCopy {
    BufferHandle source;               // Buffer read from.
    BufferRange bytes;                 // Bytes of the source copied.
    BufferHandle destination;          // Buffer written to.
    std::uint64_t destination_offset;  // Byte offset of the copy in the destination.
};

// An upload of a buffer's bytes into the first mip and layer of a colour image.
struct BufferToImageCopy {
    BufferHandle source;      // Buffer read from.
    BufferRange bytes;        // Bytes of the source uploaded.
    ImageHandle destination;  // Image written to.
};

// The rectangles of a blit, in pixels, with its filter and an optional clear of the destination.
struct BlitRegion {
    std::array<int, 2> source_begin{};       // Source corner the blit starts at, x and y.
    std::array<int, 2> source_end{};         // Opposite source corner, x and y.
    std::array<int, 2> destination_begin{};  // Destination corner the blit starts at, x and y.
    std::array<int, 2> destination_end{};    // Opposite destination corner, x and y.
    bool linear = false;                     // True for linear filtering, false for nearest.
    // A clear covers the destination when the blit only writes a rectangle within it.
    std::optional<std::array<float, 4>> clear{};
};

// A scaled copy of a rectangle from one colour image to another.
struct ImageBlit {
    ImageHandle source;       // Image read from.
    ImageHandle destination;  // Image written to.
    BlitRegion region;        // Rectangles, filter and clear of the blit.
};

// How a whole image is moved into another.
enum class ImageTransferKind : std::uint8_t {
    Copy,           // Plain copy.
    ResolveColour,  // Multisample colour resolve.
    ResolveDepth    // Multisample depth resolve.
};

// A copy or resolve of a whole image into another.
struct FullImageTransfer {
    ImageHandle source;       // Image read from.
    ImageHandle destination;  // Image written to.
    Aspect aspect;            // Aspect moved.
    ImageTransferKind kind;   // Copy or resolve.
};

// One transfer command a pass records.
using Command = std::variant<BufferCopy, BufferToImageCopy, ImageBlit, FullImageTransfer>;

// A non-indexed draw, with the arguments of vkCmdDraw.
struct Draw {
    unsigned vertices;        // Vertex count.
    unsigned instances;       // Instance count.
    unsigned first_vertex;    // First vertex index.
    unsigned first_instance;  // First instance index.
};

// An indexed draw, with the arguments of vkCmdDrawIndexed.
struct DrawIndexed {
    unsigned indices;         // Index count.
    unsigned instances;       // Instance count.
    unsigned first_index;     // First index in the index buffer.
    int vertex_offset;        // Value added to each index.
    unsigned first_instance;  // First instance index.
};

// An indexed draw whose arguments come from a buffer, as in vkCmdDrawIndexedIndirect.
struct DrawIndexedIndirect {
    std::uint64_t offset;  // Byte offset of the first argument record.
    unsigned count;        // Number of draws.
    unsigned stride;       // Bytes between argument records.
};

// A compute dispatch.
struct Dispatch {
    std::array<unsigned, 3> groups;  // Work group counts in x, y and z.
};

// One pipeline command a pass records.
using PipelineCommand = std::variant<Draw, DrawIndexed, DrawIndexedIndirect, Dispatch>;

// Validates the pipeline class against the pass. Bindings are checked by the executor.
[[nodiscard]] Result<void> validate_pipeline_command(
    const Pass& pass, const PipelineCommand& command
);

// CPU-side commands for one pass. The backend resolves graph handles to native allocations.
class CommandBuffer {
public:
    // Records a copy of `bytes` of `source` to `destination` at `destination_offset`.
    void copy_buffer(
        BufferHandle source,
        BufferRange bytes,
        BufferHandle destination,
        std::uint64_t destination_offset
    );
    // Records an upload of `bytes` of `source` into `destination`.
    void copy_buffer_to_image(BufferHandle source, BufferRange bytes, ImageHandle destination);
    // Records a blit of `region` from `source` to `destination`.
    void blit(ImageHandle source, ImageHandle destination, BlitRegion region);
    // Records a whole-image copy or resolve of `aspect` from `source` to `destination`.
    void transfer_image(
        ImageHandle source, ImageHandle destination, Aspect aspect, ImageTransferKind kind
    );
    // Checks the commands against `pass`: each range valid, and each use matched by a declaration.
    [[nodiscard]] Result<void> validate(const Pass& pass) const;
    // Derives the exact transfer declarations without inventing extra writes.
    [[nodiscard]] Pass declarations(std::string name) const;
    // Returns a copy with every handle moved by `resources`; an error when one is not covered.
    [[nodiscard]] Result<CommandBuffer> remap(const ResourceRemap& resources) const;

    // Returns the recorded commands in order.
    [[nodiscard]] std::span<const Command> commands() const;

private:
    // Adds a command, moving the storage to a vector once there is more than one.
    void append(Command command);
    // Most transfer passes contain a single command.
    std::variant<std::monostate, Command, std::vector<Command>> m_commands;
};

}  // namespace openrac::renderer::graph
