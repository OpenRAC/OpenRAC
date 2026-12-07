// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors

/**
 * openrac-gsref: the PS2 picture of the ticks of a port run (docs/port/RENDER_ORACLE.md).
 *
 *     openrac-gsref STREAM OUT [--at T,T,...] [--every N] [--from T] [--until T] [--threads N]
 *                  [--clear 0|1] [--fills 0|1] [--only TEXT] [--elf PROGRAM]
 *
 * STREAM is the file OPENRAC_LIST_STREAM wrote. Every tick is run, from the first; for the ticks
 * asked for (--at, or every N from --from) it writes OUT/gs_<tick>.ppm (the main target, cut to its
 * scissor) and OUT/prims_<tick>.tsv (each primitive's box, state and vertices). OUT/ticks.jsonl has a line
 * for each of those ticks, OUT/broken.tsv every tick whose list was not all the game's, and
 * OUT/states.tsv every GS state of the run with its count. Each tick
 * starts from black buffers, as the port's world under the list does (--clear 0 keeps what earlier
 * ticks drew). Whole-frame fills (the game's clear) are left out, as the port's renderer leaves
 * them out and clears itself (--fills 1 draws them). --only TEXT draws only the primitives whose
 * state line holds TEXT (one layer, by its texture or blend), the rest still set registers.
 * --elf PROGRAM (the game's retail program): the calls of routines the port draws natively
 * (rac1's effect quads, "ORLQ") run from it, and what they wrote is drawn after the next list.
 *
 * Test-only: it reads a stream made from your own disc's game, on your machine. The port itself
 * emulates nothing.
 */

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "oracle/calls.h"
#include "oracle/oracle.h"

namespace {

void usage() {
    std::fprintf(
        stderr,
        "usage: openrac-gsref STREAM OUT [--at T,T,...] [--every N] [--from T] [--until T] "
        "[--threads N] [--clear 0|1] [--fills 0|1] [--only TEXT] [--elf PROGRAM]\n"
    );
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 3) {
        usage();
        return 2;
    }
    const std::string stream_path = argv[1], out = argv[2];
    std::set<unsigned long> at;
    unsigned long every = 0, from = 0, until = ~0ul;
    unsigned threads = 0;
    bool clear = true, fills = false;
    std::string only, elf;
    for (int i = 3; i + 1 < argc; i += 2) {
        const std::string flag = argv[i];
        char* value = argv[i + 1];
        if (flag == "--at") {
            for (char* s = value; *s != '\0';) {
                at.insert(std::strtoul(s, &s, 10));
                if (*s == ',') {
                    s++;
                }
            }
        } else if (flag == "--every") {
            every = std::strtoul(value, nullptr, 10);
        } else if (flag == "--from") {
            from = std::strtoul(value, nullptr, 10);
        } else if (flag == "--until") {
            until = std::strtoul(value, nullptr, 10);
        } else if (flag == "--threads") {
            threads = static_cast<unsigned>(std::strtoul(value, nullptr, 10));
        } else if (flag == "--clear") {
            clear = std::strtoul(value, nullptr, 10) != 0;
        } else if (flag == "--only") {
            only = value;
        } else if (flag == "--elf") {
            elf = value;
        } else if (flag == "--fills") {
            fills = std::strtoul(value, nullptr, 10) != 0;
        } else {
            usage();
            return 2;
        }
    }
    if (!at.empty()) {
        until = std::min(until, *at.rbegin());
    }

    oracle::StreamReader reader(stream_path);
    if (!reader.ok()) {
        std::fprintf(
            stderr, "%s is not a list stream (OPENRAC_LIST_STREAM)\n", stream_path.c_str()
        );
        return 1;
    }
    std::FILE* ticks = std::fopen((out + "/ticks.jsonl").c_str(), "w");
    if (ticks == nullptr) {
        std::fprintf(stderr, "cannot write in %s\n", out.c_str());
        return 1;
    }

    // broken.tsv: tick, unknown VIF codes, writes to no GS register, unloaded program starts.
    std::FILE* broken = std::fopen((out + "/broken.tsv").c_str(), "w");
    if (broken == nullptr) {
        std::fclose(ticks);
    std::fclose(broken);
        std::fprintf(stderr, "cannot write in %s\n", out.c_str());
        return 1;
    }
    unsigned long broken_ticks = 0;

