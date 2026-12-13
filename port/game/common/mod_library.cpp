// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// A shared library opened at run time (mod_library.h).

#include "mod_library.h"

#include "openrac/memory.h"

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#else
#include <cstring>
#include <dlfcn.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <sys/mount.h>
#include <sys/param.h>
#elif !defined(__ANDROID__)
#include <sys/vfs.h>
#endif
#endif

namespace openrac::mods::library {

#if defined(_WIN32)

void* open(const std::filesystem::path& path, std::string& error) {
    // The mod's own folder is searched for the libraries it needs, not the program's working one.
    HMODULE module = LoadLibraryExW(
        path.wstring().c_str(),
        nullptr,
        LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS
    );

    // A failed load reports the system's reason, read from the last error.
    if (module == nullptr) {
        const DWORD code = GetLastError();
        // Room for the system's message; one longer than this falls back to the error code.
        char text[256] = {};

        // With no message for the code, the number is shown instead.
        if (FormatMessageA(
                FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                nullptr,
                code,
                0,
                text,
                sizeof(text),
                nullptr
            )
            == 0) {
            error = "Windows error " + std::to_string(code);
        } else {
            error = text;

            // Strip the full stop and line breaks that end a system message.
            while (!error.empty()
                   && (error.back() == '\n' || error.back() == '\r' || error.back() == '.')) {
                error.pop_back();
            }
        }

        return nullptr;
    }

    runtime::add_own_library(module);  // its faults are reported at once, like the program's

    return module;
}

void* symbol(void* library, const char* name) {
    return reinterpret_cast<void*>(GetProcAddress(static_cast<HMODULE>(library), name));
}

void close(void* library) {
    runtime::remove_own_library(library);
    FreeLibrary(static_cast<HMODULE>(library));
}

const void* base_of(const void* address) {
    HMODULE module = nullptr;

    // Asks for the module holding the address without holding it open longer.
    if (GetModuleHandleExA(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            static_cast<LPCSTR>(address),
            &module
        )
        != 0) {
        return module;
    }

    return nullptr;
}

#else

#if !defined(__ANDROID__)
// Whether a folder's disk keeps owners and modes at all: FAT, exFAT, NTFS, network and FUSE disks
// show every file as writable by all, and refusing there would refuse every mod on them.
bool keeps_modes(const std::filesystem::path& dir) {
    struct statfs fs{};

    // A disk that cannot be asked is taken to keep modes, so the checks still run.
    if (statfs(dir.c_str(), &fs) != 0) {
        return true;
    }
#if defined(__APPLE__)
    return (fs.f_flags & MNT_IGNORE_OWNERSHIP) == 0 && std::strcmp(fs.f_fstypename, "msdos") != 0
           && std::strcmp(fs.f_fstypename, "exfat") != 0
           && std::strcmp(fs.f_fstypename, "ntfs") != 0
           && std::strcmp(fs.f_fstypename, "smbfs") != 0;
#else
    // Linux names the file system by its magic number (documented: statfs(2)).
    switch (static_cast<unsigned long>(fs.f_type)) {
        case 0x4d44UL:      // FAT
        case 0x2011BAB0UL:  // exFAT
        case 0x5346544eUL:  // NTFS (ntfs3)
        case 0x65735546UL:  // FUSE (ntfs-3g and others)
        case 0x01021997UL:  // 9p (WSL's Windows drives)
        case 0xFE534D42UL:  // SMB2
        case 0xFF534D42UL:  // CIFS
            return false;
        // Every other file system keeps owners and modes.
        default:
            return true;
    }
#endif
}

// Whether the file or folder at `at` may be changed by another user of this computer. One of this
// user's own that all may write in is closed to others (chmod o-w): a program started from Steam
// may run with umask 0, and every folder it makes is then writable by all.
bool open_to_others(const std::filesystem::path& at, bool folder) {
    struct stat st{};

    // A path stat cannot read is not refused here; dlopen reports it.
    if (stat(at.c_str(), &st) != 0) {
        return false;
    }

    const uid_t me = geteuid();

    // Owned by another user than this one and root: that user could change it.
    if (st.st_uid != me && st.st_uid != 0) {
        return true;
    }

    // A sticky folder (as /tmp) keeps others from renaming what they do not own.
    if ((st.st_mode & S_IWOTH) == 0 || (folder && (st.st_mode & S_ISVTX) != 0)) {
        return false;
    }

    // Another user's: refuse. This user's: close it (07777: the mode bits); refuse if that fails.
    return st.st_uid != me || chmod(at.c_str(), (st.st_mode & 07777) & ~S_IWOTH) != 0;
}

// Why a library another user of this computer could swap is not loaded: the file, or a folder
// above it, owned by another user than this one and root, or writable by all and not this user's
// to close. Links are followed to the file.
std::string writable_by_others(const std::filesystem::path& path) {
    std::error_code ec;
    const std::filesystem::path file = std::filesystem::canonical(path, ec);

    // A path that cannot be resolved, or a disk without modes, has nothing to check.
    if (ec || !keeps_modes(file.parent_path())) {
        return {};
    }

    // The file itself first.
    if (open_to_others(file, false)) {
        return "its library " + file.string() + " can be changed by another user of this computer";
    }

    // Then each folder above it, up to the root.
    for (std::filesystem::path dir = file.parent_path(); !dir.empty(); dir = dir.parent_path()) {
        // One open folder lets another user swap the file below it.
        if (open_to_others(dir, true)) {
            return "its folder " + dir.string()
                   + " can be changed by another user of this computer";
        }

        // The root's parent is the root itself, so stop there.
        if (dir == dir.root_path()) {
            break;
        }
    }

    return {};
}
#endif

void* open(const std::filesystem::path& path, std::string& error) {
#if !defined(__ANDROID__)
    // A library another user could swap is refused before it runs.
    if (const std::string why = writable_by_others(path); !why.empty()) {
        error = why;
        return nullptr;
    }
#endif
#if defined(__ANDROID__)
    // Android 14 loads code from the app's own files only when they are read-only. The launcher
    // replaces a mod's folder whole when it updates it, so the library itself never changes.
    // 0500: read and run for the owner only.
    chmod(path.c_str(), 0500);
#endif
    // NOLINTNEXTLINE(misc-const-correctness): the handle is returned as void*, which a const pointee cannot become
    void* library = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);

    // dlerror says why; it can be null, so a plain reason stands in.
    if (library == nullptr) {
        const char* why = dlerror();

        error = why != nullptr ? why : "cannot be opened";
    }

    return library;
}

void* symbol(void* library, const char* name) {
    return dlsym(library, name);
}

void close(void* library) {
    dlclose(library);
}

const void* base_of(const void* address) {
    Dl_info info{};

    // dladdr returns 0 for an address in no loaded library.
    return dladdr(address, &info) != 0 ? info.dli_fbase : nullptr;
}

#endif

}  // namespace openrac::mods::library
