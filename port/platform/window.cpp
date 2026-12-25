// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The window and SDL that window.h declares: SDL's start, the choice of graphics card, the Vulkan
// window, display modes, swap intervals, HDR and low latency.
//
// Sources for the (documented) facts: NVIDIA's and AMD's notes on the exported symbols that ask for
// the fast card, and Linux's sysfs pages for /sys/class/drm.

#include "platform/window.h"

#include <algorithm>
#include <cctype>
#include <cinttypes>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <format>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>

#include "common/env.h"
#include "common/log.h"
#include "platform/display_hdr.h"
#include "platform/gpu_driver.h"
#include "platform/opengl_context.h"
#include "polaris/backends/vulkan/vk.h"
#include "polaris/gpu/device.h"
#if defined(__APPLE__)
#include <mach-o/dyld.h>
#endif

namespace openrac::platform {
namespace {

// set_vulkan_setup's: who makes the next Vulkan context's instance and device. Set through the
// mod host's C table, which carries no pointer, and read by Window::open_vulkan.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): see above (11.4)
VulkanSetup g_vulkan_setup;

// SDL's id of a display counted from 1 as displays() lists them; 0 when there is no such display.
SDL_DisplayID display_id(int display) {
    int count = 0;
    SDL_DisplayID* ids = SDL_GetDisplays(&count);
    SDL_DisplayID id = 0;

    // A display past the list, or none asked for, is 0: SDL's choice.
    if (ids != nullptr && display >= 1 && display <= count) {
        id = ids[display - 1];
    }

    SDL_free(ids);

    return id;
}

}  // namespace

#if defined(_WIN32)
// A laptop with two graphics cards runs a program on the slow one unless the program exports these:
// NVIDIA's Optimus and AMD's switchable graphics drivers look for them in the executable (their
// public developer notes; OpenGOAL exports the same two, game/main.cpp).
extern "C" {
__declspec(dllexport) unsigned long NvOptimusEnablement = 0x00000001;
__declspec(dllexport) int AmdPowerXpressRequestHighPerformance = 1;
}
#endif

#if defined(__linux__) || defined(__FreeBSD__)
namespace {

// Closes a sysfs file when its owner lets it go.
struct FileCloser {
    // Closes `file`.
    void operator()(std::FILE* file) const {
        // NOLINTNEXTLINE(cppcoreguidelines-owning-memory): SysFile's unique_ptr owns `file`
        std::fclose(file);
    }
};

// A sysfs file open for reading, closed when its owner goes.
using SysFile = std::unique_ptr<std::FILE, FileCloser>;

// One card under /sys/class/drm, as read from its files.
struct GpuCard {
    int index = 0;                 // N of /sys/class/drm/cardN.
    bool boot_vga = false;         // True for the card the firmware started the display on.
    std::uint64_t vram_bytes = 0;  // Its memory; 0 when the driver does not say.
    std::string pci_id;            // Its PCI id, as uevent gives it; empty when not read.
};

// Opens `path` for reading; null when it cannot be opened.
SysFile open_sys_file(const std::string& path) {
    // NOLINTNEXTLINE(cppcoreguidelines-owning-memory): SysFile's unique_ptr takes the file
    return SysFile(std::fopen(path.c_str(), "r"));
}

// Whether `device`'s boot_vga file says 1: the card the firmware started the display on. A
// missing file, or one that does not read as a number, says not.
bool read_boot_vga(const std::string& device) {
    const SysFile file = open_sys_file(device + "/boot_vga");

    // No file: not the primary card.
    if (!file) {
        return false;
    }

    int val = 0;

    // A file that does not read as a number leaves the card not primary.
    return std::fscanf(file.get(), "%d", &val) == 1 && val == 1;
}

// The bytes of memory `device`'s mem_info_vram_total gives. Only some drivers (amdgpu) have this
// file; a card without it, or one that does not read as a number, counts 0.
std::uint64_t read_vram_bytes(const std::string& device) {
    const SysFile file = open_sys_file(device + "/mem_info_vram_total");

    // No file: the size is not known.
    if (!file) {
        return 0;
    }

    std::uint64_t vram = 0;

    // A file that does not read as a number leaves the size 0.
    if (std::fscanf(file.get(), "%" SCNu64, &vram) != 1) {
        return 0;
    }

    return vram;
}

// The PCI id `device`'s uevent gives (DRI_PRIME's way to name one card); empty when it has none.
std::string read_pci_id(const std::string& device) {
    const SysFile file = open_sys_file(device + "/uevent");

    // No file: no id.
    if (!file) {
        return {};
    }

    char line[256];

    // uevent is KEY=value lines; the search ends at PCI_ID.
    while (std::fgets(line, sizeof(line), file.get()) != nullptr) {
        // "PCI_ID=" is 7 characters; the id follows it.
        if (std::strncmp(line, "PCI_ID=", 7) != 0) {
            continue;
        }

        std::string id = line + 7;

        // The id ends at the line's end.
        while (!id.empty() && (id.back() == '\n' || id.back() == '\r')) {
            id.pop_back();
        }

        return id;
    }

    return {};
}

// The cards under /sys/class/drm, read from their files. The first eight card numbers are looked
// at; a number with no device is skipped, and a gap does not end the search.
std::vector<GpuCard> find_gpu_cards() {
    std::error_code none;
    std::vector<GpuCard> cards;

    // Each card number in turn.
    for (int i = 0; i < 8; ++i) {
        const std::string dev_path = std::format("/sys/class/drm/card{}/device", i);

        // A card number with no device is skipped.
        if (!std::filesystem::exists(dev_path, none)) {
            continue;
        }

        GpuCard card;

        card.index = i;
        card.boot_vga = read_boot_vga(dev_path);
        card.vram_bytes = read_vram_bytes(dev_path);
        card.pci_id = read_pci_id(dev_path);
        cards.push_back(std::move(card));
    }

    return cards;
}

// Chooses among two or more `cards`: keeps the system's choice when the card the firmware started
// with is the discrete one, or names the one with clearly more memory in DRI_PRIME. Returns true
// when it decided, false to leave the choice to Mesa's default offload.
bool choose_gpu_card(const std::vector<GpuCard>& cards) {
    const auto* boot_card = &cards[0];
    const auto* best_card = &cards[0];

    // The primary card is the one the firmware started with, the best the one with the most
    // memory.
    for (const auto& c : cards) {
        // The card marked boot_vga is the primary one.
        if (c.boot_vga) {
            boot_card = &c;
        }

        // Ties keep the first card.
        if (c.vram_bytes > best_card->vram_bytes) {
            best_card = &c;
        }
    }

    // If primary boot GPU is already discrete (>= 1 GB VRAM and greatest VRAM),
    // keep default: setting DRI_PRIME=1 would force the secondary (integrated) GPU.
    if (boot_card == best_card && boot_card->vram_bytes >= (1024ull * 1024 * 1024)) {
        log::info(
            "graphics card: primary GPU is discrete (card{}, {:.1f} GB VRAM); keeping default",
            boot_card->index,
            static_cast<double>(boot_card->vram_bytes) / (1024.0 * 1024.0 * 1024.0)
        );
        return true;
    }

    // Only another card with more memory than the primary one is chosen.
    if (best_card == boot_card || best_card->vram_bytes <= boot_card->vram_bytes) {
        return false;
    }

    // DRI_PRIME takes a card's PCI id, or 1 for "the other card" when the id could not be read.
    if (!best_card->pci_id.empty()) {
        setenv("DRI_PRIME", best_card->pci_id.c_str(), 0);
    } else {
        setenv("DRI_PRIME", "1", 0);
    }

    log::info(
        "graphics card: preferring secondary discrete GPU (card{}, {:.1f} GB VRAM)",
        best_card->index,
        static_cast<double>(best_card->vram_bytes) / (1024.0 * 1024.0 * 1024.0)
    );

    return true;
}

}  // namespace
#endif

void prefer_discrete_gpu() {
#if defined(__linux__) || defined(__FreeBSD__)
    // OPENRAC_GPU=integrated leaves the system's choice of card.
    if (env::value(env::Var::Gpu) == "integrated") {
        log::info("graphics card: the system's default (OPENRAC_GPU=integrated)");
        return;
    }

    // NVIDIA's driver beside an integrated card (PRIME render offload), when it is there.
    std::error_code none;

    // The file is there only while NVIDIA's kernel driver is loaded.
    if (std::filesystem::exists("/proc/driver/nvidia/version", none)) {
        setenv("__NV_PRIME_RENDER_OFFLOAD", "1", 0);
        setenv("__VK_LAYER_NV_optimus", "NVIDIA_only", 0);
        return;
    }

    // If DRI_PRIME is already configured by the user, leave it untouched.
    if (env::system_variable("DRI_PRIME").has_value()) {
        return;
    }

    // Inspect available DRM cards to choose the best GPU intelligently.
    // On multi-GPU systems (e.g. desktop with iGPU + dedicated PCIe GPU), setting DRI_PRIME=1
    // tells Mesa to offload to the SECONDARY card. If the desktop booted with the discrete GPU
    // as primary (boot_vga == 1), DRI_PRIME=1 would erroneously demote the game to the slow iGPU.
    const std::vector<GpuCard> cards = find_gpu_cards();

    // With one card there is nothing to choose.
    if (cards.size() > 1 && choose_gpu_card(cards)) {
        return;
    }

    // Default fallback: Mesa PRIME offload
    setenv("DRI_PRIME", "1", 0);
#endif
}

std::vector<DisplayInfo> displays() {
    std::vector<DisplayInfo> list;
    int count = 0;
    SDL_DisplayID* ids = SDL_GetDisplays(&count);

    // SDL lists nothing when the video subsystem is not up.
    for (int i = 0; ids != nullptr && i < count; ++i) {
        DisplayInfo info;

        // A display with no name keeps an empty one.
        if (const char* name = SDL_GetDisplayName(ids[i])) {
            info.name = name;
        }

        // A display with no desktop mode keeps a size and rate of 0.
        if (const SDL_DisplayMode* mode = SDL_GetDesktopDisplayMode(ids[i])) {
            info.width = mode->w;
            info.height = mode->h;
            info.refresh_rate = mode->refresh_rate;
        }

        list.push_back(std::move(info));
    }

    SDL_free(ids);

    return list;
}

#if defined(__APPLE__) && !defined(OPENRAC_IOS)
// Has the menu bar show `name` for a program not started from its bundle (macos_app.mm).
void macos_set_app_name(const char* name);
#else
// No menu bar of the program's own outside macOS.
void install_app_menus(bool) {}
#endif

void set_app_metadata(const char* name, const char* id) {
    SDL_SetAppMetadata(name, nullptr, id);

    // SDL_HINT_APP_ID is what Wayland reads; a null id leaves SDL's.
    if (id != nullptr) {
        SDL_SetHint(SDL_HINT_APP_ID, id);
    }

    // SDL_HINT_APP_NAME is the name SDL gives the system for the program; a null name leaves SDL's.
    if (name != nullptr) {
        SDL_SetHint(SDL_HINT_APP_NAME, name);
    }
#if defined(__APPLE__) && !defined(OPENRAC_IOS)
    // Outside its bundle the menu bar would show the program file's name (openrac-rac1-pal).
    macos_set_app_name("OpenRAC");
#endif
}

Platform::Platform(unsigned subsystems) {
    SDL_InitFlags flags = 0;

    // Each subsystem asked for is started, with the hints it reads set first.
    if ((subsystems & kVideo) != 0) {
        flags |= SDL_INIT_VIDEO;
#if defined(OPENRAC_IOS)
        SDL_SetHint(SDL_HINT_ORIENTATIONS, "LandscapeLeft LandscapeRight");
#endif
#if defined(__linux__) || defined(__FreeBSD__)
        // On Wayland, allow tearing / immediate presentation when vsync is disabled.
        SDL_SetHint("SDL_VIDEO_WAYLAND_ALLOW_TEARING", "1");
#endif
        // The game goes on while another window has the focus: a full-screen window stays up
        // instead of minimising (SDL's default on Windows), so it can stay on one display while
        // the player uses another.
        SDL_SetHint(SDL_HINT_VIDEO_MINIMIZE_ON_FOCUS_LOSS, "0");
    }

    // Gamepads are started, and read while another window has the focus.
    if ((subsystems & kGamepad) != 0) {
        flags |= SDL_INIT_GAMEPAD;
        // ...and the controller still plays it. The keyboard counts only while the window has the
        // focus (Input::update), so typing elsewhere never moves Ratchet.
        SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
#if defined(OPENRAC_IOS)
        // UIKit's GameController backend handles paired controllers without scanning Bluetooth.
        SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI, "0");
#elif !defined(__ANDROID__)
        // A Steam Controller (2015 or 2026) is read by SDL's own driver, so it plays a game started
        // outside Steam as a gamepad. An SDL_JOYSTICK_HIDAPI_STEAM=0 in the environment still wins.
        SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI_STEAM, "1");
#endif
    }

    // Audio needs no hints of its own.
    if ((subsystems & kAudio) != 0) {
        flags |= SDL_INIT_AUDIO;
    }

    // The captured mouse as the hardware moves it (docs/port/KEYBOARD_MOUSE.md): the device's own
    // counts, with no pointer acceleration or speed of the system's on them (Windows' raw input,
    // X11's raw XInput2 values, Wayland's unaccelerated motion). These are SDL's defaults, said
    // here so that they stay; an SDL_MOUSE_RELATIVE_* in the environment still wins.
    SDL_SetHint(SDL_HINT_MOUSE_RELATIVE_SYSTEM_SCALE, "0");
    SDL_SetHint(SDL_HINT_MOUSE_RELATIVE_SPEED_SCALE, "1");
    m_ok = SDL_Init(flags);

    // `m_error` says why; ok() reports it.
    if (!m_ok) {
        m_error = std::format("SDL could not start: {}", SDL_GetError());
    }
}

