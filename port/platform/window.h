// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// SDL3 and the game's window: a Vulkan window (MoltenVK on Apple platforms), or an OpenGL one on a
// device without Vulkan 1.1 (opengl_context.h). It is windowed or borderless full screen at the
// desktop's resolution, on a chosen display, with vsync on, off or adaptive. A device that draws on
// the CPU is named in the log, and refused when the program says so (SoftwareRenderer).
//
// The renderer never sees SDL: it gets the drawable size and draws with whatever is open
// (polaris/gpu/device.h).

#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <SDL3/SDL_rect.h>

#include "common/hdr.h"

struct SDL_Window;

namespace openrac::platform {

class OpenGlContext;

// Which of SDL's subsystems a program uses.
enum Subsystem : unsigned {
    kVideo = 1u << 0,    // SDL_INIT_VIDEO
    kGamepad = 1u << 1,  // SDL_INIT_GAMEPAD
    kAudio = 1u << 2,    // SDL_INIT_AUDIO
};

// SDL for the life of the program: SDL_Init in the constructor, SDL_Quit in
// the destructor. Only one may exist at a time.
class Platform {
public:
    // Starts SDL with `subsystems`, a mask of Subsystem. ok() says whether it did.
    explicit Platform(unsigned subsystems);
    // Quits SDL.
    ~Platform();
    Platform(const Platform&) = delete;
    Platform& operator=(const Platform&) = delete;

    // True when SDL started.
    [[nodiscard]] bool ok() const { return m_ok; }

    // Why SDL did not start; empty when it did.
    [[nodiscard]] const std::string& error() const { return m_error; }

    // Before constructing a Platform: draw without a display, through SDL's
    // offscreen driver (Mesa's lavapipe in a container). Used by tests
    // and by the viewer's screenshot mode when no display server is running.
    static void use_offscreen_video();

    // True when a display server is reachable (on Linux, $DISPLAY or
    // $WAYLAND_DISPLAY is set; elsewhere always).
    static bool display_available();

private:
    bool m_ok = false;    // True when SDL started.
    std::string m_error;  // Why it did not.
};

// No exclusive full screen: like a DX12 game's borderless mode, the display keeps its own mode,
// so switching away is instant and other windows can sit on top.
enum class DisplayMode {
    Windowed,    // a window of its own size
    Borderless,  // a window covering the desktop, at its resolution
};

// Whether a swap waits for the display's refresh.
enum class SwapInterval {
    Immediate,  // no wait: the frame is shown at once, and may tear
    VSync,      // each swap waits for a refresh
    Adaptive,   // waits, but a frame that comes late is shown at once (falls back to VSync)
};

// What the window draws with.
enum class GraphicsApi {
    Automatic,  // Vulkan, or OpenGL on a device without Vulkan 1.1
    Vulkan,
    OpenGl,  // OpenGL ES on Android
};

// Returns what OPENRAC_GL_API asks for; the launcher sets it to the player's choice.
GraphicsApi chosen_graphics();

// What to do when the only device draws on the CPU (Mesa's lavapipe, SwiftShader): it draws a level
// at a few frames a second.
enum class SoftwareRenderer {
    Allow,   // say so in the log (headless checks, which draw through lavapipe on purpose)
    Refuse,  // no window: an error that says what to do about it, and a message box
};

// On a machine with two graphics cards, ask for the fast one, before the Platform starts SDL:
// Linux's PRIME offloading through the environment (DRI_PRIME for Mesa's drivers; NVIDIA's
// variables when its kernel driver is loaded), unless the player set those themselves. Windows
// reads the request from two symbols the program exports (window.cpp), so there this does
// nothing. OPENRAC_GPU=integrated in the
// environment turns it off.
void prefer_discrete_gpu();

// A display, as SDL lists it: its name, the size of its desktop and its refresh rate.
struct DisplayInfo {
    std::string name;           // The name SDL gives it.
    int width = 0;              // The desktop's width, in pixels.
    int height = 0;             // The desktop's height, in pixels.
    float refresh_rate = 0.0f;  // In hertz; 0 when it does not say.
};

// The displays connected now, in SDL's order (the first is the primary one). Needs a Platform.
std::vector<DisplayInfo> displays();

// The program's name and id for the desktop, before the Platform starts SDL: on Wayland the id is
// the window's app id, by which the desktop finds the program's icon and groups its windows.
void set_app_metadata(const char* name, const char* id);

// macOS: the menus of the menu bar beside the ones the system gives (View, Sound, Developer),
// whose items press the keys the port already answers (F2, F3, F5...), so they need no code of
// their own in the game. Call once the window exists. Nothing on other systems.
void install_app_menus(bool developer);

// What Window::open makes: the window, its device and how it shows frames.
struct WindowConfig {
    // The window's title.
    std::string title = "OpenRAC";
    // The client area when windowed. The PAL picture is 512 x 448 with
    // non-square pixels shown at 4:3; 1280 x 960 is a 4:3 default.
    int width = 1280;
    int height = 960;
    // Windowed or borderless full screen.
    DisplayMode mode = DisplayMode::Windowed;
    // Whether a swap waits for the display's refresh (adaptive where the driver has it).
    bool vsync = true;
    // The display the window opens on, counted from 1 as displays() lists them; 0: SDL's choice.
    int display = 0;
    // What to do with a device that draws on the CPU.
    SoftwareRenderer software = SoftwareRenderer::Allow;
    GraphicsApi graphics = chosen_graphics();
    // Whether the player may size the window.
    bool resizable = true;
    // A full-screen window opens as one the desktop still shows, until Window::take_screen: the
    // graphics driver may darken the monitor when a window takes the screen over from the desktop.
    bool keep_desktop = false;
    // Never shown: headless checks.
    bool hidden = false;
    // Asks for Vulkan's validation layers.
    bool debug_context = false;
    // Vulkan: markers of how far the GPU got, for the report after a lost device (DEBUGGING.md).
    bool gpu_breadcrumbs = true;
    // Tools with custom GLSL can opt into the development-time Vulkan compiler.
    bool compile_missing_shaders = false;
    // Ask for HDR colour spaces at startup. MoltenVK also requests them for live HDR switching.
    bool hdr = false;
    // Optional synchronous executor for device setup after SDL creates the native surface.
    void (*vulkan_device_work)(std::function<void()>) = nullptr;
};

// The game's window and its graphics context, Vulkan's or OpenGL's.
//
// Not copyable; open() returns it owned. The thread that opened it uses it, but for the calls
// that say otherwise.
class Window {
public:
    // Opens the window and starts its graphics. On failure returns null and says why in `error`,
    // and in a message box too (unless hidden), since a player starting the game from a launcher
    // sees no console.
    static std::unique_ptr<Window> open(const WindowConfig& config, std::string& error);

