// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
#include "oracle/calls.h"

#include <array>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>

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

// Where the routine's list goes: a free stretch of main memory under the stack.
constexpr u32 kListBuffer = 0x01E00000;
constexpr u32 kListBytes = 0x100000;
// The routine's stack.
constexpr u32 kStack = 0x01FFF000;

}  // namespace

struct Calls::Machine {
    ps2::GuestMemory memory;
    std::array<u8, 4096> micro{};
    std::array<u8, 4096> data{};
    ps2::Vu vu0{ps2::Vu::Memory{micro.data(), 4096, data.data(), 4096}};
    ps2::Ee ee{memory, vu0};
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
    m_->ee.reset();
    m_->vu0.reset();
    ok_ = true;
}

Calls::~Calls() = default;

bool Calls::run(const std::vector<u8>& record, std::vector<u8>& vif) {
    // entry, a0, a1, a2, gp, the list pointer's address, the count of ranges, then the ranges.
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
    auto& ee = m_->ee;
    m_->memory.write<u32>(list_pointer, kListBuffer);
    ee.gpr[28].lo = static_cast<ps2::u64>(static_cast<ps2::s32>(gp));
    ee.gpr[29].lo = kStack + 0x400;
    const u32 unknown = static_cast<u32>(ee.unknown);
    ee.call(entry, a0, a1, a2);
    if (ee.unknown != unknown) {
        return false;
    }
    // The routine wrote DMA tags (CNT, its VIF codes in the tag's upper half) and quadwords.
    const u32 end = m_->memory.read<u32>(list_pointer);
    if (end < kListBuffer || end > kListBuffer + kListBytes) {
        return false;
    }
    for (u32 tag = kListBuffer; tag + 16 <= end;) {
        const u8* t = m_->memory.ram(tag);
        const u32 qwc = word_at(t) & 0xFFFF;
        vif.insert(vif.end(), t + 8, t + 16);
        const u8* data = t + 16;
        vif.insert(vif.end(), data, data + qwc * 16);
        tag += 16 + qwc * 16;
    }
    return true;
}

}  // namespace oracle