Platform::~Platform() {
    SDL_Quit();
}

void Platform::use_offscreen_video() {
    SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "offscreen");
}

bool Platform::display_available() {
#if defined(__linux__) || defined(__FreeBSD__)
    const std::optional<std::string> x11 = env::system_variable("DISPLAY");
    const std::optional<std::string> wayland = env::system_variable("WAYLAND_DISPLAY");

    return (x11 && !x11->empty()) || (wayland && !wayland->empty());
#else
    return true;
#endif
}

GraphicsApi chosen_graphics() {
    const std::string_view asked = env::value(env::Var::GlApi).value_or("");

    // Nobody chose.
    if (asked.empty()) {
        return GraphicsApi::Automatic;
    }

    // Metal is Vulkan through MoltenVK.
    if (asked == "vulkan" || asked == "metal") {
        return GraphicsApi::Vulkan;
    }

    // OpenGlContext tells the two apart.
    if (asked == "desktop" || asked == "es") {
        return GraphicsApi::OpenGl;
    }

    log::warn("OPENRAC_GL_API={}: not vulkan, desktop or es, ignored", asked);

    return GraphicsApi::Automatic;
}

void Window::set_icon(const unsigned char* rgba, int width, int height) {
    // SDL_CreateSurfaceFrom takes a non-const pointer; the icon's surface only reads the pixels.
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-const-cast): see above (10.4)
    auto* pixels = const_cast<unsigned char*>(rgba);

    SDL_Surface* surface =
        SDL_CreateSurfaceFrom(width, height, SDL_PIXELFORMAT_RGBA32, pixels, width * 4);

    // SDL could not wrap the pixels: the window keeps its icon.
    if (surface == nullptr) {
        return;
    }

    SDL_SetWindowIcon(m_window, surface);
    SDL_DestroySurface(surface);
}

