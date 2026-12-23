// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Every texture the renderer draws with, converted to RGBA8 and uploaded to
// the GPU once. After OpenGOAL's TexturePool (jak-project, TexturePool.cpp),
// with its central rule: a texture's base pointer in the chip's memory (TBP)
// is an identifier, not an address. Ratchet & Clank streams each pass's
// textures into the same area of that memory (RENDERER.md, section 5), so
// the pool never keeps an image of the memory; it keeps, per base pointer, what
// the game last put there:
//
//   - a texture converted ahead of time, from the assets extracted from the
//     player's disc (add() then place(): the way the game's texture paging
//     will hand the renderer its textures), or
//   - the pixels of an image transfer the game sent itself (upload(): the 2D
//     path's fonts and HUD images, sent in GIF IMAGE packets).
//
// A draw asks for a texture by its TEX0 register (resolve()); the pool finds
// what is at that base pointer, converts it with the CLUT at the CLUT pointer,
// and caches the result by content, so a texture the game sends every frame
// is converted once.

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "renderer/direct/gs.h"
#include "renderer/textures/pcsx2_pack.h"
#include "renderer/textures/texture.h"
#include "renderer/textures/texture_filter.h"
#include "renderer/textures/texture_pack.h"

namespace openrac::renderer {

struct UiIndexed;

class Shader;

// A rectangle the game sent to the chip with an image transfer.
struct ImageUpload {
    std::uint32_t dbp = 0;  // destination base, in 256-byte blocks
    std::uint32_t dbw = 1;  // destination buffer width, in 64-pixel units
    std::uint8_t dpsm = gs::kPsmct32;
    std::uint32_t x = 0;  // destination rectangle
    std::uint32_t y = 0;
    std::uint32_t width = 0;         // its width in pixels
    std::uint32_t height = 0;        // its height in pixels
    std::vector<std::uint8_t> data;  // raster order, in dpsm
    bool generated = false;          // the game produces these pixels at runtime

    // Past the pages this transfer can replace, as TexturePool::upload_at resolves them.
    [[nodiscard]] std::uint32_t end_block() const;
};

// A converted texture, valid for the life of the pool (or until end_frame()
// drops it after a long time unused). 0 is never a texture.
using TextureHandle = std::uint32_t;

// What TexturePool::prepare made, for the log line of a level's load.
struct PreparedTextures {
    std::size_t textures = 0;        // GL textures created (those that had one are not counted).
    std::size_t staged_bytes = 0;    // Their texels as uploaded: the first level, RGBA8.
    std::size_t resident_bytes = 0;  // What they hold on the GPU, mip chains included.
    std::size_t batches = 0;         // Runs of uploads with a glFinish between two of them.
};

// The game's textures as GL textures: the image transfers it sends, converted per draw, the 2D
// layer's own images, and a texture pack's pictures in their place. Owns its GL textures.
class TexturePool {
public:
    // Makes the pool with its placeholder, a magenta and black checker.
    TexturePool();
    // Frees nothing of GL: release_gl() does that while the context exists.
    ~TexturePool();
    TexturePool(const TexturePool&) = delete;
    TexturePool& operator=(const TexturePool&) = delete;

    // ---- What the game puts in the chip's memory ----

    // An image transfer. It replaces whatever was last uploaded at the same
    // base pointer.
    void upload(ImageUpload upload);

    // A picture put in a frame buffer's memory outside the display list (a movie's frame, at
    // `block`, PSMCT32 `width_units` wide, RGBA rows top first): drawn from there as a texture, not
    // as the frame, until it is forgotten. One GL texture per block, its texels replaced in place
    // each time (no hash, no conversion, no new texture per movie frame).
    void set_picture(
        std::uint32_t block,
        std::uint32_t width_units,
        int width,
        int height,
        std::span<const std::uint8_t> rgba
    );

    // Returns whether a picture (set_picture) is at `block`.
    bool picture_at(std::uint32_t block) const { return m_pictures.contains(block); }

    // Drops the picture at `block` and its texture.
    void forget_picture(std::uint32_t block);

    // Same ordering/replacement semantics as upload(). For repeated immutable
    // frame inputs, reuse identical stored bytes without copying or rehashing.
    // Returns true when the existing storage was reused.
    bool upload_cached(const ImageUpload& upload);

