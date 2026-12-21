// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The program cache's code (program_cache.h): the files (a header, then the driver's binary, hashed
// with 64-bit FNV-1a), the per-driver folder chosen once per context, and the pruning of files
// nobody used. Only the render thread touches the cache.

#include "renderer/gl/program_cache.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <format>
#include <fstream>
#include <memory>
#include <optional>
#include <string>
#include <system_error>
#include <unordered_map>
#include <vector>

#include "common/cache_folder.h"
#include "common/env.h"
#include "common/log.h"
#include "renderer/gl/shader_variants.h"

namespace openrac::renderer::program_cache {

using namespace openrac::gl;

namespace {

// Bounds the number of exact combinations loaded and recorded per program.
constexpr std::size_t kMostFeatureSets = 256;
// Bounds the programs parked at once: a level builds about 40.
constexpr std::size_t kMostParked = 128;

// What glGetProgramiv and glGetIntegerv are asked while a program is parked.
constexpr GLenum kActiveUniforms = 0x8B86;
constexpr GLenum kActiveUniformBlocks = 0x8A36;
constexpr GLenum kCurrentProgram = 0x8B8D;
// The longest uniform name read, with its terminator. No shader here comes near it.
constexpr std::size_t kUniformName = 256;

// A file: the magic, the binary's format, a word of nothing, the key's check, the binary's length
// and its hash, all little-endian as the machine writes them (a cache never leaves the machine),
// then the binary.
constexpr std::array<char, 8> kMagic = {'O', 'R', 'G', 'L', 'P', 'R', 'G', '1'};
constexpr std::size_t kHeader = 8 + 4 + 4 + 8 + 8 + 8;
// A file nobody loaded or wrote for this long goes (an old build's programs, another driver's).
constexpr auto kUnusedFor = std::chrono::hours(24 * 30);

// Returns `hash` with `bytes` folded in by 64-bit FNV-1a.
std::uint64_t fnv1a(std::string_view bytes, std::uint64_t hash) {
    // FNV-1a: each byte is folded in, then multiplied by the 64-bit FNV prime (documented).
    for (const char c : bytes) {
        hash = (hash ^ static_cast<unsigned char>(c)) * 0x100000001B3ull;
    }

    return hash;
}

// Returns the 64-bit FNV-1a hash of `bytes`, from the FNV offset basis.
std::uint64_t fnv1a(const std::vector<std::uint8_t>& bytes) {
    return fnv1a(
        std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()),
        0xCBF29CE484222325ull
    );
}

// One kept program: its binary and what the driver and the key need to take it back.
struct Entry {
    GLenum format = 0;                 // The driver's binary format.
    std::uint64_t check = 0;           // The key's check, compared on loading.
    std::vector<std::uint8_t> binary;  // The program binary as the driver gave it.
};

// One program nobody uses, kept for the next build of its sources.
struct Parked {
    std::uint64_t check = 0;  // The key's check, compared on taking it.
    GLuint program = 0;       // The linked program, its uniforms at zero.
};

// The cache's state for the current GL context.
struct State {
    bool decided = false;          // True once decide() has run.
    bool on = false;               // True when programs are kept.
    std::filesystem::path folder;  // This driver's folder; empty when kept in memory only.
    std::unordered_map<std::uint64_t, Entry> memory;  // The entries loaded or stored, by name.
    std::unordered_map<GLuint, Key> keys;             // The keys of the programs in use.
    std::unordered_multimap<std::uint64_t, Parked> parked;  // The programs not in use, by name.
    Counts counts;                                          // What load() and store() did.
    // Variant tracking outlives binary cache resets while the GL context remains current.
    std::unique_ptr<shader_variants::Context> variants;
};

// Returns the cache of the current GL context. Only the render thread touches it.
State& state() {
    static State s;

    return s;
}

// Returns GL's string `name`, or an empty string when the driver gives none.
std::string gl_string(GLenum name) {
    const GLubyte* s = glGetString(name);

    return s != nullptr ? reinterpret_cast<const char*>(s) : "";
}

// Removes the files of `root`'s driver folders that nobody used for kUnusedFor, and the folders
// left empty.
void prune(const std::filesystem::path& root) {
    std::error_code ec;
    const auto now = std::filesystem::file_time_type::clock::now();

    // Each subfolder of the root holds one driver's files.
    for (const auto& driver : std::filesystem::directory_iterator(root, ec)) {
        // Loose files at the root belong to no driver and are left alone.
        if (!driver.is_directory(ec)) {
            continue;
        }

        // A file not written or loaded for kUnusedFor is removed.
        for (const auto& file : std::filesystem::directory_iterator(driver.path(), ec)) {
            const auto written = file.last_write_time(ec);

            // A file whose time cannot be read is kept.
            if (!ec && now - written > kUnusedFor) {
                std::filesystem::remove(file.path(), ec);
            }
        }

        // A driver folder with nothing left in it goes too.
        if (std::filesystem::is_empty(driver.path(), ec)) {
            std::filesystem::remove(driver.path(), ec);
        }
    }
}

// Decides, once per context, whether programs are kept, and where.
void decide() {
    // The answer is kept until reset().
    if (state().decided) {
        return;
    }

    state().decided = true;
    state().on = false;
    const std::optional<std::string_view> chosen = env::value(env::Var::GlProgramCache);

    // The variable's "off" values turn the cache off.
    if (chosen && (*chosen == "off" || *chosen == "0" || *chosen == "none")) {
        log::verbose("OpenGL program cache: off (OPENRAC_GL_PROGRAM_CACHE)");
        return;
    }

    // The driver needs the three program-binary calls to keep programs at all.
    if (glGetProgramBinary == nullptr || glProgramBinary == nullptr
        || glProgramParameteri == nullptr) {
        return;
    }

    GLint formats = 0;

    glGetIntegerv(GL_NUM_PROGRAM_BINARY_FORMATS, &formats);

    // A driver can have the calls but offer no binary format.
    if (formats <= 0) {
        log::verbose("OpenGL program cache: the driver gives no program binaries");
        return;
    }

    state().on = true;
    const std::filesystem::path root = chosen && !chosen->empty() ? std::filesystem::path(*chosen)
                                                                  : cache_folder() / "gl_programs";
    // The driver as it names itself: a binary is its own, for this version of it.
    const std::string driver = gl_string(GL_VENDOR) + '\n' + gl_string(GL_RENDERER) + '\n'
                               + gl_string(GL_VERSION) + '\n'
                               + gl_string(GL_SHADING_LANGUAGE_VERSION);
    state().folder = root / std::format("{:016x}", fnv1a(driver, 0xCBF29CE484222325ull));
    prune(root);
    log::verbose("OpenGL program cache: {}", state().folder.string());
}

// Returns the path of the file kept under `name`.
std::filesystem::path file_of(std::uint64_t name) {
    return state().folder / std::format("{:016x}.bin", name);
}

// Returns the `T` stored at byte `at` of `bytes`, in the machine's order. The caller checks the
// size.
template <typename T>
T read_at(const std::vector<std::uint8_t>& bytes, std::size_t at) {
    T value;

    std::memcpy(&value, bytes.data() + at, sizeof value);
    return value;
}

// Returns the entry in `name`'s file, when the file is one whole save.
std::optional<Entry> read_file(std::uint64_t name) {
    std::ifstream in(file_of(name), std::ios::binary);

    // No file: nothing was kept for this program.
    if (!in) {
        return std::nullopt;
    }

    std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(in)), {});

    // A short file, or one of another kind, is not a save.
    if (bytes.size() < kHeader || std::memcmp(bytes.data(), kMagic.data(), kMagic.size()) != 0) {
        return std::nullopt;
    }

    Entry e;

    e.format = read_at<std::uint32_t>(bytes, 8);
    e.check = read_at<std::uint64_t>(bytes, 16);
    const auto length = read_at<std::uint64_t>(bytes, 24);
    const auto hash = read_at<std::uint64_t>(bytes, 32);

    // A length that does not match the bytes read means a half-written or cut-off file.
    if (length != bytes.size() - kHeader) {
        return std::nullopt;
    }

    e.binary.assign(bytes.begin() + kHeader, bytes.end());

    // A binary whose hash does not match was damaged; it is not handed to the driver.
    if (fnv1a(e.binary) != hash) {
        return std::nullopt;
    }

    return e;
}