#if defined(__APPLE__)
namespace {

// The folder of the running program, links resolved (<build>/openrac-rac1-pal is a link into its
// application bundle).
std::filesystem::path program_folder() {
    std::uint32_t size = 0;

    _NSGetExecutablePath(nullptr, &size);
    std::string path(size, '\0');

    // The first call gives the size; the second fills the path, and fails only when it does not
    // fit.
    if (size == 0 || _NSGetExecutablePath(path.data(), &size) != 0) {
        return {};
    }

    path.resize(std::strlen(path.c_str()));
    std::error_code ec;
    const std::filesystem::path real = std::filesystem::canonical(path, ec);

    return ec ? std::filesystem::path(path).parent_path() : real.parent_path();
}

// macOS has no Vulkan of its own: it is MoltenVK, Vulkan on Metal. SDL is given the library by
// its full path (a bare name is not looked for in Homebrew's or the bundle's folders), and volk
// takes its vkGetInstanceProcAddr from SDL, so that the window's surface and the renderer use the
// same one. In order: OPENRAC_VULKAN_LIBRARY; MoltenVK in the application bundle
// (Contents/Frameworks, cmake/MacApp.cmake), what a player has; a Vulkan loader installed with
// Homebrew or the Vulkan SDK (it has the validation layer, so it comes first when that is asked
// for); MoltenVK installed there; SDL's own search.
bool load_vulkan_library(bool validation, std::string& error) {
    std::vector<std::string> paths;
    const std::string_view library = env::value(env::Var::VulkanLibrary).value_or("");

    // OPENRAC_VULKAN_LIBRARY comes first of all.
    if (!library.empty()) {
        paths.emplace_back(library);
    }
#if defined(OPENRAC_IOS)
    const std::string bundled =
        (program_folder() / "Frameworks/MoltenVK.framework/MoltenVK").string();
#else
    const std::string bundled =
        (program_folder().parent_path() / "Frameworks" / "libMoltenVK.dylib").string();
#endif
    std::vector<std::string> folders;
    const std::string sdk = env::system_variable("VULKAN_SDK").value_or("");

    // The Vulkan SDK's own folder comes before Homebrew's.
    if (!sdk.empty()) {
        folders.push_back(sdk + "/lib");
    }

    folders.insert(folders.end(), {"/opt/homebrew/lib", "/usr/local/lib"});

    // Without validation the bundle's MoltenVK comes before any loader.
    if (!validation) {
        paths.push_back(bundled);
    }

    // A Vulkan loader from each folder.
    for (const std::string& folder : folders) {
        paths.push_back(folder + "/libvulkan.1.dylib");
    }

    // With validation a loader comes first, as it has the validation layer.
    if (validation) {
        paths.push_back(bundled);
    }

    // MoltenVK on its own from each folder, after the loaders.
    for (const std::string& folder : folders) {
        paths.push_back(folder + "/libMoltenVK.dylib");
    }

    std::string tried;

    // The first that loads wins; the reasons the rest failed are kept for the error.
    for (const std::string& path : paths) {
        std::error_code ec;

        // OPENRAC_VULKAN_LIBRARY may be a bare name, for the system's own search.
        if (path.find('/') != std::string::npos && !std::filesystem::exists(path, ec)) {
            continue;
        }

        // A file that is not a Vulkan library fails here; the next is tried.
        if (SDL_Vulkan_LoadLibrary(path.c_str())) {
            log::info("vulkan: {}", path);
            return true;
        }

        tried += std::format("{}{}: {}", tried.empty() ? "" : "; ", path, SDL_GetError());
    }

    // SDL's own search, last.
    if (SDL_Vulkan_LoadLibrary(nullptr)) {
        return true;
    }

    error = tried.empty() ? "no MoltenVK or Vulkan loader found (the game's bundle carries none; "
                            "brew install molten-vk)"
                          : std::format("no Vulkan library could be opened ({})", tried);

    return false;
}

}  // namespace
#endif