    // A texture converted ahead of time. `scale` says how its alpha runs;
    // `mipmaps` gives its GL texture a mipmap chain and trilinear filtering
    // (3D geometry), otherwise it has one level, filtered as each draw says (nearest until then;
    // `linear`: bilinear, as the GS samples a texture whose TEX1 has MXL 0 and linear filters).
    TextureHandle add(
        Rgba8Image image,
        AlphaScale scale,
        std::string name,
        bool mipmaps = false,
        bool linear = false
    );

    // Frees a texture made with add(): its texels, its GL textures and any placement of it. The
    // pool keeps added textures until this is called, so a level's own textures go with the level.
    // An unknown or freed handle is ignored.
    void remove(TextureHandle texture);

    // Gives `texture` the frames of a texture pack's animated replacement (texture_pack.h): its
    // image stays the first frame, and gl_texture() gives the frame of the game's tick. Null:
    // none. Each frame's GL texture is made at its first use and freed with the texture.
    // Gives `texture` a mipmap chain, made from its first level when its GL texture is next made
    // (here at once when it has one already): the game's effect strips that tile a picture across
    // the world with a mipmapped TEX1 (the water planes' surface) read it so, where its UI and quad
    // textures keep one level. True when the texture has a chain now; false for a texture whose
    // blocks come from a texture pack (they carry the pack's own levels) or an unknown handle.
    bool ensure_mipmaps(TextureHandle texture);
    // Returns whether `texture` has a mip chain.
    bool has_mipmaps(TextureHandle texture) const;
    // Returns the mip levels of the picture drawn in `texture`'s place (a texture pack's, or a
    // built-in's sharper one), at least 1; 0 when the game's own texels are drawn.
    int replaced_levels(TextureHandle texture) const;

    // Gives `texture` an animated replacement's frames; one of a single frame, or null, takes them
    // away.
    void animate(TextureHandle texture, std::shared_ptr<const texture_pack::Animation> animation);

    // Gives `texture` a picture its GL texture is made from in place of its image, at any size (a
    // PCSX2 pack's picture of a level texture): shared, not copied, and its image keeps the texels
    // the CPU reads. Null: the image again. Made again at the next use when it has a GL texture.
    void set_drawn_picture(TextureHandle texture, std::shared_ptr<const Rgba8Image> picture);

    // Gives `texture` a texture pack KTX2's picture in GPU blocks (texture_pack.h): its GL texture
    // holds those, and its mip levels, instead of RGBA8 (a quarter of the memory); its image stays
    // for what the CPU reads. Null, blocks of another size than the image, or a texture with a
    // mip chain whose blocks have one level only (the GPU cannot make the chain from blocks):
    // RGBA8 as before.
    void set_blocks(TextureHandle texture, std::shared_ptr<const CompressedImage> blocks);

    // Gives `texture` a PCSX2 pack's picture in GPU blocks (BC1 to BC3, with its file's mip levels)
    // that its GL texture is made from at any size, as set_drawn_picture does with texels; its
    // image keeps the texels the CPU reads. Where the GPU cannot take them, or a texture with a
    // mip chain gets one level only, they are decoded to a drawn picture when the GL texture is
    // made. Null: the image again.
    void set_drawn_blocks(TextureHandle texture, std::shared_ptr<const CompressedImage> blocks);

    // Gives `texture` a PCSX2 pack's picture to draw in place of its image, shared with the pack's
    // cache: its blocks (set_drawn_blocks), else its texels (set_drawn_picture). An empty picture
    // changes nothing.
    void set_drawn(TextureHandle texture, const pcsx2_pack::Picture& picture);

    // set_drawn() for a level's texture, which stays on the GPU until remove(): the pool lets go of
    // the picture's texels once its GL texture is made. A level's pictures are gigabytes in some
    // packs, and a phone's GPU shares the same memory.
    void set_level_picture(TextureHandle texture, const pcsx2_pack::Picture& picture);

    // Whether `texture`'s GL texture holds blocks (set_blocks): its levels are its own, so the
    // game's mip levels are not put over them.
    bool has_blocks(TextureHandle texture) const { return m_entries[texture - 1].gl_blocks; }

    // The block format a pack's KTX2 is transcoded to on this GPU: BC7, else ASTC 4x4, else None
    // (RGBA8). OPENRAC_GL_HIDE_EXTENSIONS hides one to try the next. The context must be current.
    static BlockFormat gpu_block_format();

    // Whether this GPU takes textures in `format`'s blocks (None: never). The context must be
    // current.
    static bool takes_blocks(BlockFormat format);

