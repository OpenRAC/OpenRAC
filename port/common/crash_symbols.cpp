// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The Windows symbol lookup of crash_symbols.h: one DbgHelp session opened at startup and read by
// the crash report. Compiles to nothing on other systems.

#include "common/crash_symbols.h"

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>

// DbgHelp requires Windows SDK types to be declared first.
#include <dbghelp.h>

#include "common/crash.h"
#include "common/log.h"

namespace openrac::crash::symbols {
namespace {
// Does nothing; its address is what the startup check looks up. It is a real, non-inlined
// function of the executable, so the check passes only when the port's own PDB is loaded, not
// against Windows DLL exports or a module loaded without symbols.
__declspec(noinline) void startup_symbol_probe() {
    // A volatile store gives the function a body the compiler cannot remove.
    volatile unsigned marker = 1;

    (void)marker;
}

class SymbolContext;
// Returns the pointer through which lookups find the startup session; null until initialize()
// has run, and again once the session is destroyed.
std::atomic<SymbolContext*>& published_context();

// The DbgHelp session. Startup owns it; later lookups reuse it without loading another session.
// It uses its own duplicate of the process handle, so it does not clash with mods that use DbgHelp.
//
// Not copied. initialize() runs on the startup thread before any lookup; after that the object is
// only read.
class SymbolContext {
public:
    // Unpublishes the session, then releases it.
    ~SymbolContext() {
        // Unpublish before releasing the session, so a report made late in shutdown finds no
        // session and falls back to no names.
        published_context().store(nullptr, std::memory_order_release);

        // SymCleanup only undoes a SymInitializeW that worked.
        if (m_initialized) {
            SymCleanup(m_process);
        }

        // The duplicate handle exists only if startup got as far as making it.
        if (m_process) {
            CloseHandle(m_process);
        }
    }

    SymbolContext() = default;
    SymbolContext(const SymbolContext&) = delete;
    SymbolContext& operator=(const SymbolContext&) = delete;
    // Opens the DbgHelp session on the executable's folder and checks it against
    // startup_symbol_probe, writing the result to the status. Runs once; later calls do nothing.
    // It allocates, so it runs at startup and never from a fault handler.
    void initialize();
    // Looks up `address` as symbols::locate() does, in this session.
    bool locate(std::uintptr_t address, Location& out) const;

