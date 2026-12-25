// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors

/**
 * The PS2 picture of a port tick: the display lists the port walked (OPENRAC_LIST_STREAM) run
 * through VIF1, VU1, the GIF and the software GS of this folder, tick by tick from the first one.
 * For the renderer tests only (docs/port/RENDER_ORACLE.md): the port itself emulates nothing.
 *
 * The lists hold only what the game still sends to the GS in the port (liquids, effect strips,
 * sprites, the 2D layer). The world the port draws from game data (terrain, ties, shrubs, mobys,
 * sky, particles) is not in them.
 */

#pragma once

#include <cstddef>
#include <cstdio>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "ps2/graphics.h"

namespace oracle {

using ps2::s32;
using ps2::u32;
using ps2::u64;
using ps2::u8;

/** One tick of a list stream. */
struct Record {
    /** The port's frame index (g->index). */
    u32 tick = 0;

    /** The level loaded then, -1 for the boot program, -2 none. */
    s32 level = 0;

    /** The VIF data of the tick's display list. */
    std::vector<u8> vif;

    /**
     * An image the game uploaded outside its lists ("ORLI", sceGsExecLoadImage), not a tick:
     * `vif` is a DIRECT transfer of it, `tick` the last tick before it.
     */
    bool upload = false;
    /**
     * A call of a game routine the port draws natively ("ORLQ"), not a tick: `vif` holds the
     * call (oracle/calls.h), which belongs to the next tick's list.
     */
    bool call = false;
    /** The game memory's changed pages ("ORLM"), for the calls that follow. */
    bool memory = false;
    /** Where the calls before the next tick go in its list ("ORLP": a u32 offset a call). */
    bool places = false;
};

/** Reads the file OPENRAC_LIST_STREAM wrote: "ORLSTRM1", then records "ORLT", "ORLI", "ORLQ", "ORLM". */
class StreamReader {
public:
    /** Opens a stream; `ok()` says whether it is one. */
    explicit StreamReader(const std::string& path);
    ~StreamReader();
    StreamReader(const StreamReader&) = delete;
    StreamReader& operator=(const StreamReader&) = delete;

    /** True when the file opened and starts with the stream's magic. */
    bool ok() const { return file_ != nullptr; }

    /** Reads the next record; false at the end or at a broken record. */
    bool next(Record& out);

private:
    std::FILE* file_ = nullptr;
};

/** A primitive the GS drew: its state line and its box in the target, in pixels. */
struct Primitive {
    std::string state;
    int x0 = 0, y0 = 0, x1 = 0, y1 = 0;

    /** Its vertices, "RGBA S T Q F zZ" each (Gs::vertices). */
    std::string vertices;
};

/** What one tick drew. */
struct Tick {
    u32 tick = 0;
    s32 level = 0;
    std::size_t bytes = 0;
    u64 primitives = 0;
    double ms = 0;

    /** Pixel area of the primitives' boxes by target ("frame P/W psm F"). */
    std::map<std::string, u64> area;

    /** Scissor (x1, y1) of the primitives covering most area on each target. */
    std::map<std::string, std::pair<int, int>> scissor;

    /** The primitives, when asked for. */
    std::vector<Primitive> drawn;

    /**
     * Microprogram starts at addresses no MPG of the stream wrote: the list ran a program the
     * stream does not hold (loaded before the stream began, or outside the list), so what VU1
     * drew then is not the game's.
     */
    u64 unloaded_starts = 0;

    /**
     * VIF codes that are no command: the list holds something else there (a buffer the game had
     * already reused when the port walked it), so what the model drew then is not the game's.
     */
    u64 unknown_codes = 0;

    /** GIF writes to addresses that hold no GS register: the same, one step further. */
    u64 bad_registers = 0;

    /** The target most of the tick drew to, "" when nothing was drawn. */
    std::string main_target() const;
};

/** VIF data to draw inside a tick's list, at a byte offset into its VIF data. */
struct Insert {
    std::size_t at = 0;
    std::vector<u8> vif;
};

/** The PS2 model fed tick by tick. */
class Oracle {
public:
    /** @param threads GS drawing threads (0: on the caller's thread). */
    explicit Oracle(unsigned threads = 0);

    /**
     * Runs one tick's list. Ticks must come in order, from the first one of the run: VU1
     * programs, textures and colour tables sent on earlier ticks stay in the model.
     *
     * @param keep_primitives Keep each primitive's state and box in the result.
     * @param inserts The game routines' output the port drew natively (Calls), which the game
     *     put inside the list: each drawn where its offset in the list's VIF data is (a tag's
     *     start), or after the list, from a command and a GIF tag, when that is past its end.
     */
    Tick feed(const Record& record, bool keep_primitives, const std::vector<Insert>& inserts = {});

    /** Writes an upload record's image into the GS memory (no tick, nothing cleared). */
    void upload(const Record& record);

    /**
     * The picture in a target, as a tick left it: `target` as Tick::area names it, cut to
     * `width` x `height` pixels from the buffer's corner. Empty when the name is not a target.
     */
    ps2::Image picture(const std::string& target, int width, int height);

    /** Every primitive state seen so far (the line without its box), with how often. */
    const std::map<std::string, u64>& states() const { return states_; }

    /**
     * Whether each tick starts from black frame and Z buffers (the ones earlier ticks drew to), as
     * the port's world under the list does. On by default: without it, what earlier ticks drew
     * stays where the port's world would have covered it.
     */
    void set_clear_each_tick(bool clear) { clear_ = clear; }

    /**
     * Whether whole-frame untextured fills that replace the frame (the game's clear) are left
     * undrawn, as the port's renderer clears the frame itself and leaves them out
     * (port/polaris/features/direct/direct.cpp). On by default.
     */
    void set_fills_as_clear(bool on) { fills_as_clear_ = on; }

    /**
     * Draws only the primitives whose state line holds `text` (empty: all), to see one layer
     * alone. The others still set registers; they are not drawn.
     */
    void set_only(std::string text) { only_ = std::move(text); }

    /** Fills left out so far (set_fills_as_clear). */
    u64 fills_left_out() const { return fills_left_out_; }

    /** The `gstodo` bits met so far: GS features the model does not draw yet. */
    u32 todo() const { return graphics_->gs.todo; }

private:
    std::unique_ptr<ps2::Graphics> graphics_;
    std::map<std::string, u64> states_;
    Tick* current_ = nullptr;
    bool keep_ = false;
    bool clear_ = true;
    bool fills_as_clear_ = true;
    std::string only_;
    u64 fills_left_out_ = 0;

    /** A frame or Z buffer drawn to, and the largest scissor it was drawn with. */
    struct Buffer {
        u32 bp = 0, bw = 0, psm = 0;
        u32 width = 0, height = 0;
    };

    std::map<std::string, Buffer> buffers_;

    void note_buffers(const std::string& state);
    void clear_buffers();
};

/** Writes an image as binary PPM (RGB). False when the file cannot be written. */
bool write_ppm(const std::string& path, const ps2::Image& image);

}  // namespace oracle