    // What texture_pack::replace() found for `texture`, a texture added by its owner (an effect's,
    // a particle's): its pack hash, for watch(), and its frames when animated (animate()); with
    // hashes of the texels and the palette it was made from, so that the dump can tell a palette
    // cycle (0: not known).
    void set_replacement(
        TextureHandle texture,
        texture_pack::Replacement replacement,
        std::uint64_t texels_hash = 0,
        std::uint64_t palette_hash = 0
    );

    // For a pack maker's dump (texture_pack::CycleWatch): `texture` drawn this tick in `slot`, a
    // place its owner names in at most 33 bits (an effect's quad). Nothing unless textures are
    // dumped.
    void watch(std::uint64_t slot, TextureHandle texture);

    // The game's tick the frame shows (FrameInput::frame): the clock of animated replacements, so
    // that they pause with the game and run alike at any frame rate.
    void set_tick(std::uint64_t tick) { m_tick = tick; }

    // The anisotropic filter of every texture with a mipmap chain (the world's): 1 is none, up to
    // what the driver offers (max_anisotropy(); 1 when it has no such filter). The textures on the
    // GPU now are set again; later ones get it as they are uploaded. The context must be current.
    void set_anisotropy(float samples);

    // Returns the anisotropy set now.
    float anisotropy() const { return m_anisotropy; }

    // Returns the most anisotropy the driver offers, 1 when none; asked once per run.
    static float max_anisotropy();

    // The game has put `texture` at base pointer `tbp`; draws that sample
    // there get it, whatever their TEX0 says about format and CLUT.
    void place(std::uint32_t tbp, TextureHandle texture);

    // The texture placed at `tbp`, if any.
    std::optional<TextureHandle> placed(std::uint32_t tbp) const {
        const auto found = m_placed.find(tbp);

        return found != m_placed.end() ? std::optional<TextureHandle>(found->second) : std::nullopt;
    }

    // A TEX0 with CLD set has loaded the CLUT at its CBP into the chip's CLUT buffer: the draws
    // after it read their palette from what was there then, even after the game puts something
    // else at that block (cld: 1 to 3 always load, 4 and 5 when CBP differs from CBP0 or CBP1,
    // which the caller decides).
    void load_clut(const gs::Tex0& tex0);

    // ---- What a draw samples ----

    // The texture TEX0 describes, converted with TEXA. Never 0: when nothing
    // is known at that base pointer, the placeholder (a checkerboard).
    // `dump_blend` is the active blend equation, or null for an unblended or unknown draw.
    // Only proven invisible empty-alpha uploads may be omitted from dumps; rendering is unchanged.
    // `clamp` is the draw's CLAMP: a PCSX2 pack may name the region it limits the texture to.
    TextureHandle resolve(
        const gs::Tex0& tex0,
        const gs::Texa& texa,
        const gs::Alpha* dump_blend = nullptr,
        const gs::Clamp& clamp = {}
    );

    // Returns the texture drawn for one that cannot be found.
    TextureHandle placeholder() const { return m_placeholder; }

    // The name a texture pack knows `texture` by (texture_pack.h), when the pool worked it out (a
    // pack, a dump or an interface run is on); 0 otherwise.
    std::uint64_t pack_hash(TextureHandle texture) const {
        return m_entries[texture - 1].pack_hash;
    }

    // The texture of a native 2D image (renderer::UiImage) whose content hashes to `hash`: made
    // from `image` the first time, the same handle from then on (for the pool's life). Its alpha
    // is the game's (0x80 opaque); bilinear, one level.
    // A texture pack's picture stands in for it (texture_pack.h, by its RGBA texels; or a
    // PCSX2-format pack's, by `indexed`'s indices and palette when given). `opaque`: it is drawn
    // without blending, so its alpha does not show (texture_pack::Origin::opaque).
    TextureHandle ui_image(
        std::uint64_t hash,
        const Rgba8Image& image,
        const UiIndexed* indexed = nullptr,
        bool opaque = false
    );

    // A distance field of `source` for drawing text sharp at any size, four times its size: in
    // alpha the signed distance to the glyphs' edge (0.5 on the edge, 1/8 per source texel), in red
    // the glyphs' own opacity (0..1) held up to that edge; made once per content of the source.
    TextureHandle distance_field(TextureHandle source);

    // The distance fields made from scratch so far: a field asked for again soon after it was
    // dropped is taken from those resting (kRestingFields), not made again.
    std::size_t fields_made() const { return m_fields_made; }