    // Returns the startup check's result, or "not checked" before initialize() has run.
    const char* status() const { return m_attempted ? m_status.c_str() : "not checked"; }

private:
    // The process handle duplicated for this session; null until made.
    HANDLE m_process = nullptr;
    // True once initialize() has run, and once SymInitializeW has worked.
    bool m_attempted = false, m_initialized = false;
    // The startup check's result, one short line.
    Text m_status;
};

// Returns the one session, made on first call. It allocates and registers a destructor, so it is
// called only from initialize(), never from a fault handler.
SymbolContext& context() {
    static SymbolContext symbols;

    return symbols;
}

// Reporting before configure() must not construct the owner or register its destructor
// from a fault handler. Publish the completed startup session with a lock-free pointer.
std::atomic<SymbolContext*>& published_context() {
    static_assert(std::atomic<SymbolContext*>::is_always_lock_free);
    static std::atomic<SymbolContext*> symbols{nullptr};

    return symbols;
}

bool SymbolContext::locate(std::uintptr_t address, Location& out) const {
    out = {};

    // Without a working session there is nothing to ask DbgHelp.
    if (!m_initialized) {
        return false;
    }

    // SYMBOL_INFO ends in a name array that runs past the struct: room for a 255-character name
    // and its NUL, on the stack so a fault handler does not allocate.
    alignas(SYMBOL_INFO) std::array<char, sizeof(SYMBOL_INFO) + 256> storage{};
    auto* symbol = reinterpret_cast<SYMBOL_INFO*>(storage.data());

    symbol->SizeOfStruct = sizeof(SYMBOL_INFO);
    symbol->MaxNameLen = 255;
    DWORD64 displacement = 0;
    const bool named = SymFromAddr(m_process, address, &displacement, symbol) != FALSE;

    // Copy the name, cut to fit; `out` was zeroed, so it stays NUL-terminated.
    if (named) {
        std::memcpy(
            out.function,
            symbol->Name,
            std::min(std::strlen(symbol->Name), sizeof(out.function) - 1)
        );
        out.displacement = displacement;
    }

    // A line lookup is independent: keep a useful source line even if name lookup fails.
    IMAGEHLP_LINE64 line{};

    line.SizeOfStruct = sizeof(line);
    DWORD column = 0;

    // Keep only the file's name: the report needs no build machine's folders.
    if (SymGetLineFromAddr64(m_process, address, &column, &line) && line.FileName) {
        const char* file = line.FileName;

        // The name starts after the last separator of either kind.
        for (const char* at = file; *at; ++at) {
            // Windows paths may use either slash.
            if (*at == '/' || *at == '\\') {
                file = at + 1;
            }
        }

        std::memcpy(out.file, file, std::min(std::strlen(file), sizeof(out.file) - 1));
        out.line = line.LineNumber;
    }

    return named || out.line != 0;
}

void SymbolContext::initialize() {
    // The check runs once; a second call keeps the first result.
    if (m_attempted) {
        return;
    }

    m_attempted = true;
    // 32768 wide characters is the longest path Windows allows.
    std::array<wchar_t, 32768> path{};
    const DWORD length = GetModuleFileNameW(nullptr, path.data(), DWORD(path.size()));

    // A length that fills the buffer means the path was cut, so it cannot be used.
    if (!length || length >= path.size()) {
        m_status.str("unavailable: executable path error ").dec(GetLastError());
        return;
    }

    wchar_t* separator = nullptr;

    // Find the last separator, which ends the executable's folder.
    for (auto* at = path.data(); *at; ++at) {
        // Windows paths may use either slash.
        if (*at == L'/' || *at == L'\\') {
            separator = at;
        }
    }

    // A path with no folder gives DbgHelp nowhere to search.
    if (!separator) {
        m_status.str("unavailable: executable directory missing");
        return;
    }

    // Retain a drive root's separator (C:\\), otherwise remove the filename separator. The root's
    // separator is the third character, after the drive letter and colon.
    separator[separator == path.data() + 2 && path[1] == L':' ? 1 : 0] = L'\0';
    const HANDLE process = GetCurrentProcess();

    // The session gets its own handle, so its symbols do not mix with another DbgHelp user's.
    if (!DuplicateHandle(process, process, process, &m_process, 0, FALSE, DUPLICATE_SAME_ACCESS)) {
        m_status.str("unavailable: process handle error ").dec(GetLastError());
        return;
    }

    // Search beside the actual executable, independent of the launcher's working
    // directory. Do not add a symbol server or download anything during a crash.
    // Preserve compatible process-wide options, but never accept a different build's PDB.
    SymSetOptions(
        (SymGetOptions() & ~SYMOPT_LOAD_ANYTHING) | SYMOPT_UNDNAME | SYMOPT_LOAD_LINES
        | SYMOPT_DEFERRED_LOADS | SYMOPT_FAIL_CRITICAL_ERRORS | SYMOPT_NO_PROMPTS
        | SYMOPT_EXACT_SYMBOLS
    );

    // The last argument loads the modules already in the process, the executable among them.
    if (!SymInitializeW(m_process, path.data(), TRUE)) {
        m_status.str("unavailable: DbgHelp initialization error ").dec(GetLastError());
        return;
    }

    m_initialized = true;
    Location probe;
    const auto address = reinterpret_cast<std::uintptr_t>(&startup_symbol_probe);

    locate(address, probe);  // Force the executable's deferred PDB load during startup.
    IMAGEHLP_MODULE64 module{};

    module.SizeOfStruct = sizeof(module);

    // Grade the session from worst to best: no matching PDB, no function name, no source line,
    // or both found. The probe's name and file are known, so a wrong answer counts as a failure.
    if (!SymGetModuleInfo64(m_process, address, &module) || module.SymType != SymPdb
        || module.PdbUnmatched) {
        m_status.str(
            "unavailable: matching local PDB not loaded; keep the build's PDB beside the executable"
        );
    } else if (!std::strstr(probe.function, "startup_symbol_probe")) {
        m_status.str("local PDB loaded; function lookup failed");
    } else if (!probe.line || !std::strstr(probe.file, "crash_symbols.cpp")) {
        m_status.str("local PDB loaded; function lookup verified, source lines unavailable");
    } else {
        m_status.str("local PDB loaded; function and source-line lookup verified");
    }
}
}  // namespace

void initialize() {
    auto& symbols = context();

    symbols.initialize();
    // Publish only after the session is complete; fault handlers read it with acquire.
    published_context().store(&symbols, std::memory_order_release);
    log::info("Windows symbols: {}", symbols.status());
}

const char* status() {
    const auto* symbols = published_context().load(std::memory_order_acquire);

    return symbols ? symbols->status() : "not checked";
}

bool locate(std::uintptr_t address, Location& out) {
    const auto* symbols = published_context().load(std::memory_order_acquire);

    // Before initialize() or after shutdown there is no session; report no location.
    if (!symbols) {
        out = {};
        return false;
    }

    return symbols->locate(address, out);
}
}  // namespace openrac::crash::symbols
#endif