namespace {

// The window flags for a Vulkan window as `config` asks.
SDL_WindowFlags vulkan_window_flags(const WindowConfig& config) {
    // A hidden window (the headless checks) draws without a screen to show it on.
    SDL_WindowFlags flags =
        SDL_WINDOW_HIGH_PIXEL_DENSITY | (config.hidden ? SDL_WINDOW_HIDDEN : SDL_WINDOW_VULKAN);
#if defined(__APPLE__)
    // On macOS SDL opens OpenGL for a window without a graphics flag, which macOS 27 no longer
    // has: a hidden window is a Vulkan one as well.
    flags |= SDL_WINDOW_VULKAN;
#endif
    // A resizable window can be sized by the player.
    if (config.resizable) {
        flags |= SDL_WINDOW_RESIZABLE;
    }
#if defined(__ANDROID__)
    flags |= SDL_WINDOW_FULLSCREEN;
#endif

    return flags;
}

// The renderer's start for `window` as `config` asks. `sdl_library` is true when the window had
// SDL load the Vulkan library, whose vkGetInstanceProcAddr the renderer then shares.
vk::Config vulkan_config(const WindowConfig& config, SDL_Window* window, bool sdl_library) {
    vk::Config vk;

    vk.window = config.hidden ? nullptr : window;
    SDL_GetWindowSizeInPixels(window, &vk.width, &vk.height);
    vk.vsync = config.vsync;
    vk.get_instance_proc_addr = custom_vulkan_get_instance_proc_addr();

    // Without the player's driver, the renderer takes the function SDL loaded, so both use one
    // library.
    if (vk.get_instance_proc_addr == nullptr && sdl_library) {
        vk.get_instance_proc_addr = reinterpret_cast<void*>(SDL_Vulkan_GetVkGetInstanceProcAddr());
    }

    vk.setup =
        {g_vulkan_setup.user,
         g_vulkan_setup.create_instance,
         g_vulkan_setup.physical_device,
         g_vulkan_setup.create_device};
    vk.validation = config.debug_context;
    vk.compile_missing_shaders = config.compile_missing_shaders;
    vk.gpu_breadcrumbs = config.gpu_breadcrumbs;
#if defined(__APPLE__)
    // Keep live HDR switching available when MoltenVK exposes HDR colour spaces.
    vk.hdr_colour_spaces = true;
#else
    vk.hdr_colour_spaces = config.hdr;
#endif
    // A mod-provided device factory keeps the thread it was registered on.
    if (vk.setup.create_device == nullptr && vk.setup.physical_device == nullptr) {
        vk.device_work = config.vulkan_device_work;
    }

    return vk;
}

}  // namespace

