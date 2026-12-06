// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
/**
 * Game routines the port draws natively (rac1's effect quads), run from the retail program for
 * the renderer tests (docs/port/RENDER_ORACLE.md). The port records each call ("ORLQ": the
 * routine, its arguments and the game memory it reads); this runs the routine on the EE and VU0
 * with that memory and hands back what it wrote to the display list, as VIF data.
 */
#pragma once
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "ps2/types.h"

namespace oracle {

class Calls {
public:
    /** Loads the program (an ELF file); `ok()` says whether it could. */
    explicit Calls(const std::string& elf_path);
    ~Calls();
    Calls(const Calls&) = delete;
    Calls& operator=(const Calls&) = delete;

    bool ok() const { return ok_; }

    /**
     * Runs one recorded call (an "ORLQ" record's data) and appends the VIF data of what it wrote
     * to the list (each DMA tag's VIF codes and its quadwords) to `vif`.
     *
     * @return False when the record is broken or the routine did not return.
     */
    bool run(const std::vector<ps2::u8>& record, std::vector<ps2::u8>& vif);

    /** Applies an "ORLM" record: the game memory's pages that changed. */
    void memory(const std::vector<ps2::u8>& pages);

private:
    /** Runs one routine and appends the VIF data of what it wrote to the list. */
    bool call(
        ps2::u32 entry,
        ps2::u32 a0,
        ps2::u32 a1,
        ps2::u32 a2,
        ps2::u32 gp,
        ps2::u32 list_pointer,
        std::vector<ps2::u8>& vif
    );

    /** Appends the VIF data of the DMA chain from `begin` to `end`. */
    void walk(ps2::u32 begin, ps2::u32 end, std::vector<ps2::u8>& vif);

    struct Machine;
    std::unique_ptr<Machine> m_;
    bool ok_ = false;

    /** Routines that once left memory: their code is not what the game runs, so not run again. */
    std::set<ps2::u32> lost_;
};

}  // namespace oracle