    // The dropped fields whose texels are kept, the latest: text that comes back after a pause
    // (a counter shown again) gets its field without the frame's hitch of making it, about 9 ms on
    // a fast phone and four times that on a slow one. A 256 x 128 page's field is 2 MB.
    static constexpr std::size_t kRestingFields = 4;

    // Returns the texels of `texture`: the PCSX2 pack's picture when one replaced it whole (an
    // upload's conversion or a 2D image), else its own.
    const Rgba8Image& image(TextureHandle texture) const;
    // Whether a PCSX2 pack's cropped pictures replaced `texture`.
    bool has_cropped_replacement(TextureHandle texture) const;
    // Whether a texture pack's picture replaced `texture` (an upload's conversion).
    bool has_pack_replacement(TextureHandle texture) const;
    // Whether a PCSX2 texture has been replaced by a picture from the pack (a DDS or PNG read from
    // disk).
    bool has_pcsx2_replacement(TextureHandle texture) const;
    // Returns what a draw's texture coordinates are multiplied by for `texture`, across and down.
    std::array<float, 2> uv_scale(TextureHandle texture) const;

    // Whether `texture` has an animated replacement's frames (animate()).
    bool animated(TextureHandle texture) const {
        return m_entries[texture - 1].animation != nullptr;
    }

    // Returns the scale the alpha of `texture` is in.
    AlphaScale alpha_scale(TextureHandle texture) const;
    // Returns the name `texture` is logged by.
    const std::string& name(TextureHandle texture) const;

    // ---- The GPU side; the GL context must be current ----

    // The GL texture, created on first use. Filtering and wrapping are set
    // by whoever binds it. An animated texture's is its frame at the tick (set_tick).
    unsigned gl_texture(TextureHandle texture);
    // Prepares the image a draw would sample without starting an unseen animation.
    std::pair<unsigned, unsigned> prepare_draw_texture(TextureHandle texture);

    // Creates the GL textures of `textures` that have none yet, as gl_texture() would at their
    // first use (the same texels, mip chain and sampler parameters, by the same code), so that
    // the frames after a level's load make none (docs/port/RENDER_PERF.md, R-13). The uploads go
    // in batches of at most kPrepareBatchBytes texels, with a glFinish between two batches. A
    // handle given twice is made once. Leaves no texture bound to unit 0's 2D target.
    PreparedTextures prepare(std::span<const TextureHandle> textures);

    // The texel bytes prepare() would send to the GPU for `textures`: of those without a GL texture
    // yet, the blocks as they are and a drawn picture at its own size.
    std::size_t prepare_bytes(std::span<const TextureHandle> textures) const;

    // The texel bytes prepare() uploads before it waits for the GPU, so that the staging a
    // driver holds stays bounded: level_01's 607 textures (26 MB as uploaded) are one run.
    static constexpr std::size_t kPrepareBatchBytes = std::size_t{32} << 20;

    // What a draw samples, from prepare_texture_colours().
    struct PreparedTextureColours {
        TextureHandle texture;  // The pool's texture.
        unsigned source;        // Its GL texture.
        unsigned upscaled;      // The GL texture of its upscaled colours, or 0.
        bool repeat_s;          // It repeats across.
        bool repeat_t;          // It repeats down.
    };

    // Resolve the sampled images before a graph pass declares its reads.
    PreparedTextureColours prepare_texture_colours(
        TextureHandle texture, TextureFilter filter, bool repeat_s, bool repeat_t
    );
    // Binds already prepared images. The material program must be current.
    void bind_texture_colours(const PreparedTextureColours& colours, const Shader& shader);

    // Bind cached RGB on unit 13, keeping the original on unit 0 for alpha.
    // Call after binding a material; restores the material program after a cache miss.
    void bind_upscaled_texture_colours(
        TextureHandle texture,
        const Shader& shader,
        TextureFilter filter,
        bool repeat_s = true,
        bool repeat_t = true
    );
    // Binds `texture` on the active unit with its wrap (a second texture of a draw; unit 0 takes
    // bind_upscaled_texture_colours).
    void bind_wrapped(TextureHandle texture, bool repeat_s, bool repeat_t);
    // Installs the provider of upscaled colours, releasing the one before.
    void set_upscaled_texture_colours(std::unique_ptr<UpscaledTextureColours> source);
    // Drop cached world colours while keeping the game's source textures.
    void clear_upscaled_texture_colours();

    // Returns whether a provider of upscaled colours is installed.
    bool has_upscaled_texture_colours() const { return m_upscaled_texture_colours != nullptr; }