bool Window::open_vulkan(const WindowConfig& config, std::string& error) {
#if defined(__APPLE__)
    // A driver the player chose (gpu_driver.h) brings its own vkGetInstanceProcAddr; otherwise SDL
    // loads MoltenVK or a loader.
    if (custom_vulkan_get_instance_proc_addr() == nullptr) {
        const bool validation = config.debug_context || env::flag(env::Var::VulkanValidation);

        // No Vulkan library: open() reports `error`.
        if (!load_vulkan_library(validation, error)) {
            return false;
        }

        m_vulkan_library = true;
    }
#endif
    // What this window loaded is let go again when Vulkan cannot be had.
    const auto fail = [this] {
        // Only a library this window loaded is unloaded.
        if (m_vulkan_library) {
            SDL_Vulkan_UnloadLibrary();
            m_vulkan_library = false;
        }
    };
    const SDL_WindowFlags flags = vulkan_window_flags(config);

    m_window = SDL_CreateWindow(config.title.c_str(), config.width, config.height, flags);

    // No window: nothing else was made, but the library is let go.
    if (m_window == nullptr) {
        error = std::format("no window for Vulkan: {}", SDL_GetError());
        fail();
        return false;
    }

    const vk::Config vk = vulkan_config(config, m_window, m_vulkan_library);

    // The renderer could not start on this device: the window goes too.
    if (!vk::open(vk, error)) {
        SDL_DestroyWindow(m_window);
        m_window = nullptr;
        fail();
        return false;
    }

    m_vulkan = true;
    take_device();

    return true;
}

bool Window::open_opengl(const WindowConfig& config, std::string& error) {
    m_opengl = OpenGlContext::open(config, error);

    // Why is in `error`.
    if (m_opengl == nullptr) {
        return false;
    }

    m_window = m_opengl->window();
    take_device();

    return true;
}