    // Ends the graphics and closes the window.
    ~Window();
    Window(const Window&) = delete;
    Window& operator=(const Window&) = delete;

    // Sets windowed or borderless full screen. `display`: the display to cover (counted from 1, as
    // displays() lists them), the window moving there first; 0 is the one the window is on.
    bool set_display_mode(DisplayMode mode, int display = 0);

    // Makes a window opened with WindowConfig::keep_desktop truly full screen. True when it changed.
    bool take_screen();

    // The mode set last.
    [[nodiscard]] DisplayMode display_mode() const { return m_mode; }

    // The swap's wait, as asked. Returns what the driver took: Adaptive may come back as VSync, and
    // anything as Immediate when the driver refuses to wait.
    SwapInterval set_swap_interval(SwapInterval interval);

    // Whether a swap that does not wait for a refresh is shown at once (it may tear), rather than
    // at the next refresh as the latest frame: Vulkan's mailbox. A frame held to the moment it is
    // shown needs the former (frontend's CapEdge).
    [[nodiscard]] bool swap_shows_at_once() const;

    // Low-latency frames (the player's setting): fewer finished frames wait to be shown
    // (vk::set_low_latency).
    void set_low_latency(bool on);

    // HDR output (common/hdr.h): what the system says of the window's display (SDL; on Android
    // the activity, platform/display_hdr.h; unknown on X11), and the screen asked to show `wanted`
    // at `levels`. It needs WindowConfig::hdr at startup.
    // hdr_offered reports whether the screen offers an HDR format.
    [[nodiscard]] hdr::Display hdr_display() const;
    void set_hdr(hdr::Output wanted, const hdr::Levels& levels);
    [[nodiscard]] hdr::Output hdr_output() const;
    [[nodiscard]] bool hdr_offered() const;

    // Low-latency frames, before a frame begins and reads its time and the input: sleeps
    // until the frame would be queued just as the GPU is free for it, never past `limit`, and
    // returns the seconds slept (vk::latency_sleep); latency_begin, as it begins, is told them.
    double latency_sleep(std::chrono::steady_clock::time_point limit);
    void latency_begin(double slept);

    // The refresh rate of the display the window is on now, in hertz; 0 when it does not say.
    [[nodiscard]] float refresh_rate() const;

    // True while the window has the keyboard.
    [[nodiscard]] bool focused() const;