    // Delete every GL texture (before the context goes away).
    void release_gl();

    // Once per frame: forget conversions of game uploads, and distance fields, that no draw has
    // used for kKeepFrames frames.
    void end_frame();

    // The frames an unused conversion is kept for.
    static constexpr std::uint32_t kKeepFrames = 120;
    // The same for a texture a PCSX2 pack replaced: 10 s at 120 fps. Its picture is big to upload
    // again, and a game that cycles textures (an animation, a palette) brings it back.
    static constexpr std::uint32_t kKeepPcsx2Frames = 1200;
    // Textures made again a frame once their PCSX2 picture is read (end_frame).
    static constexpr int kPcsx2RemakesPerFrame = 4;
    // The bytes of drawn pictures (set_drawn) a frame sends to the GPU while the game plays. Past
    // them, a texture is made of the game's own texels for now, and of its picture in a later
    // frame; the first picture of a frame always goes. prepare() is not held to it. A 2048 x 2048
    // RGBA8 picture took 7.5 ms of the render thread on Vulkan (measured: RTX 4070 Ti). The Vulkan
    // backend's texture staging buffer holds a frame's 16 MB, so the copies need no new memory.
#if defined(__ANDROID__)
    static constexpr std::size_t kDrawnBytesPerFrame = std::size_t{4} << 20;
#else
    static constexpr std::size_t kDrawnBytesPerFrame = std::size_t{16} << 20;
#endif

    // Live textures, the placeholder included.
    std::size_t size() const;

    // Whether an interface run notes this pool's textures (renderer/textures/interface_run.h): not
    // a pool that rebuilds them.
    void set_noting(bool noting) { m_noting = noting; }

private:
    bool m_noting = true;                                               // set_noting
    std::unordered_map<std::uint64_t, TextureHandle> m_ui_images;       // ui_image(), by hash
    std::unordered_map<std::uint64_t, TextureHandle> m_ui_game_images;  // the same, pack hidden

    // What one conversion of an upload depends on: the same key gives the same texture.
    struct Key {
        std::uint32_t tbp, tbw, tw, th, cbp;  // TEX0's base, width, size and CLUT base
        std::uint8_t psm, cpsm;               // TEX0's formats
        gs::Texa texa;                        // the TEXA it was converted with
        std::uint64_t pixels_hash, clut_hash, crop_border_hash;  // the bytes read, by hash
        std::uint64_t region;  // a PCSX2 pack's region of the texture (region_bits), else 0
        // Visible draws must not reuse a conversion that omitted its empty-alpha dump.
        bool skip_empty_alpha;
        // The upload is one the port made (ImageUpload::generated).
        bool generated;

        bool operator==(const Key&) const = default;
    };

    // The hash of a Key, for m_converted.
    struct KeyHash {
        // Hashes the sampling fields and export policy.
        std::size_t operator()(const Key& key) const;
    };

    // An upload kept at its base pointer.
    struct Stored {
        ImageUpload upload;          // the upload itself
        std::uint64_t hash = 0;      // its bytes' hash (hash_bytes)
        std::uint64_t sequence = 0;  // uploads in order: the later of two over one block is there
        std::uint32_t end = 0;       // past the last block its pages reach
    };

    // One 16 x 16 block a PCSX2 crop reads past the texture, and the upload it is in.
    struct CropBlock {
        int x, y;              // its texel corner in the texture
        std::uint32_t offset;  // how far into the upload, in blocks
        const Stored* upload;  // the upload, or null when none covers it
    };

    // Returns the blocks the crop extent `extent` covers past the texture's own.
    std::vector<CropBlock> crop_border(const gs::Tex0& tex0, std::array<int, 2> extent) const;

    // A CLUT as loaded into the chip's buffer: its rectangle in its format.
    struct Clut {
        std::vector<std::uint8_t> data;  // its texels, in raster order
        std::uint8_t cpsm = 0;           // its format
        int width = 0;                   // its row width in pixels
        int entries = 0;                 // 16 or 256
        std::uint64_t hash = 0;          // its upload's hash
    };

    // The upload a texture or CLUT at `block` is in: the one there, else the latest whose pages
    // reach over it (`offset` says how far into it, in blocks). Null when there is none.
    const Stored* upload_at(std::uint32_t block, std::uint32_t& offset) const;
    // Whether `upload` is the transfer already stored at its base pointer, byte for byte: then
    // only its order is renewed (and a texture placed there forgotten), as a new upload's would be.
    bool repeat_upload(const ImageUpload& upload);
    // The CLUT at tex0.cbp as it is in memory now; false when nothing was put there.
    bool clut_in_memory(const gs::Tex0& tex0, Clut& out) const;