// Saves `e` as `name`'s file, through a temporary file of this save's own renamed into place: a
// reader never sees half a file, and two programs saving one at once leave one whole save.
void write_file(std::uint64_t name, const Entry& e) {
    std::error_code ec;

    std::filesystem::create_directories(state().folder, ec);
    const std::filesystem::path path = file_of(name);

    const std::filesystem::path temporary =
        path.string()
        + std::format(".{}.tmp", std::chrono::steady_clock::now().time_since_epoch().count());
    {
        std::ofstream out(temporary, std::ios::binary | std::ios::trunc);

        // A temporary file that cannot be opened leaves the save undone.
        if (!out) {
            return;
        }

        std::array<std::uint8_t, kHeader> header{};
        const std::uint32_t format = e.format;
        const std::uint64_t length = e.binary.size();
        const std::uint64_t hash = fnv1a(e.binary);
        std::memcpy(header.data(), kMagic.data(), kMagic.size());
        std::memcpy(header.data() + 8, &format, 4);
        std::memcpy(header.data() + 16, &e.check, 8);
        std::memcpy(header.data() + 24, &length, 8);
        std::memcpy(header.data() + 32, &hash, 8);
        out.write(reinterpret_cast<const char*>(header.data()), header.size());
        out.write(
            reinterpret_cast<const char*>(e.binary.data()), static_cast<std::streamsize>(length)
        );

        // A failed write removes the temporary file and leaves any old save in place.
        if (!out) {
            out.close();
            std::filesystem::remove(temporary, ec);
            return;
        }
    }
    std::filesystem::rename(temporary, path, ec);

    // A rename that fails leaves the old save; the temporary file goes.
    if (ec) {
        std::filesystem::remove(temporary, ec);
    }
}