    // The window's icon: `rgba` is width x height pixels, 4 bytes each, top row first.
    void set_icon(const unsigned char* rgba, int width, int height);
    // Presents the frame drawn.
    void swap();
    // As swap(), with a drawable size captured on the window thread.
    void swap(int drawable_width, int drawable_height);
#if defined(OPENRAC_IOS)
    // Recovers a lost surface on the game thread before worker presentation.
    void restore_vulkan_surface();
#endif
    // Ends the graphics. The window goes too where it cannot do without them (OpenGL).
    void close_graphics();

    // The size to render at, in pixels (larger than the window's size on a
    // high-density display).
    void drawable_size(int& width, int& height) const;

    // The graphics card's name, for the log and the first start's choices.
    [[nodiscard]] const std::string& device_name() const { return m_device_name; }

    // The SDL window.
    [[nodiscard]] SDL_Window* sdl() const { return m_window; }

private:
    Window() = default;

    // Makes the window and starts Vulkan on it; false (and nothing left open) when Vulkan cannot be
    // had.
    bool open_vulkan(const WindowConfig& config, std::string& error);
    // The same with OpenGL.
    bool open_opengl(const WindowConfig& config, std::string& error);
    // Records the device the renderer opened and says it in the log.
    void take_device();
    // Tells the player that the device draws on the CPU, and whether config.software allows it:
    // false (with `error`, and a message box) when it is refused.
    bool accept_software(const WindowConfig& config, std::string& error) const;
    // Centres the window on the display config asks for, and makes it full screen when asked.
    void place(const WindowConfig& config);
    // Covers the display with a window without a border, one pixel taller than it: the driver
    // leaves the screen to the desktop then.
    bool cover_desktop();
    // Gives a window that covered the desktop its border and size back, once it is windowed.
    void restore_windowed();

    SDL_Window* m_window = nullptr;                // The window; owned.
    bool m_vulkan = false;                         // True until the Vulkan backend is closed.
    std::unique_ptr<OpenGlContext> m_opengl;       // Owns the window too when it draws.
    [[maybe_unused]] bool m_hdr_window = false;    // Android: the colour mode asked for HDR.
    [[maybe_unused]] float m_hdr_headroom = 0.0f;  // Android: the headroom the window asked for.
    bool m_vulkan_library = false;                 // macOS: this window had SDL load Vulkan.

    DisplayMode m_mode = DisplayMode::Windowed;  // The mode set last.
    bool m_covers_desktop = false;               // From cover_desktop until take_screen.
    std::optional<SDL_Point> m_windowed_size;    // The size before cover_desktop, to go back to.
    std::string m_device_name;                   // The graphics card's name.
};

// An outside maker of the Vulkan instance and device, which then shares them (a mod's OpenXR
// session: openrac_mod.h's openrac_vulkan_setup), for the windows opened with Vulkan from now on.
// A null function leaves that step the port's own.
struct VulkanSetup {
    // Passed back to each function as it is.
    void* user = nullptr;
    // Makes the VkInstance from `create_info` (a VkInstanceCreateInfo) into `instance`; returns a
    // VkResult.
    int (*create_instance)(
        void* user, void* get_instance_proc_addr, const void* create_info, void** instance
    ) = nullptr;
    // Returns the VkPhysicalDevice to draw on, of `instance`.
    void* (*physical_device)(void* user, void* instance) = nullptr;
    // Makes the VkDevice from `create_info` (a VkDeviceCreateInfo) into `device`; returns a
    // VkResult.
    int (*create_device)(
        void* user,
        void* get_instance_proc_addr,
        void* physical_device,
        const void* create_info,
        void** device
    ) = nullptr;
};

// Sets the outside maker for the windows opened with Vulkan from now on.
void set_vulkan_setup(const VulkanSetup& setup);

// The open Vulkan context's instance, physical device, device and queue (vk::Native): all null
// without one.
struct VulkanNative {
    void* instance = nullptr;                // The VkInstance.
    void* physical_device = nullptr;         // The VkPhysicalDevice.
    void* device = nullptr;                  // The VkDevice.
    void* queue = nullptr;                   // The VkQueue the renderer submits to.
    std::uint32_t queue_family = 0;          // That queue's family index.
    std::uint32_t queue_index = 0;           // That queue's index in its family.
    void* get_instance_proc_addr = nullptr;  // The vkGetInstanceProcAddr in use.
};

// Returns the open Vulkan context's handles; all null without one.
VulkanNative vulkan_native();

// Copies GPU texture `texture` of the Vulkan context into an outside VkImage of its device
// (vk::copy_to_image). False without Vulkan.
bool copy_to_vulkan_image(
    unsigned texture, void* image, std::uint32_t layout, int width, int height
);

}  // namespace openrac::platform
