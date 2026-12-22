// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// What a report says of the computer: the system and its version, the processor, the memory. Each
// system has its own way; this file holds all three.

#pragma once

#include <cstdint>
#include <string>

namespace openrac::system_info {

// Returns the system's name and version, its kernel and the architecture: "macOS 26.1 (Darwin
// 25.1.0, arm64)", "Ubuntu 24.04.1 LTS (Linux 6.8.0, x86_64)", "Windows 11 (10.0.26100, x86-64)".
std::string os();
// Returns the processor's name and how many threads it runs: "Apple M3 Max, 16 threads"; "unknown
// processor" when the system does not name it.
std::string cpu();
// Returns the computer's physical memory, in GB of 1024^3 bytes to one decimal: "36.0 GB";
// "unknown" when the system does not say.
std::string memory();
// The computer's memory in bytes, or 0 when the system does not say.
std::uint64_t memory_bytes();
// The memory in bytes a program can still take without the system swapping or closing others, or 0
// when the system does not say (macOS).
std::uint64_t available_memory_bytes();

// Returns the processor's clocks now, cores of the same clock and top clock together, where the
// system lets them be read (Linux, Android): "cpu0-3 1.80/1.80 GHz, cpu4-7 1.21/2.80 GHz"
// (now/top). A phone that is hot runs below its top. Empty elsewhere.
std::string cpu_clocks();

// Returns the system's thermal state, where it says (Android 11 on): "none", "light", "moderate",
// "severe", ..., with the headroom (Android 12 on: 1.0 is where the system starts to throttle).
// Empty elsewhere.
std::string thermal();

}  // namespace openrac::system_info
