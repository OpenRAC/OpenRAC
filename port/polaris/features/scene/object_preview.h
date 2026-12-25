// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The developer object viewer: a private copy of one selected object (its mesh, textures and
// displayed pose), an orbit camera around it, and the GPU side that draws it into its own target.
// It owns its resources and is independent of the game's GPU resources and the gameplay camera.
// It never reads live game memory; the lighting beyond neutral shading comes from a provider.

#pragma once

#include <memory>

#include "common/result.h"
#include "polaris/core/frame/raster_pass.h"
#include "polaris/core/framebuffer.h"
#include "polaris/core/renderer.h"
#include "polaris/core/shader.h"
#include "polaris/features/scene/object_picker.h"
#include "polaris/gpu/buffer.h"
#include "polaris/gpu/texture.h"
#include "polaris/gpu/vertex_inputs.h"

namespace openrac::scene {
// The glass settings the material studio gives a part, sent to the shader's glass uniforms.
struct PreviewGlass {
    renderer::Vec3 tint{};  // Colour of the light passing through.
    // How much light passes through, how opaque the reflection is, and how much the texture's
    // colour shows.
    float transmission = 0, reflection_opacity = 1, texture_colour = 0;
    bool texture_alpha = false;  // True when the texture's alpha scales the glass's coverage.
};

// The reflection settings the material studio gives a part; a part without them draws with its
// level material alone.
struct PreviewOptics {
    renderer::Vec3 tint{1, 1, 1};  // Colour of the reflection.
    // The surface's roughness, reflectivity, reflection strength and metalness.
    float roughness = 1, reflectivity = 0, strength = 0, metallic = 0;
    std::optional<PreviewGlass> glass;  // Set when the part is drawn as glass.
};

// One selected material run, with a private texture index and compact vertex range.
struct PreviewPart {
    scene::Material material;  // The material drawn, its images renumbered into `images`.
    // The part's first vertex and vertex count in PreviewMesh::vertices.
    unsigned first = 0, count = 0;
    int source_material = -1;  // The level material it came from.
    // The level's colour and emission image indices, to tell when a material edit changes them.
    int source_image = -1, source_emission = -1;
    std::optional<PreviewOptics> optics;  // The studio's optics; empty until it edits the part.
};

// CPU-owned selection, including original skin weights for following subsequent displayed poses.
struct PreviewMesh {
    // The unposed vertices copied from the level, and the same ones posed and framed for drawing.
    std::vector<scene::Vertex> source, vertices;
    std::vector<PreviewPart> parts;            // One per material run, in vertex order.
    std::vector<renderer::Rgba8Image> images;  // The images the parts use; cleared once uploaded.
    std::vector<scene::ModelJoint> bones;      // The model's joints with their bind frames.
    std::vector<renderer::Mat4> bone_pose;     // Each joint's frame in the shown pose.
    scene::Instance instance;                  // The instance the shown pose came from.
    renderer::Vec3 pivot{};                    // Centre of the first posed box, before framing.
    float radius = 1;  // Studio positions and ranges are in selected-object radii.
};

// Resolves stable moby identity, or the selected static instance; no live memory reads.
const scene::Instance* preview_instance(
    const scene::LevelData& level, const scene::PickHit& hit, std::span<const scene::Instance> live
);
// Extracts only the selected model (terrain: selected primitive), textures and displayed pose.
Result<PreviewMesh> preview_mesh(
    const scene::LevelData& level,
    const scene::PickHit& hit,
    const scene::Instance& instance,
    std::span<const renderer::Mat4> palette,
    const MaterialBindings* materials = nullptr
);
// Builds a unit sphere with one part of `material`, for previewing a material on its own.
// `source_material` is the level material it stands for.
PreviewMesh preview_uv_sphere(const LevelData&, int source_material, const Material&);
// Reposes the private compact mesh; invalid palettes fail explicitly, preserving the previous pose.
Result<void> preview_pose(
    PreviewMesh& mesh, const scene::Instance& instance, std::span<const renderer::Mat4> palette
);

// Orbit camera around the selection, independent of gameplay and expressed in object radii.
struct PreviewOrbit {
    // Yaw about Z and pitch above the horizon in radians, the eye's distance from the focus in
    // radii, and the free-fly speed.
    float yaw = -1.2f, pitch = .25f, distance = 2.5f, fly_speed = 2;
    renderer::Vec3 focus{};  // The point the camera turns about, in studio space.
    // Bounded mouse deltas; poles and zoom cannot make the view singular.
    void move(float x, float y, float wheel);
    // Pan in camera axes; fly look preserves the eye while orbit preserves the focus.
    void navigate(float x, float y, bool fly);
    // Moves the focus by `movement` given in camera axes.
    void travel(const renderer::Vec3& movement);
    // Builds the same reversed-depth projection used by the game renderer.
    [[nodiscard]] renderer::Camera camera(float aspect) const;
};

// Optional surface-lighting provider; the general viewer never includes enhanced renderer code.
class PreviewLighting {
public:
    virtual ~PreviewLighting() = default;
    // Supplies preview_illumination, leaving texture/alpha/material handling in the general viewer.
    [[nodiscard]] virtual std::string source() const = 0;
    // Updates private lighting resources before this view is drawn.
    virtual void prepare(std::uint64_t frame) = 0;