    // One texture of the pool, by handle.
    struct Entry {
        bool live = false;             // in use; a free entry is in m_free
        bool from_upload = false;      // converted from game uploads: may be dropped
        bool field = false;            // a distance field (distance_field): may be dropped as well
        std::uint64_t field_hash = 0;  // its key in m_distance_fields
        bool mipmaps = false;          // made with a mip chain
        bool linear = false;           // filtered linearly
        std::uint8_t wrap = 0;  // the GL texture's clamp: bit 0 across, bit 1 down (0: repeats)
        Rgba8Image image;       // its texels
        bool cropped_replacement = false;  // has_cropped_replacement
        bool pack_replacement = false;     // has_pack_replacement
        // A sharper picture of it the GPU draws instead (sharp_cells.h, set_drawn_picture), or
        // null.
        std::shared_ptr<const Rgba8Image> sharp;
        // has_pcsx2_replacement.
        bool pcsx2_replacement = false;
        // Its drawn picture (`sharp`) is a PCSX2 pack's picture of the whole texture: image()
        // gives it in place of the game's texels.
        bool pcsx2_drawn = false;
        // Its PCSX2 picture is still being read in the background (pcsx2_pack.h): converted again
        // once ready. A 2D image (not from an upload) is found again by `ui_hash`.
        bool pcsx2_pending = false;
        // A 2D image whose texture pack picture is read in the background (Replacement::queued):
        // made again once the pack keeps it.
        bool pack_queued = false;
        // Its GL texture holds its image for now: its drawn picture waits for a frame's budget
        // (kDrawnBytesPerFrame), and end_frame() has it made again.
        bool picture_later = false;
        std::uint64_t ui_hash = 0;                  // a 2D image's hash, else 0
        std::array<float, 2> uv_scale{1.0f, 1.0f};  // uv_scale
        AlphaScale scale = AlphaScale::Gs;          // alpha_scale
        std::string name;                           // name
        unsigned gl = 0;                            // its GL texture, 0 until made
        std::uint64_t last_used = 0;                // the frame it was last drawn in
        Key key{};                                  // an upload's conversion key
        std::uint64_t pack_hash = 0;  // its texture pack hash (texture_pack::Replacement), or 0
        // Not dumped yet, as LiveWatch held it back on tick `held_tick`: dumped if it is still
        // drawn a while later (it settled, as a fade's last picture does).
        std::shared_ptr<const Rgba8Image> held;
        // The tick it was held back on.
        std::uint64_t held_tick = 0;
        // An animated replacement's frames (animate()): GL textures of frames past the first
        // (frame_gl[i - 1] is frame i; 0 until drawn) and the tick its clock started at.
        std::shared_ptr<const texture_pack::Animation> animation;
        // A pack KTX2's blocks (set_blocks), and whether the GL texture was made from them.
        std::shared_ptr<const CompressedImage> blocks;
        // The GL texture was made from `blocks`.
        bool gl_blocks = false;
        bool drawn_blocks = false;  // the blocks are a drawn picture's (set_drawn_blocks)
        bool gpu_only = false;      // its picture goes once on the GPU (set_level_picture)
        bool picture_gone = false;  // it went (release_picture): only its size is left
        bool stale = false;  // a picture whose texels changed since its GL texture was filled
        // The GL textures of the frames past the first.
        std::vector<unsigned> frame_gl;
        // The tick the animation's clock started at.
        std::uint64_t animation_start = 0;
        // True once the animation was first drawn.
        bool animation_started = false;
    };