void Window::take_device() {
    const renderer::gpu::DeviceInfo device = renderer::gpu::device_info();

    m_device_name = device.name;
    log::info("graphics: {} ({}), {}", device.name, device.driver, device.api);
    log::header(
        std::format(
            "graphics  {} ({}), {}, {}",
            device.name,
            device.driver,
            device.api,
            device.software ? "SOFTWARE" : "hardware"
        ),
        false
    );
}

namespace {

// Whether an OpenGL driver takes the screen over from the desktop, the monitor dark meanwhile.
#if defined(_WIN32)
constexpr bool kDriverTakesScreen = true;
#else
constexpr bool kDriverTakesScreen = false;
#endif

}  // namespace

bool Window::cover_desktop() {
    SDL_Rect display{};
    SDL_Point size{};

    // Without the display's place or the window's size there is nothing to cover or go back to.
    if (!SDL_GetDisplayBounds(SDL_GetDisplayForWindow(m_window), &display)
        || !SDL_GetWindowSize(m_window, &size.x, &size.y)) {
        return false;
    }

    m_windowed_size = size;
    m_covers_desktop = SDL_SetWindowBordered(m_window, false)
                       && SDL_SetWindowPosition(m_window, display.x, display.y)
                       && SDL_SetWindowSize(m_window, display.w, display.h + 1);
    SDL_SyncWindow(m_window);

    return m_covers_desktop;
}

bool Window::take_screen() {
    // Only a window that covers the desktop has the screen left to take.
    if (!m_covers_desktop) {
        return false;
    }

    m_covers_desktop = false;

    return set_display_mode(DisplayMode::Borderless);
}

void Window::restore_windowed() {
    // The window never covered the desktop, or has its size back already.
    if (!m_windowed_size) {
        return;
    }

    SDL_SetWindowBordered(m_window, true);
    SDL_SetWindowSize(m_window, m_windowed_size->x, m_windowed_size->y);
    SDL_SetWindowPosition(m_window, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);
    m_windowed_size.reset();
}

void Window::place(const WindowConfig& config) {
    // A window asked for on a given display is centred there; a full-screen one moves in
    // set_display_mode.
    if (config.display > 0 && config.mode == DisplayMode::Windowed) {
        // A display past the list leaves the window where SDL put it.
        if (const SDL_DisplayID id = display_id(config.display)) {
            SDL_SetWindowPosition(
                m_window,
                static_cast<int>(SDL_WINDOWPOS_CENTERED_DISPLAY(id)),
                static_cast<int>(SDL_WINDOWPOS_CENTERED_DISPLAY(id))
            );
        }
    }

    // The window opens windowed and is then made full screen, on the display asked for.
    if (config.mode != DisplayMode::Windowed) {
        // Only Windows' OpenGL drivers take the screen over from the desktop.
        m_covers_desktop = kDriverTakesScreen && config.keep_desktop && m_opengl != nullptr;
        set_display_mode(config.mode, config.display);
    }
}

namespace {

// Without graphics there is no game to show: puts the reason in `error`, and in a message box too,
// since a player starting from the launcher sees no console.
void report_no_graphics(const WindowConfig& config, const std::string& why, std::string& error) {
#if defined(__APPLE__)
    error = std::format("Metal renderer could not start: {}", why);
#else
    error = std::format(
        "The graphics could not start: {}. OpenRAC draws with Vulkan 1.1 or OpenGL {}; update the "
        "graphics driver, or check that the graphics card supports one of them.",
        why,
#if defined(__ANDROID__)
        "ES 3.2"
#else
        "4.1"
#endif
    );
#endif

    // A hidden window is a headless check with no one to read a box.
    if (!config.hidden) {
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "OpenRAC", error.c_str(), nullptr);
    }
}

}  // namespace

std::unique_ptr<Window> Window::open(const WindowConfig& config, std::string& error) {
    std::unique_ptr<Window> window(new Window());
    std::string why;
    bool opened = config.graphics != GraphicsApi::OpenGl && window->open_vulkan(config, why);

    // With a choice, Vulkan on the CPU is as good as none: the graphics card may be too old for it
    // and still have OpenGL.
    if (opened && config.graphics == GraphicsApi::Automatic && vk::software()
        && config.software == SoftwareRenderer::Refuse) {
        why = "only the CPU draws with Vulkan";
        opened = false;
    }

    // It is asked for, or all that is left.
    if (!opened && config.graphics != GraphicsApi::Vulkan) {
        std::string opengl_why;

        // Automatic says why it is not Vulkan.
        if (!why.empty()) {
            log::warn("graphics: Vulkan could not be used ({}); trying OpenGL", why);
        }

        window.reset(new Window());
        opened = window->open_opengl(config, opengl_why);
        why += (why.empty() || opened ? "" : "; ") + opengl_why;
    }

    // Neither will do.
    if (!opened) {
        report_no_graphics(config, why, error);
        return nullptr;
    }

    // A device that draws on the CPU is refused unless the player allowed it.
    if (renderer::gpu::device_info().software && !window->accept_software(config, error)) {
        return nullptr;
    }

    window->place(config);

    return window;
}