    // True when the provider needs a depth prepass to cull its lights.
    [[nodiscard]] virtual bool wants_depth() const { return false; }

    // Culls lights against the prepass's depth texture for a view of the given width and height.
    virtual void cull(unsigned, const renderer::Camera&, int, int) {}

    // Sets the provider's uniforms on the shader for the opaque pass or, when false, the others.
    virtual void bind(const renderer::Shader&, const renderer::Camera&, bool) const = 0;
    // Frees the provider's graphics resources; called with the context current.
    virtual void release() = 0;
};

// Selected object's local/bone frame into the normalized studio, also valid for frozen poses.
std::optional<renderer::Mat4> preview_attachment(const PreviewMesh& mesh, int joint);

// Created and released on the overlay thread after render-worker ownership has returned.
class ObjectPreview {
public:
    ObjectPreview() = default;
    ObjectPreview(const ObjectPreview&) = delete;
    ObjectPreview& operator=(const ObjectPreview&) = delete;
    ObjectPreview(ObjectPreview&&) = delete;
    ObjectPreview& operator=(ObjectPreview&&) = delete;
    ~ObjectPreview();
    // Uploads an owned snapshot; failures release partial resources.
    Result<void> select(PreviewMesh mesh, std::unique_ptr<PreviewLighting> lighting = {});
    // Updates only vertex positions/normals; frozen previews simply do not call this.
    Result<void> pose(const scene::Instance&, std::span<const renderer::Mat4> palette);
    // Restores the source mesh and bone bind frames without altering the live game actor.
    Result<void> bind_pose();
    // Updates live material uniforms. A changed texture requires a new owned snapshot.
    bool update_material(std::size_t part, const Material&, const PreviewOptics&);
    // Draws a private target using the production Forward+ light table, cones, falloff and GGX.
    Result<void> draw(int width, int height, const PreviewOrbit&);

    // The lighting provider, or null for neutral shading.
    PreviewLighting* lighting() const { return m_lighting.get(); }

    // Releases before context teardown, window close or level replacement; safe when already empty.
    void release();

    // The private colour image for ImGui; zero means no selection has been uploaded.
    unsigned texture() const { return m_target.colour_texture(); }

    // Native test/debug readback; never changes game rendering.
    const renderer::FrameBuffer& target() const { return m_target; }

    // The current owned pose, also usable without GPU access in regression tests.
    const PreviewMesh& mesh() const { return m_mesh; }

private:
    // Creates vertex attributes and uploads the compact pose buffer.
    void upload_vertices();
    // Uploads only referenced material images, plus an opaque white fallback.
    void upload_images();
    // Binds `material`'s colour image to unit 0 and its emission image to unit 1, the white
    // fallback for one it lacks, with its wrapping.
    void bind_part_images(const Material& material);
    // Draws cutout/opaque first, then source-over transparent material runs.
    void draw_parts(bool transparent);
    // Records one raster pass, named `name`, that draws the opaque or transparent parts.
    void record_parts(std::string_view name, bool transparent);
    // Apply private target and camera state without borrowing world resources.
    void bind_target(const renderer::Camera&, int width, int height);
    // Opaque/partial-alpha passes share the optional private depth culler.
    void draw_surfaces(const renderer::Camera&, int width, int height);
    PreviewMesh m_mesh;                            // The selection as last posed.
    renderer::FrameBuffer m_target;                // The private colour and depth target.
    renderer::Shader m_shader;                     // The viewer's shader with the provider's code.
    std::unique_ptr<PreviewLighting> m_lighting;   // The lighting provider, if any.
    std::vector<renderer::gpu::Texture> m_images;  // The part images, white fallback last.
    std::vector<renderer::RasterTexture> m_reads;  // The same, as the raster passes list them.
    renderer::gpu::VertexInputs m_inputs;          // Empty with nothing selected.
    renderer::gpu::Buffer m_vertices;              // Its vertices.
    std::uint64_t m_frame = 0;  // Frames drawn, passed to the provider's prepare.
};
}  // namespace openrac::scene