    // Returns a free entry's handle, a new one when none is free.
    TextureHandle new_entry();
    // A capture's gauges of the PCSX2 pack: its cache, and the textures it replaced.
    void note_pcsx2_cache() const;
    // The texel bytes entry `e`'s GL texture is made from: its blocks' levels, else its drawn
    // picture or its image (one level).
    static std::size_t staged_bytes(const Entry& e);
    // Whether entry `e`'s drawn picture waits for a later frame (kDrawnBytesPerFrame); else its
    // bytes are counted to this frame.
    bool picture_waits(const Entry& e);
    // The textures made of their image while their drawn picture waited: made again at their next
    // draw.
    void remake_waiting_pictures();
    // Creates entry `e`'s GL texture and uploads its texels: the one place a texture is made,
    // for gl_texture() at a first use and for prepare() at a level's load.
    void create_gl(Entry& e);
    // Lets go of a level picture's texels or blocks once its GL texture holds them; its size and
    // level count stay.
    static void release_picture(Entry& e);
    // Returns the GL texture a draw of `entry` samples now, making it if needed; `used` marks it
    // used this frame and starts its animation.
    unsigned draw_texture(Entry& entry, bool used);
    // A GL texture of `image` as entry `e`'s would be made (its mip chain and filters).
    unsigned upload_gl(const Entry& e, const Rgba8Image& image);
    // Entry `e`'s GL texture made from its blocks, or 0 when the GPU cannot take them (then it is
    // made of RGBA8). Sets the filters upload_gl would.
    unsigned upload_blocks(const Entry& e);
    // The GL texture's sampler parameters, as upload_gl sets them, for a texture of `levels`.
    void set_filters(const Entry& e, int levels);
    // The conversion of `key` forgotten, when it still names `handle`.
    void forget_conversion(const Key& key, TextureHandle handle);
    // The conversions of uploads drawn as their originals whose pack pictures are kept now.
    void forget_now_kept();
    // A few of the textures waiting for their PCSX2 pictures (kPcsx2RemakesPerFrame) made again.
    void remake_pcsx2_waiting();
    // A field `e` (at `handle`) unused for a while forgotten; its texels rest (kRestingFields).
    void rest_field(Entry& e, TextureHandle handle);
    // The uploads and fields not used for a while, retired.
    void retire_unused();
    // A picture's new texels (set_picture), into the GL texture entry `e` already has.
    void refresh_gl(Entry& e);
    // The GL textures entry `e` holds (its own and its frames'), deleted.
    void delete_gl(Entry& e);
    // For the dump (texture_pack::CycleWatch): `texture` drawn from the upload at `tex0`.
    void watch_cycle(const gs::Tex0& tex0, TextureHandle texture);
    // The draw's turn at `place` this frame: how many other textures were drawn there before it.
    unsigned turn_at(std::uint64_t place, std::uint64_t hash);
    // `hash` seen in `slot`: a cycle found there is logged (`where` says where) and dumped.
    void see_cycle(std::uint64_t slot, std::uint64_t hash, const std::string& where);
    // Sets the bound GL texture's wrap for entry `e`, when it changed.
    void set_wrap(Entry& e, bool repeat_s, bool repeat_t);
    // Converts an uploaded image, applying texture packs only to reusable textures.
    TextureHandle convert_upload(
        const gs::Tex0& tex0,
        const gs::Texa& texa,
        const gs::Alpha* dump_blend,
        const gs::Clamp& clamp
    );
    // One conversion of an upload as convert_upload() works it out, step by step.
    struct Conversion;
    // The crops' extent and the blocks they read past the texture, into `c`.
    void find_crop_reach(Conversion& c) const;
    // What the conversion depends on (Key); `dump_blend` is the draw's blend, for its dump.
    static Key key_of(const Conversion& c, const gs::Alpha* dump_blend);
    // The texture converted already for `key`, a held one dumped now; 0 when there is none.
    TextureHandle converted_already(const Key& key);
    // The texture noted for an interface run (interface_run.h) when one is recording; else 0.
    std::uint64_t note_conversion(const Conversion& c) const;
    // Whether the converted texture may be dumped: not when its place changes every tick.
    bool dump_allowed(Conversion& c);
    // The packs' pictures of the converted texture, put in c's image.
    void replace_from_packs(Conversion& c) const;
    // A picture the game made of two others (masked_pictures.h): the pack's pictures of the two,
    // put together by the mask, in c's image. False when the texture is no such picture.
    bool replace_masked(Conversion& c) const;
    // A PCSX2 pack's picture of the converted texture, put in c's image.
    void replace_pcsx2(Conversion& c) const;
    // Gives `e` a mip chain when the picture it draws is bigger than the game's `width` x
    // `height` texture: the 2D layer draws it at the game's size, so smaller than it is, and
    // without the chain its thin lines break up.
    static void mipmap_bigger_picture(Entry& e, int width, int height);
    // The raster over the crops' extent, with the border blocks' own texels.
    std::vector<std::uint8_t> extended_raster(const Conversion& c) const;
    // The textures the place made earlier whose dumps were taken back (`taken_back`), held again
    // in case one settles; `entry` is the new one.
    void hold_taken_back(const std::vector<std::uint64_t>& taken_back, const Entry& entry);
    // The converted texture added to the pool, with what the conversion found.
    TextureHandle add_conversion(Conversion& c);
    // Returns the texture's `width` x `height` texels in raster order, read out of `stored`.
    std::vector<std::uint8_t> texture_raster(
        const Stored& stored, const gs::Tex0& tex0, int width, int height
    ) const;
    // The CLUT an indexed texture reads: the one loaded from its block, else memory's (into `now`).
    // Null when there is none (drawn transparent).
    const Clut* palette_clut(const gs::Tex0& tex0, Clut& now);
    // Adds a distance field of `source` (whose content hashes to `hash`, sampled as `sample`) and
    // remembers it by both.
    TextureHandle add_field(
        Rgba8Image image,
        std::string name,
        std::uint64_t hash,
        std::uint64_t sample,
        TextureHandle source
    );