// Whether a uniform of GL type `type` is a sampler, whose value is a texture unit.
bool is_sampler(GLenum type) {
    // The GL headers number the sampler types in these runs: the plain ones, the arrays and
    // buffers, the integer ones, and the multisampled ones.
    return (type >= 0x8B5D && type <= 0x8B64) || (type >= 0x8DC0 && type <= 0x8DC5)
           || (type >= 0x8DC9 && type <= 0x8DD8) || (type >= 0x9108 && type <= 0x910D);
}

// Sets the uniform at `location` of the bound program to zero. False for a type no shader here
// uses.
bool clear_uniform(GLint location, GLenum type) {
    constexpr std::array<GLfloat, 16> kZero{};

    // The types' numbers are GL's own.
    switch (type) {
        case 0x1404:  // GL_INT
        case 0x8B56:  // GL_BOOL
            glUniform1i(location, 0);
            return true;
        case 0x1405:  // GL_UNSIGNED_INT
            glUniform1ui(location, 0);
            return true;
        case GL_FLOAT:
            glUniform1f(location, 0.0f);
            return true;
        case 0x8B50:  // GL_FLOAT_VEC2
            glUniform2f(location, 0.0f, 0.0f);
            return true;
        case 0x8B51:  // GL_FLOAT_VEC3
            glUniform3f(location, 0.0f, 0.0f, 0.0f);
            return true;
        case 0x8B52:  // GL_FLOAT_VEC4
            glUniform4fv(location, 1, kZero.data());
            return true;
        case 0x8B5C:  // GL_FLOAT_MAT4
            glUniformMatrix4fv(location, 1, GL_FALSE, kZero.data());
            return true;
        default:
            break;
    }

    // A sampler reads unit 0 in a new program.
    if (is_sampler(type)) {
        glUniform1i(location, 0);
        return true;
    }

    return false;
}

// Sets every element of the bound `program`'s uniform `index` to zero. False when it cannot.
bool clear_active_uniform(GLuint program, GLuint index) {
    std::array<GLchar, kUniformName> text{};
    GLsizei length = 0;
    GLint size = 0;
    GLenum type = 0;

    glGetActiveUniform(program, index, kUniformName, &length, &size, &type, text.data());

    // A name that fills the buffer may be cut short.
    if (length <= 0 || static_cast<std::size_t>(length) + 1 >= kUniformName) {
        return false;
    }

    // An array is named by its first element.
    const std::string name(text.data(), static_cast<std::size_t>(length));
    const std::string base = name.substr(0, name.rfind("[0]"));

    // Each element has a location of its own.
    for (GLint n = 0; n < size; ++n) {
        const std::string element = n == 0 ? name : std::format("{}[{}]", base, n);
        const GLint location = glGetUniformLocation(program, element.c_str());

        // A uniform block's member has no location: its value is in the buffer.
        if (location >= 0 && !clear_uniform(location, type)) {
            return false;
        }
    }

    return true;
}

