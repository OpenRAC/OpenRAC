// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// What a report says of the computer (system_info.h), read in each system's own way: Windows's
// version calls and registry, macOS's sysctl, Linux's /proc and /etc/os-release, Android's system
// properties and thermal manager.

#include "common/system_info.h"

#include <cstdio>
#include <cstdlib>
#include <format>
#include <fstream>
#include <thread>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#pragma comment(lib, "advapi32.lib")
#elif defined(__APPLE__)
#include <sys/sysctl.h>
#include <sys/utsname.h>
#else
#include <sys/sysinfo.h>
#include <sys/utsname.h>
#endif
#if defined(__ANDROID__)
#include <cmath>
#include <dlfcn.h>
#include <sys/system_properties.h>
#endif
#if defined(__linux__)
#include <vector>
#endif

namespace openrac::system_info {
namespace {

#if defined(__APPLE__)
// Returns the text sysctl gives for `name` (macOS); empty when there is no such entry or it does
// not fit.
std::string sysctl_text(const char* name) {
    // Room for a name or a version; one byte stays free for the closing NUL.
    char buf[256] = {};
    std::size_t size = sizeof(buf) - 1;

    // No such entry, or a value longer than the buffer: no text.
    if (sysctlbyname(name, buf, &size, nullptr, 0) != 0) {
        return {};
    }

    return std::string(buf);
}
#endif

#if !defined(_WIN32)
// Returns the kernel's name and release and the machine: "Linux 6.8.0, x86_64"; empty when uname
// fails.
std::string uname_text() {
    utsname u{};

    // Without uname there is no kernel to name.
    if (uname(&u) != 0) {
        return {};
    }

    // As C strings: formatted as arrays, the fields kept their trailing NULs (Android, libc++).
    return std::format(
        "{} {}, {}",
        static_cast<const char*>(u.sysname),
        static_cast<const char*>(u.release),
        static_cast<const char*>(u.machine)
    );
}
#endif

#if defined(__ANDROID__)
// Returns a system property ("ro.build.version.release"), empty when the device has none.
std::string property(const char* name) {
    char buf[PROP_VALUE_MAX] = {};

    // A length of 0 means the property is not set.
    return __system_property_get(name, buf) > 0 ? std::string(buf) : std::string();
}
#endif

#if defined(__linux__)
// Returns the value of `key` in a `key=value` (os-release) or `key : value` (cpuinfo) file, where
// `between` is the separator. The quotes and space around the value are cut. Empty when no line has
// the key.
std::string file_value(const char* path, const std::string& key, char between) {
    std::ifstream in(path);
    std::string line;

    // The first line that starts with the key and has the separator gives the value.
    while (std::getline(in, line)) {
        // A line of another key.
        if (line.rfind(key, 0) != 0) {
            continue;
        }

        const auto at = line.find(between);

        // A line with the key but no separator holds no value.
        if (at == std::string::npos) {
            continue;
        }

        // The value is what follows the separator, cut of its padding below.
        std::string value = line.substr(at + 1);

        // Cut the space and the quote os-release puts before the value.
        while (!value.empty()
               && (value.front() == ' ' || value.front() == '\t' || value.front() == '"')) {
            value.erase(value.begin());
        }

        // Cut the space, the quote and a CR from a Windows line end after it.
        while (!value.empty()
               && (value.back() == ' ' || value.back() == '"' || value.back() == '\r')) {
            value.pop_back();
        }

        return value;
    }

    return {};
}
#endif

// Returns `bytes` in GB to one decimal: "36.0 GB".
std::string gigabytes(unsigned long long bytes) {
    // A GB here is 1024^3 bytes.
    return std::format("{:.1f} GB", static_cast<double>(bytes) / (1024.0 * 1024.0 * 1024.0));
}

}  // namespace

std::string os() {
#if defined(_WIN32)
    // GetVersionEx answers what the program's manifest claims; ntdll's RtlGetVersion the truth.
    using RtlGetVersion = LONG(WINAPI*)(OSVERSIONINFOW*);
    OSVERSIONINFOW v{};

    // Windows reads the record's size before it fills the record.
    v.dwOSVersionInfoSize = sizeof(v);

    // RtlGetVersion is found in ntdll, which every process has loaded; without it the version stays
    // 0.
    if (HMODULE ntdll = GetModuleHandleW(L"ntdll.dll")) {
        // Called only when the lookup found it.
        if (auto get = reinterpret_cast<RtlGetVersion>(GetProcAddress(ntdll, "RtlGetVersion"))) {
            get(&v);
        }
    }

    // Windows 11 still says 10.0; its builds start at 22000.
    const char* name =
        v.dwMajorVersion == 10 && v.dwBuildNumber >= 22000 ? "Windows 11" : "Windows";
    // The machine's architecture as the system reports it; anything but Arm64 is shown as x86-64.
    SYSTEM_INFO si{};

    GetNativeSystemInfo(&si);
    const char* arch =
        si.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_ARM64 ? "arm64" : "x86-64";
    return std::format(
        "{} ({}.{}.{}, {})", name, v.dwMajorVersion, v.dwMinorVersion, v.dwBuildNumber, arch
    );
#elif defined(__APPLE__)
    // The product version, as "26.1", and the kernel.
    const std::string version = sysctl_text("kern.osproductversion");

    // "?" when sysctl has no product version.
    return std::format("macOS {} ({})", version.empty() ? "?" : version, uname_text());
#elif defined(__ANDROID__)
    // Android has no os-release: its version and the device, from the system's properties.
    const std::string device =
        property("ro.product.manufacturer") + " " + property("ro.product.model");
    return std::format(
        "Android {} (API {}, {}; {})",
        property("ro.build.version.release"),
        property("ro.build.version.sdk"),
        device,
        uname_text()
    );
#else
    // The distribution's own name for itself, and the kernel.
    std::string name = file_value("/etc/os-release", "PRETTY_NAME", '=');

    // A system without os-release is named plain Linux.
    if (name.empty()) {
        name = "Linux";
    }

    return std::format("{} ({})", name, uname_text());
#endif
}

std::string cpu() {
    std::string name;
#if defined(_WIN32)
    // Room for the processor's name; one byte stays free for the closing NUL.
    char buf[256] = {};
    DWORD size = sizeof(buf) - 1;

    // The first processor's name, as Windows keeps it in the registry.
    if (RegGetValueA(
            HKEY_LOCAL_MACHINE,
            "HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0",
            "ProcessorNameString",
            RRF_RT_REG_SZ,
            nullptr,
            buf,
            &size
        )
        == ERROR_SUCCESS) {
        name = buf;
    }
#elif defined(__APPLE__)
    // The processor's name, as macOS gives it.
    name = sysctl_text("machdep.cpu.brand_string");
#else
#if defined(__ANDROID__)
    // The chip, where Android names it (12 on): "QTI SM8650".
    name = property("ro.soc.manufacturer");

    // The model follows the maker, or stands alone when there is no maker.
    if (const std::string model = property("ro.soc.model"); !model.empty()) {
        name = name.empty() ? model : name + " " + model;
    }

    // Without those properties, the chip's name from cpuinfo's Hardware line.
    if (name.empty()) {
        name = file_value("/proc/cpuinfo", "Hardware", ':');
    }
#endif
    // Most systems name the processor on cpuinfo's "model name" line.
    if (name.empty()) {
        name = file_value("/proc/cpuinfo", "model name", ':');
    }

    // Some Arm boards give a "Model" line instead.
    if (name.empty()) {
        name = file_value("/proc/cpuinfo", "Model", ':');  // Arm boards
    }
#endif
    // Cut the spaces a name may end with.
    while (!name.empty() && name.back() == ' ') {
        name.pop_back();
    }

    // No system said what the processor is.
    if (name.empty()) {
        name = "unknown processor";
    }

    return std::format("{}, {} threads", name, std::thread::hardware_concurrency());
}

std::uint64_t memory_bytes() {
#if defined(_WIN32)
    MEMORYSTATUSEX m{};

    // Windows reads the record's size before it fills the record.
    m.dwLength = sizeof(m);

    // The total physical memory; on failure the answer is 0.
    if (GlobalMemoryStatusEx(&m)) {
        return m.ullTotalPhys;
    }
#elif defined(__APPLE__)
    // hw.memsize is the physical memory in bytes.
    unsigned long long bytes = 0;
    std::size_t size = sizeof(bytes);

    // No such entry: the answer is 0.
    if (sysctlbyname("hw.memsize", &bytes, &size, nullptr, 0) == 0) {
        return bytes;
    }
#else
    // totalram counts units of mem_unit bytes; it is widened first so the product cannot overflow a
    // 32-bit long.
    struct sysinfo s{};

    // On failure the answer is 0.
    if (sysinfo(&s) == 0) {
        return static_cast<std::uint64_t>(s.totalram) * s.mem_unit;
    }
#endif

    // No system call answered.
    return 0;
}

std::uint64_t available_memory_bytes() {
#if defined(_WIN32)
    MEMORYSTATUSEX m{};

    // Windows reads the record's size before it fills the record.
    m.dwLength = sizeof(m);

    // On failure the answer is 0.
    return GlobalMemoryStatusEx(&m) ? m.ullAvailPhys : 0;
#elif defined(__linux__)
    // "MemAvailable:  1234 kB": free memory and the file cache the kernel can drop.
    constexpr std::uint64_t kKilobyte = 1024;
    const std::string value = file_value("/proc/meminfo", "MemAvailable", ':');

    // No such line gives an empty text, which strtoull reads as 0.
    return std::strtoull(value.c_str(), nullptr, 10) * kKilobyte;
#else
    return 0;
#endif
}

std::string memory() {
    const std::uint64_t bytes = memory_bytes();

    // 0: the system did not say.
    return bytes != 0 ? gigabytes(bytes) : "unknown";
}

std::string cpu_clocks() {
#if defined(__linux__)
    // A core's clock in kHz from its cpufreq folder; 0 when the system keeps it to itself.
    const auto khz = [](unsigned core, const char* file) {
        std::ifstream in(std::format("/sys/devices/system/cpu/cpu{}/cpufreq/{}", core, file));
        unsigned long long value = 0;
        in >> value;
        return value;
    };

    // A run of neighbouring cores with the same clocks.
    struct Group {
        unsigned first, last;         // the run's first and last core
        unsigned long long now, top;  // its clock now and its top clock, in kHz
    };

    // One group per run of cores whose clocks match, in core order.
    std::vector<Group> groups;
    const unsigned cores = std::thread::hardware_concurrency();

    // Every core the system counts; a core whose clock cannot be read is left out.
    for (unsigned core = 0; core < cores; ++core) {
        const unsigned long long now = khz(core, "scaling_cur_freq");
        const unsigned long long top = khz(core, "cpuinfo_max_freq");

        // No clock for this core: leave it out.
        if (now == 0) {
            continue;
        }

        // A core next to the last group's and with the same clocks joins it; any other starts a new
        // group.
        if (!groups.empty() && groups.back().last + 1 == core && groups.back().now == now
            && groups.back().top == top) {
            groups.back().last = core;
        } else {
            groups.push_back({core, core, now, top});
        }
    }

    std::string out;

    // Each group as "cpu0-3 1.80/2.80 GHz", joined by commas.
    for (const Group& g : groups) {
        // A comma before every group but the first.
        out += out.empty() ? "" : ", ";
        // A group of one core is named alone.
        out += g.first == g.last ? std::format("cpu{}", g.first)
                                 : std::format("cpu{}-{}", g.first, g.last);
        // The clocks are in kHz; 1e6 of them make a GHz.
        out += std::format(
            " {:.2f}/{:.2f} GHz", static_cast<double>(g.now) / 1e6, static_cast<double>(g.top) / 1e6
        );
    }

    return out;
#else
    return {};
#endif
}

std::string thermal() {
#if defined(__ANDROID__)
    // The NDK's thermal manager (API 30, the headroom 31), looked up so that the port still runs
    // on Android 9.
    using Acquire = void* (*)();
    using Status = int (*)(void*);
    using Headroom = float (*)(void*, int);
    static void* const android = dlopen("libandroid.so", RTLD_NOW | RTLD_LOCAL);

    // Without libandroid there is no thermal state to read.
    if (android == nullptr) {
        return {};
    }

    // The three calls, each null on a system too old to have it.
    static const auto acquire =
        reinterpret_cast<Acquire>(dlsym(android, "AThermal_acquireManager"));
    static const auto status =
        reinterpret_cast<Status>(dlsym(android, "AThermal_getCurrentThermalStatus"));
    static const auto headroom =
        reinterpret_cast<Headroom>(dlsym(android, "AThermal_getThermalHeadroom"));
    static void* const manager = acquire != nullptr ? acquire() : nullptr;

    // Before API 30 there is no thermal manager to ask.
    if (manager == nullptr || status == nullptr) {
        return {};
    }

    // The names of the NDK's AThermalStatus values, 0 (none) to 6 (shutdown).
    static constexpr const char* kStatus[] =
        {"none", "light", "moderate", "severe", "critical", "emergency", "shutdown"};
    const int now = status(manager);
    // A status outside the seven known ones (an error is negative) reads "unknown".
    std::string out = now >= 0 && now < 7 ? kStatus[now] : "unknown";

    // The headroom exists from API 31 only.
    if (headroom != nullptr) {
        // Asked at most once a second, as the NDK asks: the capture asks at its start and end.
        if (const float h = headroom(manager, 0); !std::isnan(h)) {
            out += std::format(", headroom {:.2f}", h);
        }
    }

    return out;
#else
    return {};
#endif
}

}  // namespace openrac::system_info
