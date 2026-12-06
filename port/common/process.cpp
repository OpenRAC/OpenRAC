// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// What the host says of the process (stats.h): its memory and its processor time. Each system has
// its own way; this file holds all three, and includes no header of the port's but stats.h
// (windows.h's macros clash with the port's names).

#include "common/stats.h"

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <psapi.h>
#elif defined(__APPLE__)
#include <mach/mach.h>
#include <sys/resource.h>
#else
#include <cstdio>
#include <sys/resource.h>
#include <unistd.h>
#endif

namespace openrac::stats {

ProcessMemory process_memory() {
    ProcessMemory m;
#if defined(_WIN32)
    PROCESS_MEMORY_COUNTERS counters{};

    // Windows reads the record's size from `cb` before it fills the record.
    counters.cb = sizeof(counters);

    // The working set is the resident memory; the pagefile usage is the private memory the system
    // charges the process for. On failure all three stay 0.
    if (K32GetProcessMemoryInfo(GetCurrentProcess(), &counters, sizeof(counters))) {
        m.resident = counters.WorkingSetSize;
        m.peak = counters.PeakWorkingSetSize;
        m.footprint = counters.PagefileUsage;
    }
#elif defined(__APPLE__)
    task_vm_info_data_t info{};
    mach_msg_type_number_t count = TASK_VM_INFO_COUNT;

    // The task's VM info holds the resident size, its peak and the physical footprint the system
    // charges the process for. On failure all three stay 0.
    if (task_info(mach_task_self(), TASK_VM_INFO, reinterpret_cast<task_info_t>(&info), &count)
        == KERN_SUCCESS) {
        m.resident = info.resident_size;
        m.footprint = info.phys_footprint;
        m.peak = info.resident_size_peak;
    }
#else
    // /proc/self/statm: sizes in pages; the second is the resident set.
    if (std::FILE* f = std::fopen("/proc/self/statm", "r")) {
        unsigned long long total = 0, resident = 0;

        // The second number is the resident set, in pages; the page size makes it bytes.
        if (std::fscanf(f, "%llu %llu", &total, &resident) == 2) {
            m.resident = resident * static_cast<unsigned long long>(sysconf(_SC_PAGESIZE));
        }

        std::fclose(f);
    }

    struct rusage usage{};

    // The peak is the most the process ever held resident; Linux gives it in kilobytes.
    if (getrusage(RUSAGE_SELF, &usage) == 0) {
        m.peak = static_cast<std::uint64_t>(usage.ru_maxrss) * 1024u;  // kilobytes on Linux
    }
#endif

    return m;
}

double process_cpu_seconds() {
#if defined(_WIN32)
    FILETIME created, exited, kernel, user;

    // Without the process's times there is no figure: 0 seconds.
    if (!GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user)) {
        return 0.0;
    }

    // Joins a FILETIME's two 32-bit halves into one count of 100 ns units; used below.
    const auto ticks = [](const FILETIME& t) {
        return (static_cast<unsigned long long>(t.dwHighDateTime) << 32) | t.dwLowDateTime;
    };
    return static_cast<double>(ticks(kernel) + ticks(user)) * 1.0e-7;  // 100 ns units
#else
    struct rusage usage{};

    // Without the process's usage there is no figure: 0 seconds.
    if (getrusage(RUSAGE_SELF, &usage) != 0) {
        return 0.0;
    }

    // User time and system time added, the microseconds turned into parts of a second.
    return static_cast<double>(usage.ru_utime.tv_sec + usage.ru_stime.tv_sec)
           + static_cast<double>(usage.ru_utime.tv_usec + usage.ru_stime.tv_usec) * 1.0e-6;
#endif
}

}  // namespace openrac::stats