// Puts `program`'s uniforms and block bindings back to zero, as linking leaves them (no shader
// here gives a uniform another start). False when one of them cannot be.
bool clear_uniforms(GLuint program) {
    // The calls are for this very program, not for the logical one a feature shader stands for.
    const shader_variants::ReplayScope native_programs;
    GLint previous = 0;
    GLint uniforms = 0;
    GLint blocks = 0;
    bool cleared = true;

    glGetIntegerv(kCurrentProgram, &previous);
    glGetProgramiv(program, kActiveUniforms, &uniforms);
    glGetProgramiv(program, kActiveUniformBlocks, &blocks);
    glUseProgram(program);

    // The first uniform that cannot be cleared ends it.
    for (GLint n = 0; cleared && n < uniforms; ++n) {
        cleared = clear_active_uniform(program, static_cast<GLuint>(n));
    }

    // A block reads binding point 0 in a new program.
    for (GLint n = 0; n < blocks; ++n) {
        glUniformBlockBinding(program, static_cast<GLuint>(n), 0);
    }

    glUseProgram(static_cast<GLuint>(previous));

    return cleared;
}

// Takes a parked program of `key`'s sources, or returns 0.
GLuint take_parked(const Key& key) {
    auto& parked = state().parked;
    const auto [first, last] = parked.equal_range(key.name);
    const auto found = std::ranges::find(first, last, key.check, [](const auto& entry) {
        return entry.second.check;
    });

    // Nothing of these sources is waiting.
    if (found == last) {
        return 0;
    }

    const GLuint program = found->second.program;

    parked.erase(found);
    state().keys[program] = key;
    ++state().counts.reused;

    return program;
}

}  // namespace

Key key(std::string_view vertex, std::string_view fragment) {
    // Each stage's length first, so that no two pairs of sources run together into one.
    const std::string lengths = std::format("{}:{}:", vertex.size(), fragment.size());
    Key k;

    k.name = fnv1a(fragment, fnv1a(vertex, fnv1a(lengths, 0xCBF29CE484222325ull)));
    k.check = fnv1a(fragment, fnv1a(vertex, fnv1a(lengths, 0x84222325CBF29CE4ull)));

    return k;
}

bool enabled() {
    decide();
    return state().on;
}

GLuint load(const Key& key) {
    // With the cache off there is never a binary to load.
    if (!enabled()) {
        return 0;
    }

    // One the last level let go of needs nothing of the driver.
    if (const GLuint parked = take_parked(key); parked != 0) {
        return parked;
    }

    auto found = state().memory.find(key.name);

    // A key not yet in memory is read from its file and kept there.
    if (found == state().memory.end()) {
        std::optional<Entry> saved = read_file(key.name);

        // No whole save on disk: the program is compiled.
        if (!saved) {
            return 0;
        }

        // Used: it stays past the pruning.
        std::error_code ec;

        std::filesystem::last_write_time(
            file_of(key.name), std::filesystem::file_time_type::clock::now(), ec
        );
        found = state().memory.emplace(key.name, std::move(*saved)).first;
    }

    const Entry& e = found->second;

    // Another program's binary, by a chance of the hash: this one is compiled, and kept over it.
    if (e.check != key.check) {
        return 0;
    }

    const GLuint program = glCreateProgram();

    glProgramBinary(program, e.format, e.binary.data(), static_cast<GLsizei>(e.binary.size()));
    GLint ok = 0;

    glGetProgramiv(program, GL_LINK_STATUS, &ok);

    // A refused binary is forgotten in memory and on disk, and its GL errors cleared.
    if (ok == 0) {
        // Refused: a format the driver no longer takes is an error of GL's, which goes with it.
        glDeleteProgram(program);

        // The loop ends once the driver has no error queued.
        while (glGetError() != GL_NO_ERROR) {
        }

        state().memory.erase(found);
        std::error_code ec;

        std::filesystem::remove(file_of(key.name), ec);
        ++state().counts.refused;
        return 0;
    }

    ++state().counts.loaded;
    state().keys[program] = key;

    return program;
}