bool Window::accept_software(const WindowConfig& config, std::string& error) const {
    // A device that is the CPU runs a level at a few frames a second; the player is told why.
    const std::string what = std::format(
        "The game is being drawn on the CPU by a software rasteriser ({}), not by a graphics "
        "card: it "
        "would run at a few frames a second. Install or update the graphics driver; on a "
        "machine with two "
        "graphics cards, check that the program is allowed the fast one. "
        "(OPENRAC_SOFTWARE_GL=1 in the "
        "environment runs it anyway.)",
        m_device_name
    );

    // Refused: no window, the reason in the log and a message box. Allowed: a warning in the
    // log.
    if (config.software == SoftwareRenderer::Refuse) {
        error = what;
        log::error("{}", what);

        // A hidden window is a headless check with no one to read a box.
        if (!config.hidden) {
            SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "OpenRAC", what.c_str(), m_window);
        }

        return false;
    }

    log::warn("{}", what);

    return true;
}

Window::~Window() {
    close_graphics();

    // A window that failed to open has none to destroy.
    if (m_window != nullptr) {
        SDL_DestroyWindow(m_window);
    }

    // Only a library this window loaded is unloaded.
    if (m_vulkan_library) {
        SDL_Vulkan_UnloadLibrary();
    }
}

void Window::close_graphics() {
    // The Vulkan backend is closed once, here or by the destructor.
    if (m_vulkan) {
        vk::close();
        m_vulkan = false;
    }

    // The window is the context's.
    if (m_opengl != nullptr) {
        m_opengl.reset();
        m_window = nullptr;
    }
}

bool Window::set_display_mode(DisplayMode mode, int display) {
    bool ok = true;
#if defined(__ANDROID__)
    // No windows on Android: the game always covers the screen, without the system's bars.
    mode = DisplayMode::Borderless;
#endif
    // Onto the display asked for first: fullscreen covers the display the window is on.
    if (const SDL_DisplayID wanted = display_id(display);
        wanted != 0 && mode != DisplayMode::Windowed
        && wanted != SDL_GetDisplayForWindow(m_window)) {
        // A full-screen window cannot move to another display; it is made windowed first.
        if (m_mode != DisplayMode::Windowed) {
            SDL_SetWindowFullscreen(m_window, false);
            SDL_SyncWindow(m_window);
        }

        SDL_SetWindowPosition(
            m_window,
            static_cast<int>(SDL_WINDOWPOS_CENTERED_DISPLAY(wanted)),
            static_cast<int>(SDL_WINDOWPOS_CENTERED_DISPLAY(wanted))
        );
        SDL_SyncWindow(m_window);
    }

    // Windowed leaves full screen; borderless covers the display the window is now on.
    switch (mode) {
        case DisplayMode::Windowed:
            ok = SDL_SetWindowFullscreen(m_window, false);
            restore_windowed();
            break;
        case DisplayMode::Borderless:
            // The desktop keeps the screen until take_screen; without that, full screen at once.
            if (m_covers_desktop && cover_desktop()) {
                break;
            }

            // A null mode is SDL's "fullscreen desktop": a borderless window over the display at
            // its own mode, never an exclusive one.
            ok = SDL_SetWindowFullscreenMode(m_window, nullptr)
                 && SDL_SetWindowFullscreen(m_window, true);
            break;
    }

    SDL_SyncWindow(m_window);

    // SDL refused: the mode stays as it was.
    if (!ok) {
        log::warn("could not change the display mode: {}", SDL_GetError());
        return false;
    }

    m_mode = mode;

    return true;
}

namespace {

// The number the graphics take for `interval`: -1 adaptive, 1 vsync, 0 none.
int number_of(SwapInterval interval) {
    // Adaptive is -1.
    if (interval == SwapInterval::Adaptive) {
        return -1;
    }

    return interval == SwapInterval::VSync ? 1 : 0;
}

// The interval that `got` stands for: -1 adaptive, 1 vsync, 0 none.
SwapInterval swap_interval_of(int got) {
    // Below 0 is adaptive.
    if (got < 0) {
        return SwapInterval::Adaptive;
    }

    return got > 0 ? SwapInterval::VSync : SwapInterval::Immediate;
}

}  // namespace

SwapInterval Window::set_swap_interval(SwapInterval interval) {
    const int wanted = number_of(interval);

    return swap_interval_of(
        m_opengl != nullptr ? m_opengl->set_swap_interval(wanted) : vk::set_swap_interval(wanted)
    );
}

bool Window::swap_shows_at_once() const {
    // OpenGL has only the wait and none.
    return m_opengl != nullptr || vk::swap_shows_at_once();
}