    oracle::Oracle model(threads);
    model.set_clear_each_tick(clear);
    model.set_fills_as_clear(!fills);
    model.set_only(only);
    std::unique_ptr<oracle::Calls> calls;
    if (!elf.empty()) {
        calls = std::make_unique<oracle::Calls>(elf);
        if (!calls->ok()) {
            std::fprintf(stderr, "%s is not an ELF program\n", elf.c_str());
            return 1;
        }
    }
    // Each call's output by its number, till the list that holds it comes ("ORLP"), and the
    // outputs that list holds, where they go in it.
    std::map<ps2::u32, std::vector<ps2::u8>> called;
    ps2::u32 calls_seen = 0;
    std::vector<oracle::Insert> inserts;
    oracle::Record record;
    unsigned long fed = 0, pictures = 0, uploads = 0, ran = 0, failed = 0, skipped = 0;
    double ms = 0;
    while (reader.next(record) && record.tick <= until) {
        if (record.upload) {
            model.upload(record);
            uploads++;
            continue;
        }
        if (record.memory) {
            if (calls) {
                calls->memory(record.vif);
            }
            continue;
        }
        if (record.places) {
            // Pairs: the call's number, its offset in the next list (0xFFFFFFFF: after it).
            auto word = [&](std::size_t i) {
                const ps2::u8* p = &record.vif[i];
                return ps2::u32{p[0]} | ps2::u32{p[1]} << 8 | ps2::u32{p[2]} << 16
                       | ps2::u32{p[3]} << 24;
            };
            for (std::size_t i = 0; i + 8 <= record.vif.size(); i += 8) {
                const auto it = called.find(word(i));
                if (it == called.end()) {
                    continue;
                }
                const ps2::u32 offset = word(i + 4);
                inserts.push_back(
                    {offset == 0xFFFFFFFFu ? SIZE_MAX : offset, std::move(it->second)}
                );
                called.erase(it);
            }
            continue;
        }
        if (record.call) {
            std::vector<ps2::u8>& output = called[calls_seen++];
            if (!calls) {
                skipped++;
            } else if (calls->run(record.vif, output)) {
                ran++;
            } else {
                failed++;
            }
            continue;
        }
        std::stable_sort(inserts.begin(), inserts.end(), [](const auto& a, const auto& b) {
            return a.at < b.at;
        });
        const bool wanted =
            at.count(record.tick) != 0
            || (every != 0 && record.tick >= from && (record.tick - from) % every == 0);
        const oracle::Tick tick = model.feed(record, wanted, inserts);
        inserts.clear();
        fed++;
        ms += tick.ms;
        // Every tick whose list was not all the game's, picture or not.
        if (tick.unknown_codes + tick.bad_registers + tick.unloaded_starts != 0) {
            broken_ticks++;
            std::fprintf(
                broken,
                "%u\t%llu\t%llu\t%llu\n",
                record.tick,
                static_cast<unsigned long long>(tick.unknown_codes),
                static_cast<unsigned long long>(tick.bad_registers),
                static_cast<unsigned long long>(tick.unloaded_starts)
            );
        }
        if (!wanted) {
            continue;
        }
        const std::string target = tick.main_target();
        int width = 0, height = 0;
        if (auto it = tick.scissor.find(target); it != tick.scissor.end()) {
            width = it->second.first;
            height = it->second.second;
        }
        // No picture for a target that is no buffer (FBW 0): the tick drew nothing to show.
        std::string picture;
        const ps2::Image image = !target.empty() && width > 0 && height > 0
                                     ? model.picture(target, width, height)
                                     : ps2::Image{};
        if (!image.pixels.empty()) {
            picture = "gs_" + std::to_string(record.tick) + ".ppm";
            oracle::write_ppm(out + "/" + picture, image);
            pictures++;
        }
        if (std::FILE* prims =
                std::fopen((out + "/prims_" + std::to_string(record.tick) + ".tsv").c_str(), "w")) {
            for (const oracle::Primitive& p : tick.drawn) {
                std::fprintf(
                    prims,
                    "%d\t%d\t%d\t%d\t%s\t%s\n",
                    p.x0,
                    p.y0,
                    p.x1,
                    p.y1,
                    p.state.c_str(),
                    p.vertices.c_str()
                );
            }
            std::fclose(prims);
        }
        std::fprintf(
            ticks,
            "{\"tick\": %u, \"level\": %d, \"bytes\": %zu, \"primitives\": %llu, \"ms\": %.2f, "
            "\"target\": \"%s\", \"width\": %d, \"height\": %d, \"picture\": \"%s\", "
            "\"unloaded_starts\": %llu, \"unknown_codes\": %llu, \"bad_registers\": %llu}\n",
            record.tick,
            record.level,
            tick.bytes,
            static_cast<unsigned long long>(tick.primitives),
            tick.ms,
            target.c_str(),
            width,
            height,
            picture.c_str(),
            static_cast<unsigned long long>(tick.unloaded_starts),
            static_cast<unsigned long long>(tick.unknown_codes),
            static_cast<unsigned long long>(tick.bad_registers)
        );
    }
    std::fclose(ticks);

    if (std::FILE* states = std::fopen((out + "/states.tsv").c_str(), "w")) {
        for (const auto& [state, count] : model.states()) {
            std::fprintf(
                states, "%llu\t%s\n", static_cast<unsigned long long>(count), state.c_str()
            );
        }
        std::fclose(states);
    }
    std::printf(
        "%lu ticks (%lu with a broken list), %lu uploads, %.2f ms a tick, %lu pictures, %zu GS "
        "states, %llu fills left out, todo %#x, %lu game calls run (%lu failed, %lu without "
        "--elf)\n",
        fed,
        broken_ticks,
        uploads,
        fed != 0 ? ms / static_cast<double>(fed) : 0.0,
        pictures,
        model.states().size(),
        static_cast<unsigned long long>(model.fills_left_out()),
        model.todo(),
        ran,
        failed,
        skipped
    );
    return 0;
}
