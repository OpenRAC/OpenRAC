// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
#include "oracle/calls.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <utility>

#include "ps2/ee.h"
#include "ps2/memory.h"
#include "ps2/vu.h"

namespace oracle {

using ps2::u32;
using ps2::u8;

namespace {

u32 word_at(const u8* p) {
    return u32{p[0]} | u32{p[1]} << 8 | u32{p[2]} << 16 | u32{p[3]} << 24;
}

// Where the routine's list goes when the game's pointer holds none, and the routine's stack.
// Both may hold game memory the port sent: they are put back after each call.
constexpr u32 kListBuffer = 0x01E00000;
constexpr u32 kListBytes = 0x100000;
constexpr u32 kStack = 0x01FFF000;
constexpr u32 kStackBytes = 0x10000;
// A routine that runs longer than this is taken as stuck (waiting on hardware the model lacks).
constexpr ps2::u64 kMostInstructions = 50'000'000;

}  // namespace

struct Calls::Machine {
    ps2::GuestMemory memory;
    std::array<u8, 4096> micro{};
    std::array<u8, 4096> data{};
    ps2::Vu vu0{ps2::Vu::Memory{micro.data(), 4096, data.data(), 4096}};
    ps2::Ee ee{memory, vu0};
    // Main memory as the port last sent it: the calls' own writes go away at each "ORLM".
    std::vector<u8> sent;
    // The program's code sections (address, bytes): the port's memory holds none of its code.
    std::vector<std::pair<u32, std::vector<u8>>> code;
    // The scratchpad DMA channels (8 from it, 9 to it): MADR, QWC, SADR. A transfer in normal mode
    // runs whole when CHCR starts it (the particle renderer moves its work through them).
    std::array<std::array<u32, 3>, 2> spr{};