hdr::Display Window::hdr_display() const {
    hdr::Display display;

    // No window, nothing to ask.
    if (m_window == nullptr) {
        return display;
    }

    // SDL says it on Windows, macOS and Wayland; Android is asked through its activity; X11 has
    // nothing to say.
#if defined(_WIN32) || defined(__APPLE__)
    display.known = true;
#elif defined(__ANDROID__)
    // Asked of the activity instead (platform/display_hdr.h).
    android_display_hdr(display);
    return display;
#else
    const char* driver = SDL_GetCurrentVideoDriver();

    display.known = driver != nullptr && std::strcmp(driver, "wayland") == 0;
#endif
    // Where the system says nothing, the display stays unknown.
    if (!display.known) {
        return display;
    }

    const SDL_PropertiesID props = SDL_GetWindowProperties(m_window);

    display.hdr_enabled = SDL_GetBooleanProperty(props, SDL_PROP_WINDOW_HDR_ENABLED_BOOLEAN, false);
    const float headroom = SDL_GetFloatProperty(props, SDL_PROP_WINDOW_HDR_HEADROOM_FLOAT, 1.0f);

    // The white level is in scRGB's units (80 nits) on Windows; macOS's EDR puts the system's
    // white at 1.0, which scRGB's 80 nits then is; Wayland's headroom is over BT.2408's 203 nits.
    display.headroom = headroom;
#if defined(__APPLE__)
    // EDR: white is the system's, as on Android (common/hdr.h, Display::relative).
    display.relative = true;
#endif
#if defined(_WIN32) || defined(__APPLE__)
    const float white = SDL_GetFloatProperty(props, SDL_PROP_WINDOW_SDR_WHITE_LEVEL_FLOAT, 1.0f);

    display.sdr_white_nits = white * hdr::kScRgbUnitNits;
    display.peak_nits = display.sdr_white_nits * headroom;
#else
    display.peak_nits = hdr::kReferenceWhiteNits * headroom;
#endif

    return display;
}

void Window::set_hdr(hdr::Output wanted, const hdr::Levels& levels) {
    vk::set_hdr({wanted, levels});
#if defined(__ANDROID__)
    // The window's colour mode follows what is asked, once a change.
    const bool hdr = wanted != hdr::Output::Sdr;
    const float headroom = hdr ? levels.peak / levels.paper_white : 0.0f;

    // The system is told only when the mode or the headroom changes.
    if (hdr != m_hdr_window || headroom != m_hdr_headroom) {
        m_hdr_window = hdr;
        m_hdr_headroom = headroom;
        android_window_hdr(hdr, headroom);
    }
#endif
}

hdr::Output Window::hdr_output() const {
    return vk::hdr_output();
}

bool Window::hdr_offered() const {
    return vk::hdr_offered();
}

void Window::set_low_latency(bool on) {
    vk::set_low_latency(on);
}

double Window::latency_sleep(std::chrono::steady_clock::time_point limit) {
    return vk::latency_sleep(limit);
}

void Window::latency_begin(double slept) {
    vk::latency_begin(slept);
}

float Window::refresh_rate() const {
    const SDL_DisplayMode* mode = SDL_GetCurrentDisplayMode(SDL_GetDisplayForWindow(m_window));

    return mode != nullptr ? mode->refresh_rate : 0.0f;
}

bool Window::focused() const {
    return (SDL_GetWindowFlags(m_window) & SDL_WINDOW_INPUT_FOCUS) != 0;
}

void Window::swap() {
    int width = 0;
    int height = 0;

    // Presents at the drawable size read now, on the window thread.
    drawable_size(width, height);
    swap(width, height);
}

#if defined(OPENRAC_IOS)
void Window::restore_vulkan_surface() {
    vk::restore_window_surface();
}
#endif

void Window::swap(int drawable_width, int drawable_height) {
    // OpenGL's window follows its size by itself.
    if (m_opengl != nullptr) {
        m_opengl->swap();
    } else {
        vk::present(drawable_width, drawable_height);
    }
}

void Window::drawable_size(int& width, int& height) const {
    // SDL could not tell: a size of 0 draws nothing.
    if (!SDL_GetWindowSizeInPixels(m_window, &width, &height)) {
        width = 0;
        height = 0;
    }
}

void set_vulkan_setup(const VulkanSetup& setup) {
    g_vulkan_setup = setup;
}

VulkanNative vulkan_native() {
    VulkanNative native;

    // Without a Vulkan context the handles stay null.
    if (vk::active()) {
        const vk::Native n = vk::native();

        native =
            {n.instance,
             n.physical_device,
             n.device,
             n.queue,
             n.queue_family,
             n.queue_index,
             n.get_instance_proc_addr};
    }

    return native;
}

bool copy_to_vulkan_image(
    unsigned texture, void* image, std::uint32_t layout, int width, int height
) {
    return vk::active() && vk::copy_to_image(texture, image, layout, width, height);
}

}  // namespace openrac::platform