bool park(GLuint program) {
    auto& s = state();
    const auto found = s.keys.find(program);

    // A program this cache did not make is its owner's to delete.
    if (found == s.keys.end()) {
        return false;
    }

    const Key key = found->second;

    s.keys.erase(found);

    // Without the uniform query a kept program would start with the last level's values.
    if (s.parked.size() >= kMostParked || glGetActiveUniform == nullptr
        || !clear_uniforms(program)) {
        return false;
    }

    s.parked.emplace(key.name, Parked{key.check, program});

    return true;
}

void prepare(GLuint program) {
    // The hint only matters when binaries are kept.
    if (enabled()) {
        glProgramParameteri(program, GL_PROGRAM_BINARY_RETRIEVABLE_HINT, GL_TRUE);
    }
}

void store(const Key& key, GLuint program) {
    // With the cache off nothing is stored.
    if (!enabled()) {
        return;
    }

    state().keys[program] = key;
    GLint length = 0;

    glGetProgramiv(program, GL_PROGRAM_BINARY_LENGTH, &length);

    // A driver that gives no binary for this program leaves nothing to store.
    if (length <= 0) {
        return;
    }

    Entry e;

    e.check = key.check;
    e.binary.resize(static_cast<std::size_t>(length));
    GLsizei written = 0;

    glGetProgramBinary(program, length, &written, &e.format, e.binary.data());

    // Nothing written means there is nothing to keep.
    if (written <= 0) {
        return;
    }

    e.binary.resize(static_cast<std::size_t>(written));
    write_file(key.name, e);
    state().memory[key.name] = std::move(e);
    ++state().counts.compiled;
}

Counts counts() {
    return state().counts;
}

void reset() {
    auto variants = std::move(state().variants);

    state() = State{};
    state().variants = std::move(variants);
}

shader_variants::Context& variant_context() {
    // The cache state owns the registry; callbacks borrow it only on the rendering thread.
    if (!state().variants) {
        state().variants = std::make_unique<shader_variants::Context>();
    }

    return *state().variants;
}

std::vector<std::vector<int>> feature_sets(const Key& key, std::size_t modes) {
    decide();

    // A driver without program binaries never writes a feature manifest.
    if (!state().on) {
        return {};
    }

    constexpr std::uintmax_t kManifestBytes =
        std::uintmax_t{64} * 1024;  // Bounds untrusted cache input.
    const auto path = file_of(key.name).string() + ".variants";
    std::error_code error;
    const auto bytes = std::filesystem::file_size(path, error);

    // Missing or oversized manifests do not affect shader correctness.
    if (error || bytes > kManifestBytes) {
        return {};
    }

    std::ifstream file(path);
    std::uint64_t check = 0;
    std::size_t count = 0;
    std::size_t width = 0;

    // The source check and width reject collisions and incompatible feature layouts.
    if (!(file >> check >> width >> count) || check != key.check || width != modes
        || count > kMostFeatureSets) {
        return {};
    }

    std::vector<std::vector<int>> sets(count, std::vector<int>(modes));

    // A truncated or malformed set is discarded with the rest of this optional manifest.
    for (auto& set : sets) {
        // Each set holds one value per mode.
        for (int& value : set) {
            // A value that does not parse, or a file that ends early, drops the whole manifest.
            if (!(file >> value)) {
                return {};
            }
        }
    }

    return sets;
}

void note_feature_set(const Key& key, const std::vector<int>& values) {
    auto sets = feature_sets(key, values.size());

    // Disabled caches and repeated observations need no disk write.
    if (!state().on || std::ranges::find(sets, values) != sets.end()) {
        return;
    }

    // The least recent retained combination gives way to the newly observed one.
    if (sets.size() == kMostFeatureSets) {
        sets.erase(sets.begin());
    }

    sets.push_back(values);
    std::error_code error;

    std::filesystem::create_directories(state().folder, error);

    // A read-only cache does not prevent an exact variant from drawing.
    if (error) {
        return;
    }

    std::ofstream file(file_of(key.name).string() + ".variants", std::ios::trunc);

    file << key.check << ' ' << values.size() << ' ' << sets.size() << '\n';

    // Each row is one exact key; incomplete writes are rejected by feature_sets.
    for (const auto& set : sets) {
        // One value per mode, space-separated.
        for (const int value : set) {
            file << value << ' ';
        }

        file << '\n';
    }

    // Shader compilation remains usable when the optional cache cannot be saved.
    if (!file) {
        log::verbose("OpenGL feature manifest: cannot save observed variants");
    }
}

}  // namespace openrac::renderer::program_cache
