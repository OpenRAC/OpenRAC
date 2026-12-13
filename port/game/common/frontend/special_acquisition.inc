// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// A slice of frontend/world.cpp, included there: the receiving motions of rac1's special items
// (the cutscene in which Ratchet receives one), read from the player's disc with their sounds, and
// the Persuader's swirl, made from its own texture.

// Original receiving motions, read from the player's disc and posed over the current world.
// NOLINTNEXTLINE(readability-function-size): load_special_pickup_clips holds rac1's scenes, classes and region branch; that logic is P3-02's
void load_special_pickup_clips() {
    g->special_pickup_clips.clear();

    // Without the disc's files there is nothing to read the motions from.
    if (!openrac_game_disc_files) {
        return;
    }

    namespace disc = assets::disc;
    namespace anim = assets::rac1;
    const bool pal = g->render.game.ends_with("-pal");
    // rac1's cutscenes run at 25 frames a second on PAL and 30 on NTSC (assumed).
    const float fps = pal ? 25.0f : 30.0f;

    // One receiving motion: the item's moby class, the level and scene of its cutscene, where the
    // item's part starts and how long it lasts (seconds), and the item's scale.
    struct Source {
        int item, level, scene;
        float start, seconds, item_scale;
    };

    // The items' receiving cutscenes; 1428 is the codebot. Their times were picked by hand
    // (assumed).
    const Source sources[] =
        {{1002, 5, 9, 24.0f, 4.8f, 1.0f / 12},
         {1428, 17, 1, 0, 4.12f, 1.0f / 6},
         {407, 11, 6, 13.2f, 1.08f, 1.0f / 12},
         {37, 12, 2, 33.84f, .76f, 1.0f / 12},
         // Begin after the dispenser interaction, with the can already held.
         {645, 10, 0, 2.0f, 7.76f, .25f},
         {1433, 10, 1, 2.0f, 7.8f, 1.0f / 12}};

    // Without the disc image no motion loads; the log says why.
    try {
        const auto image = disc::Disc::open(openrac_game_disc_files, disc::rac1_layout());

        // Each item's motion is read from its own level's files.
        for (const auto& source : sources) {
            // A source that fails is logged and skipped; the others still load.
            try {
                const auto bytes = image.scene_region(source.level, source.scene, pal);

                const auto level = std::find_if(
                    image.levels().begin(), image.levels().end(), [&](const auto& entry) {
                        return unsigned(entry.header.id) == unsigned(source.level);
                    }
                );

                // A scene or level the disc does not have gives no motion.
                if (!bytes || level == image.levels().end()) {
                    continue;
                }

                const auto movie = disc::Scene::load(
                    level->header,
                    assets::ByteView(*bytes),
                    source.scene,
                    pal ? disc::SceneRegion::Pal : disc::SceneRegion::Ntsc
                );
                const auto files = image.level(source.level);

                // The level's core holds the rigs the motion is posed on.
                if (!files.core_data || !files.core_index) {
                    throw std::runtime_error("missing donor rig data");
                }

                const auto core_data = disc::wad_decompress(assets::ByteView(*files.core_data));

                const auto core =
                    disc::parse_level_core(assets::ByteView(*files.core_index), core_data.size());
                scene::SpecialClip clip;

                clip.fps = fps;
                clip.duration = source.seconds;
                // The item's part of the scene, in frames.
                const int begin = int(std::round(source.start * fps));
                const int end = begin + int(std::ceil(source.seconds * fps));
                // Pokitaru keeps the scientist's Persuader (407) in the scene;
                // Ratchet's receiving prop is the separate actor 692.
                const int receiving_prop = source.item == 407 ? 692 : source.item;

                // The hero (class 0) and the item he receives, each a track of the clip.
                for (int klass : {0, receiving_prop}) {
                    const auto mesh =
                        g->levels
                        / std::format("level_{:02d}/mobys/moby_{}.glb", source.level, klass);
                    std::string why;
                    const auto loaded = scene::load_model(mesh, g->render.level, why);

                    // A model that cannot load leaves the clip without an actor, so the source
                    // fails.
                    if (!loaded) {
                        throw std::runtime_error(why);
                    }

                    auto& model = g->render.level.models[*loaded];

                    // Only the Persuader's prop is turned toward the camera.
                    if (source.item == 407 && klass == 692) {
                        // The original handoff shows the back of the disc from
                        // this camera. Turn its textured face toward the viewer
                        // around its own center, preserving the hand attachment.
                        const float cx = (model.min[0] + model.max[0]) * .5f;
                        const float cy = (model.min[1] + model.max[1]) * .5f;
                        std::set<std::uint32_t> vertices;

                        // The prop's vertices, each once, whichever primitive uses it.
                        for (const auto& primitive : model.primitives) {
                            // Every index of the primitive.
                            for (std::uint32_t i = 0; i < primitive.index_count; ++i) {
                                vertices.insert(g->render.level.indices[primitive.first_index + i]);
                            }
                        }

                        // Mirroring each vertex through the centre in x and y turns the face
                        // around.
                        for (const auto index : vertices) {
                            auto& vertex = g->render.level.vertices[index];

                            vertex.position[0] = 2 * cx - vertex.position[0];
                            vertex.position[1] = 2 * cy - vertex.position[1];
                            vertex.normal[0] = -vertex.normal[0];
                            vertex.normal[1] = -vertex.normal[1];
                        }
                    }

                    scene::SpecialActor track;

                    track.model = *loaded;
                    // A first scale, replaced by the native class's below: 7/48 for the hero, the
                    // item's own otherwise.
                    track.scale = klass == 0 ? 7.0f / 48 : source.item_scale;
                    const auto entry = std::find_if(
                        core.moby_classes.begin(), core.moby_classes.end(), [&](const auto& e) {
                            return e.o_class == klass && e.offset_in_asset_wad > 0;
                        }
                    );

                    // The class must be in the level's asset WAD to be posed natively.
                    if (entry == core.moby_classes.end()) {
                        throw std::runtime_error("missing native actor class");
                    }

                    const auto native = anim::parse_moby_class(
                        assets::ByteView(core_data)
                            .tail(std::size_t(entry->offset_in_asset_wad), "native receiving rig")
                    );
                    anim::MobyAnimClass original(native, {});

                    // The motion's joints must match the model's bones, or the pose is wrong.
                    if (original.joint_count != model.bones.size()) {
                        throw std::runtime_error("native rig joint mismatch");
                    }

                    auto rig = std::move(original);

                    track.scale = native.header.scale;
                    // Counts the scene's frames across its chunks, to keep those between `begin`
                    // and `end`.
                    int cursor = 0;

                    // A scene comes in chunks, each with its own actors and sequences.
                    for (const auto& chunk : movie.chunks) {
                        const auto actor = std::find_if(
                            chunk.actors.begin(), chunk.actors.end(), [&](const auto& a) {
                                return a.klass == klass;
                            }
                        );

                        // Each chunk must have this actor, or the motion has gaps.
                        if (actor == chunk.actors.end()) {
                            throw std::runtime_error("missing receiving actor");
                        }

                        const auto data = chunk.sequence(*actor);
                        std::vector<std::uint8_t> sequence(data.data(), data.data() + data.size());

                        // The sequence must reach byte 0x12, which is zeroed below.
                        if (sequence.size() <= 0x12) {
                            throw std::runtime_error("short actor sequence");
                        }

                        // Byte 0x12 of the sequence is zeroed before it is read as a sequence of
                        // its own.
                        sequence[0x12] = 0;
                        rig.sequences.clear();
                        rig.sequences.emplace_back(
                            anim::parse_sequence(assets::ByteView(sequence), 0)
                        );
                        const auto count = rig.sequences[0]->frames.size();
                        // A chunk holds at most 40 frames on PAL and 48 on NTSC, 1.6 seconds
                        // (assumed).
                        const int used = std::min(int(count), pal ? 40 : 48);

                        // Walks the chunk's frames, keeping those inside the item's part.
                        for (int i = 0; i < used; ++i, ++cursor) {
                            // Frames outside the item's part are skipped.
                            if (cursor < begin || cursor >= end) {
                                continue;
                            }

                            // A frame with no position would leave the actor unplaced.
                            if (std::size_t(i) >= actor->positions.size()) {
                                throw std::runtime_error("short actor positions");
                            }

                            scene::SpecialActorFrame frame;

                            // The x, y and z of the actor's place.
                            for (int axis = 0; axis < 3; ++axis) {
                                frame.position[axis] = actor->positions[i][axis];
                            }

                            anim::AnimState state;

                            state.frame_a = state.frame_b = std::uint8_t(i);
                            const auto pose = anim::evaluate(rig, state);

                            // Each joint's pose becomes a 4x4 matrix.
                            for (const auto& joint : pose) {
                                auto matrix = renderer::identity();

                                // The translation column is in 1/1024 of the model's units; the
                                // rest is as given.
                                for (int col = 0; col < 4; ++col) {
                                    // Each row of the column.
                                    for (int row = 0; row < 4; ++row) {
                                        matrix[col * 4 + row] =
                                            joint[col][row]
                                            / (col == 3 && row < 3 ? 1024.0f : 1.0f);
                                    }
                                }

                                frame.pose.push_back(matrix);
                            }

                            track.frames.push_back(std::move(frame));
                        }
                    }

                    // An actor with no frames in the item's part is a broken source.
                    if (track.frames.empty()) {
                        throw std::runtime_error("empty receiving motion");
                    }

                    clip.actors.push_back(std::move(track));
                }

                // The Persuader's prop gets a spinning swirl on both faces, drawn from its own
                // texture made blue.
                if (source.item == 407) {
                    const auto& prop = g->render.level.models[clip.actors[1].model];
                    auto material = g->render.level.materials[prop.primitives.front().material];
                    auto swirl_image = g->render.level.images[material.image];
                    int left = swirl_image.width;
                    int right = 0;
                    int top = swirl_image.height;
                    int bottom = 0;

                    // Finds the green part of the texture and turns the whole texture blue.
                    for (int y = 0; y < swirl_image.height; ++y) {
                        // Each pixel of the row, four bytes, RGBA.
                        for (int x = 0; x < swirl_image.width; ++x) {
                            auto* p =
                                &swirl_image.pixels
                                     [(static_cast<std::size_t>(y) * swirl_image.width + x) * 4];

                            // A clearly green pixel (green above 50 and a quarter above red) widens
                            // the swirl's box.
                            if (p[1] > 50 && p[1] > p[0] * 1.25f) {
                                left = std::min(left, x);
                                right = std::max(right, x);
                                top = std::min(top, y);
                                bottom = std::max(bottom, y);
                            }

                            // Red cut to a quarter, green to 0.65, and blue at least the old green:
                            // the texture turns blue.
                            const auto green = p[1];

                            p[0] = std::uint8_t(p[0] * .25f);
                            p[1] = std::uint8_t(green * .65f);
                            p[2] = std::max(p[2], green);
                        }
                    }

                    // The blue texture is a new image and material, with no emission.
                    material.image = int(g->render.level.images.size());
                    g->render.level.image_paths.push_back("receiving_persuader_blue_swirl");
                    g->render.level.image_animations.resize(g->render.level.images.size() + 1);
                    g->render.level.translucent_images.push_back(false);
                    g->render.level.images.push_back(std::move(swirl_image));
                    material.emission = {0, 0, 0};
                    material.authored_emission = false;
                    const int surface = int(g->render.level.materials.size());

                    g->render.level.materials.push_back(material);
                    const auto& texture = g->render.level.images[material.image];

                    // The swirl's box in texture coordinates: its centre and half-size.
                    const float u = float(left + right + 1) * .5f / float(texture.width);
                    const float v = float(top + bottom + 1) * .5f / float(texture.height);
                    const float ur = float(right - left + 1) * .5f / float(texture.width);
                    const float vr = float(bottom - top + 1) * .5f / float(texture.height);

                    const renderer::Vec3 center{
                        (prop.min[0] + prop.max[0]) * .5f, 0, (prop.min[2] + prop.max[2]) * .5f
                    };
                    // The swirl's radius, 0.42 of the prop's depth, picked by eye (assumed).
                    const float radius = (prop.max[2] - prop.min[2]) * .42f;

                    auto prototype =
                        g->render.level
                            .vertices[g->render.level.indices[prop.primitives.front().first_index]];
                    scene::Model disc;

                    disc.name = "receiving_persuader_swirl";
                    disc.bones = prop.bones;
                    disc.joints = prop.joints;
                    disc.min = prop.min;
                    disc.max = prop.max;
                    scene::Primitive primitive;

                    primitive.material = surface;
                    primitive.first_index = std::uint32_t(g->render.level.indices.size());
                    const auto first = std::uint32_t(g->render.level.vertices.size());

                    // A fan of 33 vertices on each side of the prop: a centre and 32 around.
                    for (int side = 0; side < 2; ++side) {
                        // Vertex 0 is the centre; 1 to 32 go round the circle (6.2831853 is two
                        // pi).
                        for (int i = 0; i <= 32; ++i) {
                            const float angle = i ? float(i - 1) * 6.2831853f / 32 : 0;
                            const float y = i ? std::cos(angle) : 0;
                            const float z = i ? std::sin(angle) : 0;
                            auto vertex = prototype;

                            // 0.005 off the prop's faces, so the swirl draws over them.
                            vertex.position[0] = side ? prop.max[0] + .005f : prop.min[0] - .005f;
                            vertex.position[1] = center[1] + radius * y;
                            vertex.position[2] = center[2] + radius * z;
                            vertex.normal[0] = 1;
                            vertex.normal[1] = vertex.normal[2] = 0;
                            vertex.uv[0] = u + ur * y;
                            vertex.uv[1] = v - vr * z;
                            g->render.level.vertices.push_back(vertex);
                        }
                    }

                    // Each side's fan as 32 triangles, each in both windings so it shows from
                    // either side.
                    for (unsigned side = 0; side < 2; ++side) {
                        // One triangle per step round the circle.
                        for (unsigned i = 0; i < 32; ++i) {
                            const auto start = first + side * 33;
                            const std::uint32_t a = start + 1 + i;
                            const std::uint32_t b = start + 1 + (i + 1) % 32;

                            // The triangle in both windings.
                            for (auto index : {start, a, b, start, b, a}) {
                                g->render.level.indices.push_back(index);
                            }
                        }
                    }

                    // 2 sides, 32 triangles, 2 windings, 3 indices.
                    primitive.index_count = 384;
                    disc.primitives.push_back(primitive);
                    auto swirl = clip.actors[1];

                    swirl.model = std::uint32_t(g->render.level.models.size());
                    g->render.level.models.push_back(std::move(disc));

                    // The swirl turns about the prop's centre, 3 radians a second.
                    for (std::size_t i = 0; i < swirl.frames.size(); ++i) {
                        auto rotation = renderer::identity();
                        const float a = float(i) / fps * 3;

                        rotation[5] = rotation[10] = std::cos(a);
                        rotation[6] = std::sin(a);
                        rotation[9] = -rotation[6];
                        const auto spin = renderer::multiply(
                            renderer::translation(center),
                            renderer::multiply(
                                rotation,
                                renderer::translation({-center[0], -center[1], -center[2]})
                            )
                        );

                        // The spin applies to every joint of the frame.
                        for (auto& joint : swirl.frames[i].pose) {
                            joint = renderer::multiply(joint, spin);
                        }
                    }

                    clip.actors.push_back(std::move(swirl));
                }

                clip.origin = clip.actors.front().frames.front().position;
                const auto& hero = clip.actors.front();

                // The clip's facing comes from the hero's root bone in its first frame, when it has
                // one.
                if (!hero.frames.front().pose.empty()
                    && !g->render.level.models[hero.model].bones.empty()) {
                    const auto root = renderer::multiply(
                        hero.frames.front().pose.front(),
                        g->render.level.models[hero.model].bones.front().bind
                    );
                    clip.yaw = std::atan2(root[1], root[0]);
                    auto orientation = renderer::identity();

                    // Each axis of the root's 3x3, made unit length (0.0001 guards a zero-length
                    // axis).
                    for (std::size_t col = 0; col < 3; ++col) {
                        const float length = std::sqrt(
                            root[col * 4] * root[col * 4] + root[col * 4 + 1] * root[col * 4 + 1]
                            + root[col * 4 + 2] * root[col * 4 + 2]
                        );

                        // Each row of the axis.
                        for (std::size_t row = 0; row < 3; ++row) {
                            orientation[col * 4 + row] =
                                root[col * 4 + row] / std::max(length, .0001f);
                        }
                    }

                    clip.upright =
                        renderer::inverse_affine(orientation).value_or(renderer::identity());
                }

                log::info(
                    "Special receiving motion {}: {} frames, {} actors",
                    source.item,
                    clip.actors.front().frames.size(),
                    clip.actors.size()
                );

                // These three play the acquisition fanfare from the vendor's sounds; the others
                // their scene's audio.
                if (source.item == 1002 || source.item == 407 || source.item == 37) {
                    const auto lumps = image.global_lumps();

                    const auto cue = std::find_if(lumps.begin(), lumps.end(), [](const auto& l) {
                        return l.name == "vendor_audio/036";
                    });

                    // Without the fanfare the source fails.
                    if (cue == lumps.end()) {
                        throw std::runtime_error("missing weapon acquisition fanfare");
                    }

                    const auto cue_bytes = image.read_lump(*cue);
                    const auto vag = assets::parse_vag(assets::ByteView(cue_bytes));
                    const auto pcm = assets::decode_adpcm(vag.body);

                    // Keep the original pitch. Delay Zoomerator's fanfare so its tail
                    // lands on the last frame of the receiving motion.
                    const std::size_t delay =
                        source.item == 1002
                            ? std::size_t(
                                  std::max(
                                      0.0,
                                      double(source.seconds) * vag.header.sample_rate
                                          - double(pcm.size())
                                  )
                              )
                            : 0;
                    std::vector<std::int16_t> timed(delay, 0);

                    timed.insert(timed.end(), pcm.begin(), pcm.end());
                    audio::ui_sounds::set_pickup_audio(source.item, timed, vag.header.sample_rate);
                    log::info(
                        "Weapon receiving fanfare {}: {:.3f} seconds, delay {:.3f}",
                        source.item,
                        double(pcm.size()) / vag.header.sample_rate,
                        double(delay) / vag.header.sample_rate
                    );
                } else {
                    // Only a scene with speech has audio to play.
                    if (const auto voice = image.scene_speech(source.level, source.scene, 0)) {
                        const auto vag = assets::parse_vag(assets::ByteView(*voice));
                        const auto pcm = assets::decode_adpcm(vag.body);

                        // The scene's audio may start before its picture; the lead counts 50 or 60
                        // a second (assumed).
                        const float lead =
                            float(std::max(0, -movie.audio_start())) / (pal ? 50.0f : 60.0f);
                        const auto skip = std::min(
                            pcm.size(),
                            std::size_t((lead + source.start) * float(vag.header.sample_rate))
                        );
                        audio::ui_sounds::set_pickup_audio(
                            source.item, std::span(pcm).subspan(skip), vag.header.sample_rate
                        );
                        log::info(
                            "Receiving scene audio {}: {:.3f} seconds, native lead {:.3f}",
                            source.item,
                            double(pcm.size() - skip) / vag.header.sample_rate,
                            lead
                        );
                    }
                }

                g->special_pickup_clips[source.item] = std::move(clip);
            } catch (const std::exception& error) {
                log::warn("Special receiving motion {}: {}", source.item, error.what());
            }
        }
    } catch (const std::exception& error) {
        log::warn("Special receiving motions: {}", error.what());
    }
}
