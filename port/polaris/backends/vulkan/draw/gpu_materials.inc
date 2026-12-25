// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
// Included inside vk_draw.cpp: the native material path leaves the shader sources unchanged.

namespace {

using namespace shader_transforms;
}  // namespace

bool material_enabled() {
    static const bool& off = stats::probe(
        "OPENRAC_GPU_MATERIALS_OFF",
        "Reference: individual mesh material uniforms and textures (requires shader reload)"
    );
    return g->bindless_supported && !off;
}

// Makes the material pages' set layout once: the bindless textures and the records' buffer.
// False when it cannot be made.
bool material_layout() {
    if (g->material_layout) {
        return true;
    }
    const VkDescriptorSetLayoutBinding bindings[] =
        {{0,
          VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
          g->material_texture_capacity,
          VK_SHADER_STAGE_FRAGMENT_BIT,
          nullptr},
         {1,
          VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
          1,
          VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
          nullptr}};
    const VkDescriptorBindingFlags flags[] = {
        VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT | VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT, 0
    };
    VkDescriptorSetLayoutBindingFlagsCreateInfo options{
        VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO
    };
    options.bindingCount = 2;
    options.pBindingFlags = flags;
    VkDescriptorSetLayoutCreateInfo info{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    info.pNext = &options;
    info.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT;
    info.bindingCount = 2;
    info.pBindings = bindings;
    return check(
        vkCreateDescriptorSetLayout(g->device, &info, nullptr, &g->material_layout),
        "bindless material layout"
    );
}

bool material_takes(const std::string& vertex, std::string_view name) {
    if (!material_enabled() || vertex.find("in mat4 model;") == std::string::npos) {
        return false;
    }
    const bool field = std::any_of(
        std::begin(kMaterialFields), std::end(kMaterialFields), [&](const MaterialField& f) {
            return name == f.name;
        }
    );
    return field && material_per_draw(material_specialised(vertex), name);
}

// Compiles mesh shaders with per-draw material fields and bindless texture selection.
bool material_program(Program& p, const std::string& vertex, const std::string& fragment) {
    p.gpu_materials = false;
    if (p.compiled.fallback != GraphicsFallback::None || !material_enabled()
        || vertex.find("in mat4 model;") == std::string::npos) {
        return true;
    }
    const auto& original = p.compiled;
    if (std::none_of(original.uniforms.begin(), original.uniforms.end(), [](const auto& u) {
            return u.name == "material_colour" || u.name == "shadow_view";
        })) {
        return true;
    }
    if (!material_layout()) {
        return false;
    }

    std::string vs;
    std::string fs;

    // A vertex source with no main has no material version.
    if (!shader_transforms::material_sources(original, vertex, fragment, vs, fs, p.log)) {
        return false;
    }
    CompiledProgram compiled;
    if (!compile_program(vs, fs, compiled, p.log)) {
        return false;
    }
    if (compiled.fallback == GraphicsFallback::Fullscreen) {
        p.compiled = std::move(compiled);
        return true;
    }
    std::erase_if(compiled.uniforms, [](const auto& u) { return u.name == "openrac_textures"; });
    std::erase_if(compiled.storage, [](const auto& b) { return b.name == "OpenracMaterials"; });
    std::erase_if(compiled.blocks, [](const auto& b) { return b.name == "OpenracDrawBase"; });
    p.material_start = (static_cast<unsigned>(std::max(compiled.default_size, 0)) + 15u) & ~15u;
    for (auto u : original.uniforms) {
        // Preserve sampler locations while moving their bindings into the material array.
        if (u.sampler && material_sampler(u.name)) {
            u.binding = kMaterialSamplerBinding;
            compiled.uniforms.push_back(std::move(u));
            continue;
        }
        for (const auto& field : kMaterialFields) {
            if (material_per_draw(material_specialised(vertex), field.name)
                && u.name == field.name) {
                u.offset = static_cast<int>(p.material_start + field.offset);
                compiled.uniforms.push_back(std::move(u));
                break;
            }
        }
    }
    p.compiled = std::move(compiled);
    p.gpu_materials = true;
    return true;
}

void material_reset(Frame& f) {
    const bool keep =
        renderer::render_opt::enabled(renderer::render_opt::Opt::VkMaterialTexturesKept);

    f.material_pages_used = 0;
    for (auto& page : f.material_pages) {
        page.draws = 0;
        page.has_last = false;
        page.materials.clear();

        // The slots and their descriptors stay for the slot's next frame, the fence having
        // signalled; a page that fills up forgets the ones its frame does not use.
        if (!keep) {
            page.textures.clear();
        }
        std::fill(page.textures_used.begin(), page.textures_used.end(), false);
        page.textures_used_count = 0;
    }
}

// Returns the key of a texture slot: its image's serial, its view and its sampler. The serial is
// never given to another image, so a kept slot of a destroyed image, whose view handle may be
// handed out again, never matches; the binding is partially bound, so its stale descriptor is
// never read.
std::array<std::uint64_t, 3> material_texture_key(const Sampled& sample) {
    return {
        sample.image ? sample.image->serial : 0,
        reinterpret_cast<std::uint64_t>(sample.view),
        reinterpret_cast<std::uint64_t>(sample.sampler)
    };
}

namespace {

// Checks page capacity without counting a repeated sampler/image pair more than once.
bool material_page_fits(
    const MaterialPage& page, std::span<const Sampled> textures, unsigned draws, bool fast_path
) {
    if (draws > kMaterialDraws - page.draws) {
        return false;
    }
    // With room for every role, duplicates and already interned textures cannot affect the result.
    if (fast_path && page.textures.size() + textures.size() <= g->material_texture_capacity) {
        return true;
    }
    unsigned additional = 0;

    // Several material roles can use the same image and sampler.
    for (std::size_t n = 0; n < textures.size(); ++n) {
        const auto& sample = textures[n];

        // Missing roles consume no texture descriptor, and existing entries already fit.
        if (!sample.image || page.textures.contains(material_texture_key(sample))) {
            continue;
        }

        const auto key = material_texture_key(sample);
        // Called immediately on the graphics owner to detect earlier roles with identical sampling.
        const bool repeated =
            std::any_of(textures.begin(), textures.begin() + n, [&](const auto& earlier) {
                return earlier.image && material_texture_key(earlier) == key;
            });
        additional += repeated ? 0u : 1u;
    }

    return page.textures.size() + additional <= g->material_texture_capacity;
}

// Whether `page` has room for the draw. A page full of slots kept from earlier frames forgets
// those this frame does not use, rather than the frame taking another page: no draw of this
// frame reads them, and the binding may be written after it is bound.
bool material_page_room(
    MaterialPage& page, std::span<const Sampled> textures, unsigned draws, bool fast_path
) {
    // The usual case: nothing to forget.
    if (material_page_fits(page, textures, draws, fast_path)) {
        return true;
    }

    // Forgetting frees no draw records, and frees no slot when this frame uses them all.
    if (draws > kMaterialDraws - page.draws || page.textures.size() == page.textures_used_count) {
        return false;
    }

    page.textures.forget_if([&](unsigned index) {
        return index >= page.textures_used.size() || !page.textures_used[index];
    });

    return material_page_fits(page, textures, draws, fast_path);
}

}  // namespace

// Returns a fence-owned page with room for the draw and its distinct material textures.
MaterialPage& material_page(std::span<const Sampled> textures, unsigned draws, bool fast_path) {
    auto& f = frame();
    if (!f.material_pages_used
        || !material_page_room(
            f.material_pages[f.material_pages_used - 1], textures, draws, fast_path
        )) {
        if (f.material_pages_used == f.material_pages.size()) {
            auto& page = f.material_pages.emplace_back();
            page.data = gpu_buffer(
                VkDeviceSize(kMaterialDraws) * (4 + kMaterialBytes),
                VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                true
            );
            const VkDescriptorPoolSize sizes[] =
                {{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, g->material_texture_capacity},
                 {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1}};
            VkDescriptorPoolCreateInfo pool{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
            pool.flags = VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT;
            pool.maxSets = 1;
            pool.poolSizeCount = 2;
            pool.pPoolSizes = sizes;
            if (!check(
                    vkCreateDescriptorPool(g->device, &pool, nullptr, &page.pool), "material pool"
                )) {
                throw std::runtime_error("cannot allocate material pool");
            }
            VkDescriptorSetAllocateInfo alloc{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
            alloc.descriptorPool = page.pool;
            alloc.descriptorSetCount = 1;
            alloc.pSetLayouts = &g->material_layout;
            if (!check(
                    vkAllocateDescriptorSets(g->device, &alloc, &page.set), "material descriptors"
                )) {
                throw std::runtime_error("cannot allocate material descriptors");
            }
            ++g->submission.descriptor_sets_allocated;
            const VkDescriptorBufferInfo buffer{page.data.buffer, 0, page.data.size};
            VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
            write.dstSet = page.set;
            write.dstBinding = 1;
            write.descriptorCount = 1;
            write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            write.pBufferInfo = &buffer;
            vkUpdateDescriptorSets(g->device, 1, &write, 0, nullptr);
            ++g->submission.descriptor_writes;
        }
        ++f.material_pages_used;
        // A page from an earlier frame may be full of its kept slots, none of which this frame
        // uses yet: it forgets them, and then has room as a new page has.
        [[maybe_unused]] const bool room = material_page_room(
            f.material_pages[f.material_pages_used - 1], textures, draws, fast_path
        );
        assert(room);
    }
    auto& page = f.material_pages[f.material_pages_used - 1];
    // A mid-frame option change cannot mix hashes in a page that already has records.
    if (!page.draws) {
        page.materials.set_packed_hash(fast_path);
    }
    return page;
}

// Returns the slot of `sample` in `page`, writing its descriptor the first time it is seen.
unsigned material_texture(MaterialPage& page, const Sampled& sample) {
    validate_material_sampler(sample);
    const auto key = material_texture_key(sample);
    const auto [index, added] = page.textures.intern(key);
    if (added) {
        const VkDescriptorImageInfo image{
            sample.sampler, sample.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL
        };
        VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        write.dstSet = page.set;
        write.dstBinding = 0;
        write.dstArrayElement = index;
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        write.pImageInfo = &image;
        vkUpdateDescriptorSets(g->device, 1, &write, 0, nullptr);
        ++g->submission.descriptor_writes;
        ++g->material_textures;
    }

    // The marks grow with the slots given out.
    if (index >= page.textures_used.size()) {
        page.textures_used.resize(index + 1, false);
    }

    // A slot this frame uses is not forgotten when the page fills up (material_page_room).
    if (!page.textures_used[index]) {
        page.textures_used[index] = true;
        ++page.textures_used_count;
    }

    return index;
}

// What a draw binds for its material: the page's set and its record's draw index.
struct MaterialBinding {
    VkDescriptorSet set = VK_NULL_HANDLE;  // The page's set; null without one.
    unsigned draw = 0;                     // The draw's index in the page.
};

// The textures of a draw's material, by role; a role the program does not sample has no image.
using MaterialTextures = std::array<Sampled, kMaterialSamplers.size()>;

// Resolves what each material role of `p` samples in a draw into `target`, and declares it.
void material_textures(
    const Program& p,
    const Target& target,
    bool reuse_sampled_images,
    DrawSubmissionProfile* profile,
    MaterialTextures& textures
) {
    for (const auto& material : p.material_samplers) {
        auto sample = sampled(p, material.uniform, false, reuse_sampled_images, profile);
        if (sample.image == target.colour || sample.image == target.depth) {
            sample.image = g->dummy_image.get();
            sample.view = sample_view(*sample.image, 0, 0);
            sample.range = sampled_range(*sample.image, 0, 0);
        }
        textures[material.slot] = sample;
    }
    // Declare the effective sampled images before publishing native descriptors.
    GraphImmediateWork::prepare_material_reads(textures);
}

// Retains an immutable record of the material `p` holds now and its `textures`, for `draws` draws.
MaterialBinding material_binding(
    const Program& p,
    const MaterialTextures& textures,
    unsigned draws,
    DrawSubmissionProfile* profile
) {
    const auto record_start = profile ? Clock::now() : Clock::time_point{};
    const bool fast_path =
        renderer::render_opt::enabled(renderer::render_opt::Opt::VkMaterialRecordFastPath);
    auto& page = material_page(textures, draws, fast_path);
    std::array<std::uint32_t, kMaterialWords> record;
    std::memcpy(record.data(), p.uniforms.data() + p.material_start, kMaterialBytes);
    std::array<std::array<std::uint64_t, 3>, kMaterialSamplers.size()> keys{};

    // A role with no image keeps the zero key.
    for (std::size_t n = 0; n < textures.size(); ++n) {
        if (textures[n].image) {
            keys[n] = material_texture_key(textures[n]);
        }
    }

    // The same textures have the same slots in this page as in its last draw.
    const bool same_textures = fast_path && page.has_last && keys == page.last_textures;

    if (same_textures) {
        for (const unsigned word : kMaterialTextureWords) {
            record[word] = page.last_record[word];
        }
    }

    unsigned index = page.last_index;
    bool added = false;

    // A draw with the last draw's whole record takes its index; any other is looked up.
    if (!same_textures || record != page.last_record) {
        // Depth/shadow programs can omit emission and upscaled colour sampling.
        for (std::size_t n = 0; n < textures.size(); ++n) {
            record[kMaterialTextureWords[n]] =
                textures[n].image ? material_texture(page, textures[n]) : 0;
        }

        std::tie(index, added) = page.materials.intern(record);
        page.last_textures = keys;
        page.last_record = record;
        page.last_index = index;
        page.has_last = true;
    }

    // A record new to the page is written into it.
    if (added) {
        std::memcpy(
            page.data.mapped + std::size_t{kMaterialDraws} * 4
                + static_cast<std::size_t>(index) * kMaterialBytes,
            record.data(),
            kMaterialBytes
        );
        ++g->material_records;
    }
    // Each indirect command advances gl_DrawID, even when all ranges share one material.
    const unsigned draw = page.draws;

    // Each draw's slot holds the record's index.
    for (unsigned i = 0; i < draws; ++i) {
        std::memcpy(page.data.mapped + static_cast<std::size_t>(draw + i) * 4, &index, 4);
    }
    page.draws += draws;
    g->material_draws += draws;
    if (profile) {
        ++profile->material_bindings;
        profile->material_record_reuses += !added;
        profile->material_records += Clock::now() - record_start;
    }
    return {page.set, draw};
}

void material_release() {
    for (auto& f : g->frames) {
        for (auto& page : f.material_pages) {
            if (page.pool) {
                vkDestroyDescriptorPool(g->device, page.pool, nullptr);
            }
            if (page.data.buffer) {
                vmaDestroyBuffer(g->allocator, page.data.buffer, page.data.allocation);
            }
        }
    }
    if (g->material_layout) {
        vkDestroyDescriptorSetLayout(g->device, g->material_layout, nullptr);
    }
}