    // A picture's texture and the buffer width it was put with (set_picture).
    struct Picture {
        TextureHandle texture = 0;      // Its texture.
        std::uint32_t width_units = 0;  // Its buffer width, in 64-pixel units.
    };

    // The provider of upscaled colours, or null.
    std::unique_ptr<UpscaledTextureColours> m_upscaled_texture_colours;

    std::vector<Entry> m_entries;                           // handle - 1
    float m_anisotropy = 1.0f;                              // set_anisotropy
    std::vector<TextureHandle> m_free;                      // handles free for new_entry
    std::unordered_map<std::uint32_t, Stored> m_uploads;    // by base pointer
    std::unordered_map<std::uint32_t, Picture> m_pictures;  // set_picture's, by block
    std::uint64_t m_sequence = 0;                           // the next upload's Stored::sequence
    std::unordered_map<std::uint32_t, Clut> m_cluts;        // loaded, by CBP (load_clut)
    std::unordered_map<std::uint32_t, TextureHandle> m_placed;    // by base pointer
    std::unordered_map<Key, TextureHandle, KeyHash> m_converted;  // conversions, by key
    TextureHandle m_placeholder = 0;                              // placeholder
    std::uint64_t m_frame = 0;  // frames since the pool was made (end_frame)
    // texture_pack::kept_version() when the conversions were last checked against it.
    std::uint64_t m_pack_version = 0;
    // pcsx2_pack::ready_version() when the conversions were last checked against it.
    std::uint64_t m_pcsx2_version = 0;
    // Where the check of the entries waiting for a PCSX2 picture stands (end_frame).
    std::size_t m_pcsx2_cursor = 0;
    // The check of the entries waiting for a PCSX2 picture is under way.
    bool m_pcsx2_checking = false;
    // The bytes of drawn pictures sent to the GPU this frame (kDrawnBytesPerFrame).
    std::size_t m_drawn_bytes = 0;
    // Entries whose drawn picture waits for a later frame (Entry::picture_later).
    std::size_t m_pictures_waiting = 0;
    // prepare() is making textures: a level's load sends every picture, past the frame's budget.
    bool m_preparing = false;
    // texture_pack::shown_version() when the conversions were last made.
    std::uint64_t m_shown_version = 0;
    std::uint64_t m_tick = 0;  // set_tick
    // Textures drawn at each base pointer this frame, in order, and the cycles found among them:
    // only while textures are dumped (texture_pack::dumping).
    std::unordered_map<std::uint64_t, std::pair<std::uint64_t, unsigned>> m_slot_turns;
    texture_pack::CycleWatch m_cycles;  // the cycles found among them
    texture_pack::LiveWatch m_live;     // uploads the game makes anew each tick: not dumped
    std::unordered_map<std::uint64_t, TextureHandle> m_distance_fields;  // by the source's content
    // The field last given for a handle, with a sample of its texels (distance_field).
    std::unordered_map<TextureHandle, std::pair<std::uint64_t, TextureHandle>> m_field_of_handle;

    // Dropped fields, the oldest first (kRestingFields).
    struct RestingField {
        std::uint64_t hash = 0;  // the source's content, as m_distance_fields keys it
        Rgba8Image image;        // the field's texels
        std::string name;        // the field's name
    };

    std::vector<RestingField> m_resting_fields;  // kRestingFields at most
    std::size_t m_fields_made = 0;               // fields made from texels (fields_made)
};

// A 64-bit hash of the bytes, for the cache keys.
std::uint64_t hash_bytes(const std::uint8_t* data, std::size_t size);

}  // namespace openrac::renderer