    void spr_write(u32 address, u32 value) {
        const u32 channel = address >> 10 & 1, reg = address & 0x3FF;
        auto& [madr, qwc, sadr] = spr[channel];
        if (reg == 0x10) {
            madr = value;
        } else if (reg == 0x20) {
            qwc = value & 0xFFFF;
        } else if (reg == 0x80) {
            sadr = value & 0x3FF0;
        } else if (reg == 0 && (value & 0x100) != 0 && (value & 0xC) == 0) {
            for (u32 q = 0; q < qwc; q++, madr += 16, sadr = (sadr + 16) & 0x3FF0) {
                u8* main = memory.ram(madr & 0x1FFFFFF0u);
                u8* pad = memory.scratchpad(sadr);
                if ((madr & 0x1FFFFFFFu) + 16 > ps2::GuestMemory::kRamBytes) {
                    break;
                }
                std::memcpy(channel == 0 ? main : pad, channel == 0 ? pad : main, 16);
            }
            qwc = 0;
        }
    }
};

Calls::Calls(const std::string& elf_path) : m_(std::make_unique<Machine>()) {
    std::ifstream in(elf_path, std::ios::binary);
    const std::vector<u8> elf{std::istreambuf_iterator<char>(in), {}};
    // ELF32: program headers at byte 28, entry size 42, count 44; PT_LOAD segments copied in.
    if (elf.size() < 52
        || std::memcmp(
               elf.data(),
               "\x7F"
               "ELF",
               4
           ) != 0) {
        return;
    }
    const u32 phoff = word_at(&elf[28]);
    const unsigned phentsize = elf[42] | elf[43] << 8, phnum = elf[44] | elf[45] << 8;
    for (unsigned n = 0; n < phnum; n++) {
        const u8* ph = &elf[phoff + n * phentsize];
        if (word_at(ph) != 1) {
            continue;
        }
        const u32 offset = word_at(ph + 4), address = word_at(ph + 8), size = word_at(ph + 16);
        if (offset + size > elf.size()
            || (address & 0x1FFFFFFF) + size > ps2::GuestMemory::kRamBytes) {
            return;
        }
        std::memcpy(m_->memory.ram(address), &elf[offset], size);
    }
    // Section headers at byte 32, entry size 46, count 48; code sections have SHF_EXECINSTR (4).
    const u32 shoff = word_at(&elf[32]);
    const unsigned shentsize = elf[46] | elf[47] << 8, shnum = elf[48] | elf[49] << 8;
    for (unsigned n = 0; n < shnum && shoff + (n + 1) * shentsize <= elf.size(); n++) {
        const u8* sh = &elf[shoff + n * shentsize];
        const u32 flags = word_at(sh + 8), address = word_at(sh + 12), size = word_at(sh + 20);
        if ((flags & 4) != 0 && address != 0
            && (address & 0x1FFFFFFF) + size <= ps2::GuestMemory::kRamBytes) {
            const u8* at = m_->memory.ram(address);
            m_->code.emplace_back(address & 0x1FFFFFFF, std::vector<u8>(at, at + size));
        }
    }
    m_->ee.reset();
    m_->vu0.reset();
    Machine* m = m_.get();
    m_->ee.on_write = [m](u32 address, ps2::u64 value, unsigned) {
        if ((address & ~0x7FFu) == 0x1000D000u) {
            m->spr_write(address, static_cast<u32>(value));
        }
    };
    m_->sent.assign(m_->memory.ram(0), m_->memory.ram(0) + ps2::GuestMemory::kRamBytes);
    ok_ = true;
}

Calls::~Calls() = default;

void Calls::memory(const std::vector<u8>& pages) {
    // u32 page index, then the 4 KB page, as often as it comes.
    constexpr std::size_t kPage = 4096;
    for (std::size_t at = 0; at + 4 + kPage <= pages.size(); at += 4 + kPage) {
        const u32 page = word_at(&pages[at]);
        if (ok_ && (page + 1) * kPage <= ps2::GuestMemory::kRamBytes) {
            std::memcpy(&m_->sent[page * kPage], &pages[at + 4], kPage);
        }
    }
    if (ok_) {
        for (const auto& [address, bytes] : m_->code) {
            std::memcpy(&m_->sent[address], bytes.data(), bytes.size());
        }
        std::memcpy(m_->memory.ram(0), m_->sent.data(), m_->sent.size());
    }
}

void Calls::walk(u32 begin, u32 end, std::vector<u8>& vif) {
    // The chain the routine wrote: each tag's VIF codes (its upper half), then its quadwords, from
    // after the tag (CNT, NEXT, END) or from its address (REF, REFS, REFE).
    u32 tag = begin;
    for (int guard = 0; guard < 1 << 20 && tag + 16 <= end; guard++) {
        const u8* t = m_->memory.ram(tag);
        const u32 qwc = word_at(t) & 0xFFFF, id = (word_at(t) >> 28) & 7;
        const u32 raw = word_at(t + 4), address = raw & 0x7FFFFFF0u;
        vif.insert(vif.end(), t + 8, t + 16);
        const bool here = id == 1 || id == 2 || id == 7;
        const u32 from = here ? tag + 16 : address;
        const bool scratchpad = !here && (raw & 0x80000000u) != 0;
        if (!scratchpad && (from & 0x1FFFFFFF) + qwc * 16 > ps2::GuestMemory::kRamBytes) {
            return;
        }
        const u8* data = scratchpad ? m_->memory.dma(raw) : m_->memory.ram(from);
        vif.insert(vif.end(), data, data + qwc * 16);
        if (id == 0 || id == 7) {
            return;  // REFE, END
        }
        tag = id == 2 ? address : (here ? tag + 16 + qwc * 16 : tag + 16);
    }
}

bool Calls::run(const std::vector<u8>& record, std::vector<u8>& vif) {
    // entry, a0, a1, a2, gp, the list pointer's address, the count of ranges, then the ranges,
    // then maybe the uploads part: "UPLD", the routine that writes queued texture uploads to the
    // list, the queue's count, the VRAM cursor, and how far past the cursor the call allocates.
    if (!ok_ || record.size() < 28) {
        return false;
    }
    const u8* p = record.data();
    const u32 entry = word_at(p), a0 = word_at(p + 4), a1 = word_at(p + 8), a2 = word_at(p + 12);
    const u32 gp = word_at(p + 16), list_pointer = word_at(p + 20), count = word_at(p + 24);
    std::size_t at = 28;
    for (u32 i = 0; i < count; i++) {
        if (at + 8 > record.size()) {
            return false;
        }
        const u32 address = word_at(p + at), size = word_at(p + at + 4);
        at += 8;
        if (at + size > record.size()) {
            return false;
        }
        std::memcpy(m_->memory.ram(address), p + at, size);
        at += (size + 3) & ~3u;
    }
    if (at + 20 > record.size() || std::memcmp(p + at, "UPLD", 4) != 0) {
        return call(entry, a0, a1, a2, gp, list_pointer, vif);
    }
    // The routine picks VRAM for its textures and queues their uploads, which the game writes to
    // the list later (before the effects). The port draws it natively and queues none, so the
    // model writes them in front of the routine's own list. Its VRAM starts past the port's
    // cursor, where the port's later uploads of the same frame do not reach.
    const u32 uploads = word_at(p + at + 4), queue = word_at(p + at + 8);
    const u32 cursor = word_at(p + at + 12), lead = word_at(p + at + 16);
    const u32 queued = m_->memory.read<u32>(queue), cursor_kept = m_->memory.read<u32>(cursor);
    m_->memory.write<u32>(queue, 0);
    m_->memory.write<u32>(cursor, cursor_kept + lead);
    std::vector<u8> own;
    const bool drawn = call(entry, a0, a1, a2, gp, list_pointer, own);
    if (drawn && m_->memory.read<u32>(queue) != 0) {
        call(uploads, 0, 0, 0, gp, list_pointer, vif);
    }
    m_->memory.write<u32>(queue, queued);
    m_->memory.write<u32>(cursor, cursor_kept);
    vif.insert(vif.end(), own.begin(), own.end());
    return drawn;
}

bool Calls::call(
    u32 entry, u32 a0, u32 a1, u32 a2, u32 gp, u32 list_pointer, std::vector<u8>& vif
) {
    auto& ee = m_->ee;

    // A routine that ran out of memory before would only do it again.
    if (lost_.contains(entry)) {
        return false;
    }
    // The list goes where the game's pointer says (the memory the port sent), or to a free
    // stretch when the model holds no pointer there yet.
    const u32 kept = m_->memory.read<u32>(list_pointer);
    u32 begin = kept & 0x1FFFFFF0u;
    if (begin == 0) {
        begin = kListBuffer;
        m_->memory.write<u32>(list_pointer, begin);
    }
    const u8* list_area = m_->memory.ram(begin);
    const u8* stack_area = m_->memory.ram(kStack + 0x400 - kStackBytes);
    const std::vector<u8> list_kept(
        list_area, list_area + std::min(kListBytes, ps2::GuestMemory::kRamBytes - begin)
    );
    const std::vector<u8> stack_kept(stack_area, stack_area + kStackBytes);
    ee.gpr[28].lo = static_cast<ps2::u64>(static_cast<ps2::s32>(gp));
    ee.gpr[29].lo = kStack + 0x400;
    ee.gpr[4].lo = a0;
    ee.gpr[5].lo = a1;
    ee.gpr[6].lo = a2;
    const ps2::u64 unknown = ee.unknown;
    // A call that ran out of memory before left the flag set: each call starts on its own.
    ee.lost = false;
    const ps2::Ee::Call frame = ee.begin_call(entry);
    const bool returned = ee.run_call(kMostInstructions) && !ee.lost;

    // Lost: remember the routine, and let the next call start on its own.
    if (ee.lost) {
        lost_.insert(entry);
        ee.lost = false;
    }
    ee.end_call(frame);
    const u32 end = m_->memory.read<u32>(list_pointer) & 0x1FFFFFFFu;
    // The pointer and the memory under the list and stack go back: the next call starts at the
    // same place, and game data the port sent there stays as it was.
    m_->memory.write<u32>(list_pointer, kept);
    const bool drawn =
        returned && ee.unknown == unknown && end >= begin && end - begin <= list_kept.size();
    if (drawn) {
        walk(begin, end, vif);
    }
    std::memcpy(m_->memory.ram(begin), list_kept.data(), list_kept.size());
    std::memcpy(m_->memory.ram(kStack + 0x400 - kStackBytes), stack_kept.data(), kStackBytes);
    return drawn;
}

}  // namespace oracle
