/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The interface between OpenRAC's native port and a native mod (docs/port/MODS.md).
 *
 * A mod is a shared library (.dylib, .so, .dll) that exports openrac_mod_query and openrac_mod_load,
 * and optionally openrac_mod_unload. The port opens it at start, before the game runs, asks
 * openrac_mod_query which interface it was built for, and calls openrac_mod_load with the table of
 * what the port offers (openrac_api). The mod uses nothing of the port but that table: it is built
 * against this header alone, and links against nothing of OpenRAC's.
 *
 * Versions. OPENRAC_MOD_API_MAJOR changes when anything in the table changes or goes: a mod built
 * for another major is refused. OPENRAC_MOD_API_MINOR grows when something is added at the end of
 * the table: a mod built for a minor above the port's is refused, one built for a lower minor loads
 * (and checks api->api_minor before it uses anything newer than what it was built for).
 *
 * Everything runs on the game's thread: load, the hooks, the callbacks, unload.
 *
 * This header is plain C (C99, and C++ through its extern "C" block): it is the ABI, and the C++
 * layer (openrac/mod.hpp) is built on it. It is laid out as: versions, helper macros, types,
 * the input state, the table (openrac_api), the entry points, then the helpers a mod uses.
 * Each item says which interface version added it ("Since 1.0" is the original table); a mod
 * checks api->api_minor before it uses anything newer than the minor it was built for.
 */
#ifndef OPENRAC_MOD_H
#define OPENRAC_MOD_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ------------------------------------------------------------------------------------------ *
 * Versions
 * ------------------------------------------------------------------------------------------ */

/* The interface's major version. Changes when anything in the table changes or goes. */
#define OPENRAC_MOD_API_MAJOR 1

/* The interface's minor version, which this header describes. It grows when
 * something is added to the interface. What each minor added:
 * docs/reference/changelog.md (made from sdk/changes/). */
#define OPENRAC_MOD_API_MINOR 43

/* What collision_line tests (openrac_api.collision_line): the level's walls and
 * ground, the mobys (their collision meshes, and creatures' shapes on their
 * joints), or both. Since 1.17. */
#define OPENRAC_LINE_LEVEL 0x1u
#define OPENRAC_LINE_MOBYS 0x2u

/* What collision_line found on its line. Since 1.17. */
typedef struct openrac_line_hit {
  /* sizeof(openrac_line_hit), set by the mod. */
  uint32_t size;
  /* 1 for a hit, 0 for a clear line. */
  int32_t hit;
  /* The nearest hit's point (the game's units) and the normal of the face it
   * hit (a unit vector; for a creature's joint shape, the shape's at that
   * point). */
  float point[3];
  float normal[3];
  /* The face's surface type (the game's own numbers: Ratchet & Clank's
   * CollType), -1 for a creature's joint shape. */
  int32_t surface;
  /* The moby hit, by its slot (as moby_list names it), -1 for the level's own
   * faces. */
  int32_t moby;
} openrac_line_hit;

/* prop_attach's flags: `joint` is one of the hero's attach points
 * (openrac_held_piece.joint), not a joint of his skeleton. Since 1.18. */
#define OPENRAC_ATTACH_HELD 0x1u

/* The bytes of the game's RAM all mods' blocks share (openrac_api.guest_block): 380 KB. Since
 * 1.43. */
#define OPENRAC_GUEST_BLOCKS_SIZE 0x5F000u

/* The most bytes of a mod's data kept with a save (openrac_api.save_data_set). Since 1.16. */
#define OPENRAC_SAVE_DATA_MAX 65536u

/* The interface a mod is built for, what its openrac_mod_query reports: its manifest's "api" minor,
 * which the SDK's openrac_add_mod passes in, else this header's. A mod for 1.1 built with a newer
 * SDK thus still loads on a port of 1.1 (and uses nothing newer without checking api->api_minor). */
#ifndef OPENRAC_MOD_TARGET_MINOR
#define OPENRAC_MOD_TARGET_MINOR OPENRAC_MOD_API_MINOR
#endif

/* Marks an entry point of the mod's library as exported, whatever the build's default visibility.
 * Since 1.0. */
#if defined(_WIN32)
#define OPENRAC_MOD_EXPORT __declspec(dllexport)
#else
#define OPENRAC_MOD_EXPORT __attribute__((visibility("default")))
#endif

/* ------------------------------------------------------------------------------------------ *
 * Basic types and constants
 * ------------------------------------------------------------------------------------------ */

/* A game address: an offset into game memory (the console's address). Since 1.0. */
typedef uint32_t openrac_gaddr;

/* The port's handle for one loaded mod, passed back to the functions that are the mod's own (its
 * log lines, its settings, its hooks). Opaque; valid from openrac_mod_load until the program ends.
 * Since 1.0. */
typedef struct openrac_mod openrac_mod;

/* The levels of openrac_api.log, from the most to the least talkative. Since 1.0. */
#define OPENRAC_LOG_DEBUG 0
#define OPENRAC_LOG_INFO 1
#define OPENRAC_LOG_WARN 2
#define OPENRAC_LOG_ERROR 3

/* The results of openrac_api.hook. Since 1.0. */
#define OPENRAC_HOOK_OK 0
/* This port has no hook point of that name (on this disc). */
#define OPENRAC_HOOK_UNKNOWN (-1)
/* The hook point's signature is another than the one asked for. */
#define OPENRAC_HOOK_SIGNATURE (-2)
/* Hooks are taken in openrac_mod_load only. */
#define OPENRAC_HOOK_TOO_LATE (-3)
/* Another mod has it already: the views (on_views) and the Vulkan device
 * (setup_vulkan) are one mod's each. Since 1.4. */
#define OPENRAC_HOOK_TAKEN (-4)
/* A limit of the game is reached (its particle pool is full): nothing is made, try again later.
 * Since 1.33. */
#define OPENRAC_HOOK_FULL (-5)
/* The mod asks for a game its manifest does not declare (`reads_games`), or a game the port has no
 * folder rule for. Since 1.33. From 1.43 also a setting its mod keeps other mods from setting
 * (mod_settings_lock). */
#define OPENRAC_HOOK_REFUSED (-6)

/* The same results under names for every call of the table, not only hook: new calls are
 * documented with these. The values are the OPENRAC_HOOK_ ones, so they work with any port. */
#define OPENRAC_OK OPENRAC_HOOK_OK
#define OPENRAC_E_UNKNOWN OPENRAC_HOOK_UNKNOWN
#define OPENRAC_E_SIGNATURE OPENRAC_HOOK_SIGNATURE
#define OPENRAC_E_TOO_LATE OPENRAC_HOOK_TOO_LATE
#define OPENRAC_E_TAKEN OPENRAC_HOOK_TAKEN

/* ------------------------------------------------------------------------------------------ *
 * Reporting to the port
 * ------------------------------------------------------------------------------------------ */

/* What openrac_mod_query tells the port before it loads the mod. The port sets `size`; the mod
 * sets the rest (OPENRAC_MOD_DEFINE does). Since 1.0. */
typedef struct openrac_mod_info {
    /* sizeof(openrac_mod_info), set by the port. */
    uint32_t size;
    /* OPENRAC_MOD_API_MAJOR as the mod was built. */
    uint32_t api_major;
    /* OPENRAC_MOD_TARGET_MINOR as the mod was built. */
    uint32_t api_minor;
    /* The manifest's id: the port checks they agree. Static storage in the mod. */
    const char* id;
    /* The mod's version, as its manifest's. Static storage in the mod. */
    const char* version;
} openrac_mod_info;

/* ------------------------------------------------------------------------------------------ *
 * The keyboard and mouse (since 1.2)
 * ------------------------------------------------------------------------------------------ */

/* The number of entries of openrac_input.keys. A key is its USB HID usage, the same on every layout
 * and system (openrac/keys.h names them: "KeyW", "Space", "ShiftLeft"). Since 1.2. */
#define OPENRAC_KEY_COUNT 512

/* The key is down: a bit of an openrac_input.keys[k] entry. Since 1.2. */
#define OPENRAC_KEY_HELD 1u
/* The key went down since the last tick (a tap shorter than a tick too): a bit of an
 * openrac_input.keys[k] entry. Since 1.2. */
#define OPENRAC_KEY_PRESSED 2u

/* The bits of openrac_input.mouse_held and mouse_pressed. Since 1.2. */
#define OPENRAC_MOUSE_LEFT 1u
#define OPENRAC_MOUSE_MIDDLE 2u
#define OPENRAC_MOUSE_RIGHT 4u
/* The side button nearer the wrist (X1). */
#define OPENRAC_MOUSE_BACK 8u
/* The other side button (X2). */
#define OPENRAC_MOUSE_FORWARD 16u

/* A device of openrac_api.take_input: the port's own keyboard table stops driving pad 0. Since
 * 1.2. */
#define OPENRAC_INPUT_KEYBOARD 1u
/* A device of openrac_api.take_input: the mod uses the mouse in play. Reserved: the port has no
 * mouse use of its own in play. Since 1.2. */
#define OPENRAC_INPUT_MOUSE 2u

/* The keyboard and mouse as the port read them for the tick about to run: taken once a tick, after
 * the window's events and before the game reads its pads (so before the tick's pad reports).
 * Read it through openrac_api.input; it is the port's, and valid until the next tick.
 *
 * Since 1.2; the fields from `pointer_x` on are 1.3's, and exist only when `size` reaches them. */
typedef struct openrac_input {
    /* sizeof(openrac_input) as the port was built: a newer port's is larger. */
    uint32_t size;
    /* Counts the ticks: a new value, a new state. */
    uint32_t tick;
    /* By HID usage: OPENRAC_KEY_HELD | OPENRAC_KEY_PRESSED. */
    uint8_t keys[OPENRAC_KEY_COUNT];
    /* The OPENRAC_MOUSE_* buttons down now. */
    uint32_t mouse_held;
    /* The OPENRAC_MOUSE_* buttons that went down since the last tick. */
    uint32_t mouse_pressed;
    /* The mouse's motion since the last tick, in the system's pixels: raw (no pointer acceleration)
     * while captured; y grows downward. */
    float mouse_dx;
    float mouse_dy;
    /* The wheel since the last tick, in notches: x > 0 to the right, y > 0 away from the player
     * (up), whatever the system's scroll direction. */
    float wheel_x;
    float wheel_y;
    /* 1 when the game's window has the keyboard; while not, nothing is held. */
    uint8_t focused;
    /* 1 when the cursor is captured: hidden, kept in the window, motion relative. */
    uint8_t captured;
    /* 1 when the port's own overlay or menu has the input now (F3): leave it alone. */
    uint8_t overlay;
    /* Padding; zero. */
    uint8_t reserved;
    /* Since 1.3 (check `size` first): where the cursor is over the game's 4:3 picture, 0..1 across
     * and down (outside it below 0 or above 1), as the game's 2D screen of 512 by 416 pixels has
     * it: x * 512, y * 416 is the game's pixel. Meaningful while the cursor is not captured. */
    float pointer_x;
    float pointer_y;
    /* Since 1.3: 1 when the cursor is over the picture, in the focused window. */
    uint8_t pointer_inside;
    /* Padding; zero. */
    uint8_t reserved2[3];
} openrac_input;

/* ------------------------------------------------------------------------------------------
 * * The graphics context (since 1.4)
 * ------------------------------------------------------------------------------------------
 */

/* The values of openrac_graphics.backend. Since 1.4. */
/* No window yet, or none at all (a test, a server). */
#define OPENRAC_GRAPHICS_NONE 0
/* OpenGL and OpenGL ES, in older builds of the port. No newer build reports
 * them: the port draws with Vulkan only. */
#define OPENRAC_GRAPHICS_OPENGL 1
#define OPENRAC_GRAPHICS_OPENGL_ES 2
/* The port's Vulkan renderer. */
#define OPENRAC_GRAPHICS_VULKAN 3

/* What the port draws with, for a mod that hands the game's pictures to another
 * API (OpenXR). Read it through openrac_api.graphics; it is the port's, and
 * valid while the window is open. Vulkan handles are given as pointers
 * (VkInstance, VkPhysicalDevice, VkDevice and VkQueue are dispatchable
 * handles), so that this header needs no Vulkan header. Since 1.4. */
typedef struct openrac_graphics {
  /* sizeof(openrac_graphics) as the port was built: a newer port's is larger.
   */
  uint32_t size;
  /* An OPENRAC_GRAPHICS_* value. */
  uint32_t backend;
  /* The OpenGL context's functions by name in older builds of the port; null
   * with Vulkan and without a window. */
  void* (*gl_proc)(const char* name);
  /* Vulkan: the backend's instance, physical device, device and graphics queue,
   * its family and its index in the family, and the vkGetInstanceProcAddr they
   * were made with. Mods targeting 1.20 or later get null handles and zero
   * queue indices unless their manifest declares "vulkan_queue": true.
   * That declaration keeps Vulkan on the game's thread, so a mod's own use
   * of the queue there (OpenXR's xrEndFrame) needs no lock. Mods targeting
   * 1.19 or earlier retain the existing behavior when they register views. */
  void* vk_instance;
  void* vk_physical_device;
  void* vk_device;
  void* vk_queue;
  uint32_t vk_queue_family;
  uint32_t vk_queue_index;
  void* vk_get_instance_proc_addr;
} openrac_graphics;

/* ------------------------------------------------------------------------------------------
 * * Views of the game (since 1.4)
 * ------------------------------------------------------------------------------------------
 */

/* The most views a frame draws (openrac_view_source.begin's `max`). Since 1.4.
 */
#define OPENRAC_VIEW_MAX 4

/* The values of openrac_view.kind: what a view draws. Since 1.4. */
/* The game's whole picture: the world, with the 2D (HUD, text, menus, fades)
 * over it at the game's 4:3 shape in its middle. */
#define OPENRAC_VIEW_FULL 0
/* The world alone, without the 2D. */
#define OPENRAC_VIEW_WORLD 1
/* The 2D alone, over transparent black (alpha 0 where nothing is drawn): for a
 * panel. Give it the game's 4:3 shape; the eye pose and field of view are not
 * used. */
#define OPENRAC_VIEW_2D 2

/* One view the port draws in a frame besides the window's: an eye of a headset,
 * a panel. The mod fills the members up to `image_layout` in
 * openrac_view_source.begin; the port sets the ones after as it draws.
 * Since 1.4. */
typedef struct openrac_view {
  /* An OPENRAC_VIEW_* value. */
  uint32_t kind;
  /* The picture's size in pixels, each from 1 to 8192. */
  int32_t width;
  int32_t height;
  /* The eye relative to the game's camera, in the camera's view space (OpenXR's
   * and OpenGL's: X right, Y up, looking down -Z), in the game's units: a
   * position, and an orientation as a quaternion x, y, z, w. The identity (0 0
   * 0, 0 0 0 1) is the game's own camera; an all-zero orientation counts as the
   * identity. */
  float position[3];
  float orientation[4];
  /* The field of view as OpenXR's XrFovf gives it: the angles of its left,
   * right, top and bottom edges from straight ahead, in radians (left and down
   * negative). All zero: the game's own vertical one, at the view's shape. */
  float angle_left;
  float angle_right;
  float angle_up;
  float angle_down;
  /* Where the picture goes, in the backend's own terms (openrac_api.graphics),
   * copied as its bytes with no conversion of colour (an sRGB image gets the
   * game's picture as it is shown):
   * - Vulkan: `image`, a VkImage of the port's device, VK_FORMAT_R8G8B8A8_UNORM
   * or _SRGB, exactly width by height, usable as a transfer destination, which
   * the port finds in `image_layout` (a VkImageLayout) and leaves in it. Null:
   * the view is drawn and copied nowhere;
   * - `texture` was OpenGL's target in older builds of the port and is not
   * used with Vulkan. */
  uint32_t texture;
  void* image;
  uint32_t image_layout;
  /* Set by the port: 1 when this frame drew the view anew; 0 when it showed the
   * last frame's picture again (a frame the port draws no world in, as the
   * pause menu's repeated frames), and then that picture is copied again. */
  uint32_t drawn;
  /* The port's own OpenGL texture holding the view, in older builds; zero with
   * Vulkan. */
  uint32_t picture;
  /* Padding; zero. */
  uint32_t reserved[3];
} openrac_view;

/* The functions a mod gives on_views. The port copies the structure; `user` is
 * passed back to each. Every function is called on the game's thread, with the
 * graphics context current. Since 1.4. */
typedef struct openrac_view_source {
  /* sizeof(openrac_view_source) as the mod was built. */
  uint32_t size;
  void* user;
  /* Called in each frame the port draws the game's scene (each refresh, between
   * the game's ticks too), after the window's picture is recorded: fills
   * views[0] to views[n - 1] (n at most `max`) and returns n; 0 draws none this
   * frame. The place for OpenXR's xrWaitFrame, xrBeginFrame, xrLocateViews and
   * xrAcquireSwapchainImage. Frames that show a movie or a still picture
   * instead of the scene do not call it. */
  int (*begin)(void* user, openrac_view* views, int max);
  /* Called once the frame that drew them is submitted to the GPU (after the
   * window's picture is shown), with the views `begin` gave and what the port
   * set in them: the place for xrReleaseSwapchainImage and xrEndFrame. Called
   * after every `begin`, even one that returned 0 or a frame that drew nothing.
   */
  void (*end)(void* user, const openrac_view* views, int count);
  /* Called once before the graphics context goes (the window closes): let go of
   * everything made with it (OpenXR's session and swapchains). Optional. */
  void (*closing)(void* user);
} openrac_view_source;

/* What a mod gives setup_vulkan so that the port's Vulkan device is one the mod
 * can share (OpenXR's XR_KHR_vulkan_enable2: xrCreateVulkanInstanceKHR,
 * xrGetVulkanGraphicsDevice2KHR, xrCreateVulkanDeviceKHR). The port copies the
 * structure; `user` is passed back to each. The functions are called when the
 * window opens, after openrac_mod_load, on the game's thread: the mod's
 * manifest says "vulkan_device": true so that it loads before the window.
 * Pointers stand for the Vulkan types named, and int32_t for VkResult.
 * Since 1.4. */
typedef struct openrac_vulkan_setup {
  /* sizeof(openrac_vulkan_setup) as the mod was built. */
  uint32_t size;
  void* user;
  /* Makes the instance from `create_info` (a const VkInstanceCreateInfo*, the
   * port's: the extensions and the API version it needs) in place of
   * vkCreateInstance, through `get_instance_proc_addr` (a
   * PFN_vkGetInstanceProcAddr), and sets `*instance`. Returns a VkResult;
   * anything but VK_SUCCESS (0) and the game stops with a message.
   * Optional. */
  int32_t (*create_instance)(void* user, void* get_instance_proc_addr,
                             const void* create_info, void** instance);
  /* Returns the VkPhysicalDevice to draw on, of `instance`; null lets the port
   * choose. The port refuses a device it cannot draw with, and the game stops
   * with a message. Optional. */
  void* (*physical_device)(void* user, void* instance);
  /* Makes the device from `create_info` (a const VkDeviceCreateInfo*, the
   * port's) on `physical_device` in place of vkCreateDevice, and sets
   * `*device`. Returns a VkResult, as create_instance. Optional. */
  int32_t (*create_device)(void* user, void* get_instance_proc_addr,
                           void* physical_device, const void* create_info,
                           void** device);
} openrac_vulkan_setup;

/* ------------------------------------------------------------------------------------------ *
 * Menu pages (since 1.5)
 * ------------------------------------------------------------------------------------------ */

/* The most entries the mods together add to the front-end menu (openrac_api.menu_entry).
 * Since 1.5. */
#define OPENRAC_MENU_ENTRIES_MAX 4

/* A menu page's own pixels: the game's 2D picture, 512 across and 448 down, (0, 0) its top left,
 * shown stretched over the whole window. Since 1.5. */
#define OPENRAC_MENU_WIDTH 512
#define OPENRAC_MENU_HEIGHT 448

/* A character of openrac_api.menu_text at size 1: 6 pixels across (a 5 by 7 glyph and a column
 * between), 8 down; at size n each is n times that. Letters are drawn as capitals; a character
 * the font lacks is a blank. Since 1.5. */
#define OPENRAC_MENU_CHAR_WIDTH 6
#define OPENRAC_MENU_CHAR_HEIGHT 8

/* A colour of a menu page's drawing, 0xRRGGBBAA: alpha 255 covers what is under, 0 leaves it.
 * Since 1.5. */
#define OPENRAC_RGBA(r, g, b, a)                                                                   \
    (((uint32_t)(r) << 24) | ((uint32_t)(g) << 16) | ((uint32_t)(b) << 8) | (uint32_t)(a))

/* The pad's buttons in openrac_menu_frame.held and .pressed: pad 0's (the keyboard's keys the port
 * maps to it included), one bit each, set while down. Since 1.5. */
#define OPENRAC_PAD_SELECT 0x0001u
#define OPENRAC_PAD_L3 0x0002u
#define OPENRAC_PAD_R3 0x0004u
#define OPENRAC_PAD_START 0x0008u
#define OPENRAC_PAD_UP 0x0010u
#define OPENRAC_PAD_RIGHT 0x0020u
#define OPENRAC_PAD_DOWN 0x0040u
#define OPENRAC_PAD_LEFT 0x0080u
#define OPENRAC_PAD_L2 0x0100u
#define OPENRAC_PAD_R2 0x0200u
#define OPENRAC_PAD_L1 0x0400u
#define OPENRAC_PAD_R1 0x0800u
#define OPENRAC_PAD_TRIANGLE 0x1000u
#define OPENRAC_PAD_CIRCLE 0x2000u
#define OPENRAC_PAD_CROSS 0x4000u
#define OPENRAC_PAD_SQUARE 0x8000u

/* What a menu page's callback is given each frame it is open. The port's; valid during the call.
 * Since 1.5. */
typedef struct openrac_menu_frame {
    /* sizeof(openrac_menu_frame) as the port was built: a newer port's is larger. */
    uint32_t size;
    /* The OPENRAC_PAD_* buttons down now. */
    uint32_t held;
    /* The OPENRAC_PAD_* buttons that went down since the last call. */
    uint32_t pressed;
    /* 1 on the first call after the page opened, 0 after. */
    uint32_t opened;
} openrac_menu_frame;

/* What a menu page's callback returns: the page stays open, or closes and the game's menu it was
 * opened from comes back (as the game's own back button does). Since 1.5. */
#define OPENRAC_MENU_STAY 0
#define OPENRAC_MENU_CLOSE 1

/* A mod's menu page (openrac_api.menu_entry): called once a frame while the page is open, on the
 * game's thread, with the `user` pointer the mod gave. It draws the page with menu_rect and
 * menu_text (the page starts each frame black) and returns OPENRAC_MENU_STAY or
 * OPENRAC_MENU_CLOSE. While the page is open the game sees no button of pad 0. Since 1.5. */
typedef int (*openrac_menu_fn)(void* user, const openrac_menu_frame* frame);

/* ------------------------------------------------------------------------------------------ *
 * Pages of the game's own menus (since 1.7)
 *
 * A page here is drawn by the game's own front end: its frames, its title, its list in its font,
 * its footer of hints, its sounds. The mod says what is on it (openrac_api.ui_set) and hears what
 * the player does (openrac_ui_fn). Ratchet & Clank: a page opened from an item of the title's main
 * menu (openrac_api.ui_main_item) has the Options page's frames; a page opened from that one has
 * the Language page's, a level down, and opening another from there takes its place. Up and Down
 * move the cursor (over the items the cursor can take), Cross chooses, Left and Right step a
 * choice, Triangle goes back a level. A game whose front end the port does not know shows none.
 * ------------------------------------------------------------------------------------------ */

/* The most pages the mods together make, items a page lists, footer lines, choices an item steps
 * through, and characters a text keeps (longer ones are cut). Since 1.7. */
#define OPENRAC_UI_PAGES_MAX 16
#define OPENRAC_UI_ITEMS_MAX 12
#define OPENRAC_UI_FOOTER_MAX 3
#define OPENRAC_UI_CHOICES_MAX 64
#define OPENRAC_UI_TEXT_MAX 47

/* The most items the mods together add to the main menu (openrac_api.ui_main_item): Ratchet &
 * Clank's has room for two rows below its own three. Since 1.7. */
#define OPENRAC_UI_MAIN_ITEMS_MAX 2

/* The most items the mods together add to the pause menu's Options page (openrac_api.ui_pause_item).
 * Since 1.9. */
#define OPENRAC_UI_PAUSE_ITEMS_MAX 2

/* The most items the mods together add to the pause menu's Specials page
 * (openrac_api.ui_specials_item). Since 1.43. */
#define OPENRAC_UI_SPECIALS_ITEMS_MAX 8

/* The most items a page made with OPENRAC_UI_LIST lists (openrac_api.ui_set). Since 1.43. */
#define OPENRAC_UI_LIST_ITEMS_MAX 256

/* The main menu's own items, for openrac_api.ui_main_item's `after`. Since 1.7. */
#define OPENRAC_UI_NEW_GAME "new_game"
#define OPENRAC_UI_LOAD_GAME "load_game"
#define OPENRAC_UI_OPTIONS "options"

/* The pad's buttons as the game's font draws them, for a text: OPENRAC_UI_CROSS " Join". Since
 * 1.7. Since 1.31 the same characters are button tokens in openrac_hud_text's and the overlay's
 * text too: each is shown as the player's device has that button (the game's icon on a
 * PlayStation pad, the letter on a lettered pad such as an Xbox one, the bound key on the
 * keyboard and mouse); openrac_api.button_label gives the same label as text. In the games' own
 * fonts (Ratchet & Clank, Going Commando) they are the icon cells of row 96, and the HUD font's
 * printable # % @ are three of the same icons: # Square, % Cross, @ Circle (no printable
 * character draws Triangle). */
#define OPENRAC_UI_CROSS "\x10"
#define OPENRAC_UI_CIRCLE "\x11"
#define OPENRAC_UI_TRIANGLE "\x12"
#define OPENRAC_UI_SQUARE "\x13"
/* The shoulder buttons and the two sticks, as the same tokens. Since 1.31. */
#define OPENRAC_UI_L1 "\x14"
#define OPENRAC_UI_R1 "\x15"
#define OPENRAC_UI_L2 "\x16"
#define OPENRAC_UI_R2 "\x17"
#define OPENRAC_UI_LEFT_STICK "\x18"
#define OPENRAC_UI_RIGHT_STICK "\x19"

/* What kind of label openrac_api.button_label gave: the device the player is using. Since 1.31. */
/* A PlayStation pad, or no pad connected: the game's own icons (OPENRAC_UI_CROSS ...) and names
 * (L1, START). */
#define OPENRAC_BUTTONS_PLAYSTATION 1
/* A pad with lettered buttons (an Xbox pad, a Switch pad, a generic one): A, B, X, Y, LB, RT. */
#define OPENRAC_BUTTONS_LETTERS 2
/* The keyboard and mouse: the key bound to the button where the game is now ("F", "SPACE",
 * "LMB"), as the game's own icons show it. */
#define OPENRAC_BUTTONS_KEYS 3

/* What an item is (openrac_ui_item.kind). Since 1.7. */
/* A line Cross chooses: OPENRAC_UI_CHOOSE. */
#define OPENRAC_UI_BUTTON 0u
/* A line with a value among `choices`: Left and Right step it back and on, Cross on (around the
 * ends), each an OPENRAC_UI_CHANGE. Shown as the label and the value. */
#define OPENRAC_UI_CHOICE 1u
/* A line of text (a status, a name): the cursor passes over it. */
#define OPENRAC_UI_TEXT 2u

/* An item's flags (openrac_ui_item.flags). Since 1.7. */
/* Drawn dim, as the game's locked entries; the cursor passes over it, and choosing it plays the
 * game's refusal, and no event. */
#define OPENRAC_UI_DISABLED 0x1u

/* A page's flags (openrac_api.ui_page). Since 1.7. */
/* Triangle comes to the mod as OPENRAC_UI_BACK instead of going back: the mod goes back itself
 * (openrac_api.ui_open with OPENRAC_UI_GO_BACK), for one that asks first. */
#define OPENRAC_UI_OWN_BACK 0x1u
/* A list to read, such as a log: up to OPENRAC_UI_LIST_ITEMS_MAX items, each row its label on the
 * left and, for a choice, its value on the right. Up and Down move the cursor over every row, Left
 * and Right a screen of rows at a time; Cross does nothing, and the page has no events but SHOW,
 * FRAME and HIDE (and BACK with OPENRAC_UI_OWN_BACK). Going Commando's pause pages draw it so;
 * elsewhere it is an ordinary page of its first OPENRAC_UI_ITEMS_MAX items. Since 1.43. */
#define OPENRAC_UI_LIST 0x2u

/* One item of a page (openrac_ui_content.items). The mod's; read during openrac_api.ui_set.
 * Since 1.7. */
typedef struct openrac_ui_item {
    /* OPENRAC_UI_BUTTON, OPENRAC_UI_CHOICE or OPENRAC_UI_TEXT. */
    uint32_t kind;
    /* OPENRAC_UI_DISABLED, or 0. */
    uint32_t flags;
    /* What the line says (UTF-8: ASCII and the game's accented letters; the OPENRAC_UI_CROSS ...
     * glyphs). */
    const char* label;
    /* OPENRAC_UI_CHOICE: the values (`choice_count` of them, up to OPENRAC_UI_CHOICES_MAX) and
     * the one shown. Unused otherwise. */
    const char* const* choices;
    uint32_t choice_count;
    uint32_t choice;
} openrac_ui_item;

/* What a page shows (openrac_api.ui_set). The mod's; read during the call. Since 1.7. */
typedef struct openrac_ui_content {
    /* sizeof(openrac_ui_content) as the mod was built. */
    uint32_t size;
    /* The title, in the page's title frame. */
    const char* title;
    /* The list, `item_count` items (up to OPENRAC_UI_ITEMS_MAX). */
    const openrac_ui_item* items;
    uint32_t item_count;
    /* The footer's lines (up to OPENRAC_UI_FOOTER_MAX); none: the game's own hints (Select,
     * Exit, in the game's language). */
    const char* const* footer;
    uint32_t footer_count;
} openrac_ui_content;

/* What happened on a page (openrac_ui_event.kind). Since 1.7. */
/* The page came on the screen (from the main menu, ui_open, or back from a page under it). */
#define OPENRAC_UI_SHOW 0u
/* Each tick the page is on the screen, after the tick's other events. */
#define OPENRAC_UI_FRAME 1u
/* Cross on a button that is not disabled: `item`. */
#define OPENRAC_UI_CHOOSE 2u
/* A choice stepped: `item`, `value` its new choice. */
#define OPENRAC_UI_CHANGE 3u
/* Triangle on a page made with OPENRAC_UI_OWN_BACK. */
#define OPENRAC_UI_BACK 4u
/* The question of ui_confirm answered: `value` 1 for yes (Cross), 0 for no (Triangle, or the
 * page left), `tag` the one the mod gave. */
#define OPENRAC_UI_ANSWER 5u
/* The page left the screen. */
#define OPENRAC_UI_HIDE 6u

/* An event of a page (openrac_ui_fn). The port's; valid during the call. Since 1.7. */
typedef struct openrac_ui_event {
    /* sizeof(openrac_ui_event) as the port was built: a newer port's is larger. */
    uint32_t size;
    /* OPENRAC_UI_SHOW ... OPENRAC_UI_HIDE. */
    uint32_t kind;
    /* The item it is about (CHOOSE, CHANGE), else -1. */
    int32_t item;
    /* CHANGE: the new choice; ANSWER: 1 yes, 0 no; else 0. */
    int32_t value;
    /* ANSWER: the question's tag; else 0. */
    uint32_t tag;
    /* The item under the cursor. */
    int32_t cursor;
} openrac_ui_event;

/* A mod's page (openrac_api.ui_page): called on the game's thread with the `user` pointer the mod
 * gave, the page's id and each event. The calls of the table work from here (ui_set, ui_open, ...);
 * what they ask for happens after the call. Since 1.7. */
typedef void (*openrac_ui_fn)(void* user, int page, const openrac_ui_event* event);

/* openrac_api.ui_open's page that goes back a level, as Triangle does. Since 1.7. */
#define OPENRAC_UI_GO_BACK (-1)

/* The game's menu sounds (openrac_api.ui_sound). The port plays the cursor's, a choice's and a
 * refusal's itself. Since 1.7. */
#define OPENRAC_UI_SOUND_SELECT 0
#define OPENRAC_UI_SOUND_CURSOR 1
#define OPENRAC_UI_SOUND_DENIED 2
#define OPENRAC_UI_SOUND_OPEN 3
#define OPENRAC_UI_SOUND_PAGE 4

/* ------------------------------------------------------------------------------------------ *
 * Play: multiplayer's calls (since 1.8)
 *
 * What a mod that plays the game with others needs of it: what the game is doing (its phase and
 * level), the hero's pose to send, figures to show the others with (mobys that look like the hero,
 * driven by the mod: they never run the hero's logic, collide with nothing and are no target), a
 * new game or a save started from code and a level travelled to, and the player's saves. Ratchet &
 * Clank has them (PAL and NTSC-U); another game answers that it has none (OPENRAC_PLAY_NONE,
 * OPENRAC_HOOK_UNKNOWN).
 * ------------------------------------------------------------------------------------------ */

/* What the game is doing (openrac_play_status.phase). Since 1.8. */
/* The port knows nothing of this game's play: the play calls do nothing. */
#define OPENRAC_PLAY_NONE 0
/* The title and its menus: a game can be started (openrac_api.play_start). */
#define OPENRAC_PLAY_FRONT_END 1
/* Between two programs: a level loading, the flight between planets. */
#define OPENRAC_PLAY_LOADING 2
/* A level, the player in control: a level can be travelled to (openrac_api.play_travel). */
#define OPENRAC_PLAY_PLAYING 3
/* A level, a scene playing: a cutscene, a movie, a slideshow, the ship's landing or take-off. */
#define OPENRAC_PLAY_SCENE 4
/* A level, a menu over it: paused, a vendor, a dialog. */
#define OPENRAC_PLAY_MENU 5

/* What the game is doing (openrac_api.play_status). The port's; filled by the call. Since 1.8. */
typedef struct openrac_play_status {
    /* sizeof(openrac_play_status), set by the mod before the call. */
    uint32_t size;
    /* OPENRAC_PLAY_NONE ... OPENRAC_PLAY_MENU. */
    int32_t phase;
    /* The level played (the game's own number), or the one loading; -1 for none (the front end). */
    int32_t level;
    /* How many levels the game has (0 .. levels - 1). */
    int32_t levels;
    /* Counts the level's moby arrays since the start: a new value, a level loaded (or the same one
     * again), or the same level made again in place, as a hero's death does within one frame. Every
     * slot, figure, drive and spawned moby of the last value is gone; a placed moby's key stands. */
    uint32_t loads;
} openrac_play_status;

/* openrac_pose.flags. Since 1.8. */
/* The animation is blending into `seq` from another: `frame` is where it arrives. */
#define OPENRAC_POSE_BLENDING 0x1u
/* The hero's pose only: he stands still enough on the level's own ground, on foot and unhurt, for
 * another to be put beside him (hero_place). Since 1.14. */
#define OPENRAC_POSE_STEADY 0x8u
/* The hero's pose only: his feet are off the ground (a jump, a fall, water with no floor under him).
 * Since 1.14. */
#define OPENRAC_POSE_AIRBORNE 0x10u
/* For hero_set_pose: the hero on the ground, or in the air, as the game's camera should follow him
 * (Ratchet & Clank: the ground fields his own update keeps; on the ground, a jump, flip, fall or
 * wrench slam state he kept becomes idle, state 0, which hero_pose then reports). Neither leaves
 * them. Since 1.12. */
#define OPENRAC_POSE_ON_GROUND 0x2u
#define OPENRAC_POSE_IN_AIR 0x4u

/* A pose of the hero, or of a figure (openrac_api.hero_pose, figure_pose). Units are the game's.
 * Since 1.8. */
typedef struct openrac_pose {
    /* sizeof(openrac_pose), set by the mod. */
    uint32_t size;
    /* The level the pose is in. */
    int32_t level;
    /* Where the body is drawn, its rotation (radians, the game's axes: z the yaw) and its scale. */
    float position[3];
    float rotation[3];
    float scale;
    /* How fast it moves, in game units a second. */
    float velocity[3];
    /* The hero's state (the game's own ids), its health, and the item it holds (-1 none). */
    int32_t state;
    int32_t health;
    int32_t item;
    /* The animation: the sequence of the hero's class, the key it is at, the key after, how far
     * from one to the other (0 to 1), and its speed (1 normal, 0 held). OPENRAC_POSE_* flags. */
    uint32_t seq;
    uint32_t frame;
    uint32_t next_frame;
    float anim_time;
    float anim_speed;
    uint32_t flags;
} openrac_pose;

/* ------------------------------------------------------------------------------------------ *
 * The world: the level's mobys (since 1.9)
 *
 * For a mod that shares the world between games: one game runs it (its enemies, crates, doors,
 * platforms), the others drive their copies from it. A moby is named by its slot (its index in
 * the level's moby array, this game's own) and, when the level placed it, by its key (its record in
 * the level's file: the same moby has the same key in every game that loads the level, whatever
 * was killed before). A driven moby's own update no longer runs (its animation still plays and
 * its collision follows it): the mod poses it. The gate (on_moby_update) is asked around each
 * update the game runs; before one, the mod may have the hero stand in elsewhere for it (another
 * player: the enemy then sees, chases and hits that player's figure). Hits the game posts are told
 * to a mod (on_moby_hit), which may take them back, and a mod posts its own (moby_hit).
 * ------------------------------------------------------------------------------------------ */

/* openrac_moby.flags. Since 1.9. */
/* It has an update of its own (the game runs it near the camera). */
#define OPENRAC_MOBY_UPDATES 0x1u
/* A mod drives it (moby_drive): its update does not run. */
#define OPENRAC_MOBY_DRIVEN 0x2u
/* The level placed it: it has a key. */
#define OPENRAC_MOBY_PLACED 0x4u
/* Its class is a creature (an enemy, a person). */
#define OPENRAC_MOBY_CREATURE 0x8u
/* A placed moby the game deleted (killed, broken, picked up): it stays dead for the level load,
 * listed so a mod learns of the death from the game itself, never from a moby left out. */
#define OPENRAC_MOBY_DEAD 0x10u
/* An actor of the in-level scene playing (scene_playing): the game made it for the scene and
 * deletes it when the scene ends. Each game playing the scene has its own. */
#define OPENRAC_MOBY_SCENE 0x20u
/* Hidden: drawn by nothing however near, as the game hides one (its update did, or moby_hide),
 * or faded out (alpha 0). */
#define OPENRAC_MOBY_HIDDEN 0x40u
/* Drawn in the last frame (in view, within its draw distance, not hidden). */
#define OPENRAC_MOBY_DRAWN 0x80u

/* A moby of the level (moby_list), or the pose a mod gives one (moby_pose, moby_spawn: position,
 * rotation, scale and the animation are read). Since 1.9. */
typedef struct openrac_moby {
    /* sizeof(openrac_moby), set by the mod. */
    uint32_t size;
    /* Its slot in this game, its key (its record's index in the level's moby table, which can
     * change when the level is edited; -1 if the level did not place it), its class. The spawn id
     * comes from moby_uid. */
    int32_t slot;
    int32_t key;
    int32_t oclass;
    /* OPENRAC_MOBY_* flags, and its state (the game's own byte, below 0x80 while it lives). */
    uint32_t flags;
    uint32_t state;
    /* As openrac_pose's. */
    float position[3];
    float rotation[3];
    float scale;
    uint32_t seq;
    uint32_t frame;
    uint32_t next_frame;
    float anim_time;
    float anim_speed;
} openrac_moby;

/* The most extra spare slots moby_pool_raise grants. Since 1.27. */
#define OPENRAC_MOBY_POOL_EXTRA_MAX 1024

/* The level's pool of spawned mobys (moby_pool_status). Since 1.27. */
typedef struct openrac_moby_pool {
    /* sizeof(openrac_moby_pool), set by the mod. */
    uint32_t size;
    /* The spare slots in all, the ones alive, and the free ones (a spawn needs one). */
    int32_t capacity;
    int32_t live;
    int32_t free;
    /* The extra slots this level's load added, and the ones the mods asked for. */
    int32_t extra;
    int32_t requested;
} openrac_moby_pool;

/* How the game deleted a moby of the level (moby_deletion). Since 1.9. */
typedef struct openrac_moby_deletion {
    /* sizeof(openrac_moby_deletion), set by the mod. */
    uint32_t size;
    /* The slot and class of the moby whose update deleted it (itself, or another: a spawner, a
     * manager), -1 for none (the game's own code outside any moby's update: a level's script, a
     * scene ending, the hero's items). */
    int32_t by;
    int32_t by_class;
    /* 1 when a mod deleted it (moby_kill). */
    int32_t by_mod;
    /* Its class then. */
    int32_t oclass;
    /* The level load it happened in (as openrac_play_status' loads). */
    uint32_t loads;
} openrac_moby_deletion;

/* How the last run list (the mobys whose update the game ran in a tick) treated a moby
 * (openrac_moby_run.ran). Since 1.9. */
/* Not looked at: no moby there, a dead one, or one the game never runs (mode bit 2). */
#define OPENRAC_MOBY_RUN_NONE (-1)
/* Left out: farther than its update distance from the camera and from every eye (play_eyes). */
#define OPENRAC_MOBY_RUN_FAR 0
/* Run: drawn in the last frame, its update distance always (255), within it of the camera, within
 * it of an eye, or as a member of a group another member of which was run. */
#define OPENRAC_MOBY_RUN_DRAWN 1
#define OPENRAC_MOBY_RUN_ALWAYS 2
#define OPENRAC_MOBY_RUN_NEAR 3
#define OPENRAC_MOBY_RUN_EYE 4
#define OPENRAC_MOBY_RUN_GROUP 5

/* What the last menu update did with the level's world (openrac_moby_run.menu). Since 1.9. */
/* No menu update in this level load yet. */
#define OPENRAC_RUN_MENU_NONE 0
/* A menu updated with the world held (play_overlay_pause off). */
#define OPENRAC_RUN_MENU_HELD 1
/* The pause menu's first tick: the level's camera saved, the world run with it. */
#define OPENRAC_RUN_MENU_FIRST 2
/* The pause menu: the level's camera saved on its first tick put up for the world's run. */
#define OPENRAC_RUN_MENU_LEVEL_CAMERA 3
/* The pause menu, with no level camera saved in this level load: the menu's camera stays up. */
#define OPENRAC_RUN_MENU_OWN_CAMERA 4
/* A freeze dialog: the world run with the camera up (no swap). */
#define OPENRAC_RUN_MENU_FREEZE 5

/* How the game ran the level's mobys in the last tick, and the moby in a slot (moby_run): for a mod
 * that reports why a moby stopped or left. Since 1.9. */
typedef struct openrac_moby_run {
    /* sizeof(openrac_moby_run), set by the mod. */
    uint32_t size;
    /* Run lists built of the level's mobys in this level load, and the camera the last one
     * measured the update distances from. */
    uint32_t runs;
    float camera[3];
    /* The menu updates seen in this level load (the pause menu's, a freeze dialog's), what the last
     * did (OPENRAC_RUN_MENU_*), and the level's camera the pause menu puts up for the world. */
    uint32_t menu_ticks;
    int32_t menu;
    float level_camera[3];
    /* The level's own game mode (Ratchet & Clank: 0 play, 3 paused, 4 a dialog, 5 a vendor...), and
     * which moby context is current (0 the level's, 1 the pause menu's own). */
    int32_t level_mode;
    int32_t context;
    /* The moby in `slot` (-1 or none: OPENRAC_MOBY_RUN_NONE and zeros): its update distance (255:
     * always), its draw distance, whether it was drawn in the last frame, how the last run list
     * treated it (OPENRAC_MOBY_RUN_*), and its distance from that run list's camera. */
    int32_t update_dist;
    int32_t draw_dist;
    int32_t drawn;
    int32_t ran;
    float distance;
} openrac_moby_run;

/* The gate's moments (openrac_moby_update_fn). Since 1.9. */
#define OPENRAC_MOBY_BEFORE 0
#define OPENRAC_MOBY_AFTER 1

/* The gate (openrac_api.on_moby_update): called with the `user` pointer the mod gave, before and
 * after the update of the moby in `slot` (not for one a mod drives). Before it, returns 1 to skip
 * the update (then no call after), 0 to run it. Since 1.9. */
typedef int (*openrac_moby_update_fn)(void* user, int slot, int phase);

/* A hit (openrac_api.on_moby_hit, moby_hit): to the moby in `victim`, from `attacker` (-1 none), of
 * the game's weapon or attack `mask`, `damage`, at `position` moving at `velocity`. Since 1.9. */
typedef struct openrac_hit {
    /* sizeof(openrac_hit), set by whoever fills it. */
    uint32_t size;
    int32_t victim;
    int32_t attacker;
    uint32_t mask;
    float damage;
    float position[3];
    float velocity[3];
} openrac_hit;

/* Told a hit the game posted (openrac_api.on_moby_hit); returns 1 to take it back (the victim
 * never reads it), 0 to leave it. Since 1.9. */
typedef int (*openrac_hit_fn)(void* user, const openrac_hit* hit);

/* ---- Weapons and their shots (Going Commando; since 1.29) ---- */

/* openrac_weapon_shot.flags and openrac_shot_end.flags: a shot weapon_refire
 * made (never told to on_weapon_fire), one moby_spawn_live made, and a weapon
 * with no shot moby of its own (the Blitz Gun's pellets, the Lancer, the Lava
 * Gun: its rounds were spent, slot is -1). Since 1.29. */
#define OPENRAC_WEAPON_SHOT_REFIRED 0x1u
#define OPENRAC_WEAPON_SHOT_LIVE 0x2u
#define OPENRAC_WEAPON_SHOT_ROUNDS 0x4u

/* A shot the hero's weapon fired (openrac_api.on_weapon_fire): the weapon (the
 * game's item id), the shot moby's slot and class, the gun that fired it and
 * the moby it homes on (slots, -1 for none), the shot's number for
 * weapon_refire (0 for none), where it starts, its direction (a unit vector)
 * and speed (units a tick, 0 where the shot keeps none of its own). Since 1.29.
 */
typedef struct openrac_weapon_shot {
  /* sizeof(openrac_weapon_shot), set by whoever fills it. */
  uint32_t size;
  int32_t item;
  int32_t slot;
  int32_t oclass;
  int32_t owner;
  int32_t target;
  uint32_t serial;
  uint32_t flags;
  float position[3];
  float direction[3];
  float speed;
} openrac_weapon_shot;

/* Told a shot the hero's weapon fired (openrac_api.on_weapon_fire), once each,
 * after the game's tick that made it and before the mods' tick callbacks.
 * Since 1.29. */
typedef void (*openrac_weapon_fire_fn)(void* user,
                                       const openrac_weapon_shot* shot);

/* openrac_shot_end.reason: gone without a sign of why, ended before its time
 * ran out (a hit, a wall, a blast), its time ran out, or its level was left.
 * Since 1.29. */
#define OPENRAC_SHOT_END_GONE 0
#define OPENRAC_SHOT_END_IMPACT 1
#define OPENRAC_SHOT_END_EXPIRED 2
#define OPENRAC_SHOT_END_LEVEL 3

/* A shot of the hero's weapon (one on_weapon_fire told, or weapon_refire and
 * moby_spawn_live made) that ended (openrac_api.on_shot_end): as
 * openrac_weapon_shot (the slot is the dead moby's, already free for the game's
 * next), why (OPENRAC_SHOT_END_*) and where it was last. Since 1.29. */
typedef struct openrac_shot_end {
  /* sizeof(openrac_shot_end), set by whoever fills it. */
  uint32_t size;
  int32_t item;
  int32_t slot;
  int32_t oclass;
  int32_t owner;
  int32_t target;
  uint32_t serial;
  uint32_t flags;
  int32_t reason;
  float position[3];
} openrac_shot_end;

/* Told a shot that ended (openrac_api.on_shot_end), once each, after the game's
 * tick it ended in and before the mods' tick callbacks. Since 1.29. */
typedef void (*openrac_shot_end_fn)(void* user, const openrac_shot_end* end);

/* openrac_spawn_live.flags: the shot goes off where it is made, on its first
 * update (a blast of the class's own, where the class has one). Since 1.29. */
#define OPENRAC_SPAWN_LIVE_DETONATE 0x1u

/* A shot made by the game's own spawn for its class
 * (openrac_api.moby_spawn_live): the class, the weapon it counts for (its look,
 * weapon_look; -1 the hero's in hand), the gun that fires it and the moby it
 * homes on (slots; owner -1: the gun in the hero's hand, target -1: none),
 * where, and its velocity (units a tick; its direction where the class keeps no
 * speed). Since 1.29. */
typedef struct openrac_spawn_live {
  /* sizeof(openrac_spawn_live), set by the mod. */
  uint32_t size;
  int32_t oclass;
  int32_t item;
  int32_t owner;
  int32_t target;
  uint32_t flags;
  float position[3];
  float velocity[3];
} openrac_spawn_live;

/* moby_status: none (ends one), frozen (no update and no animation; the update
 * still runs once for each hit posted to it, so it is hurt and dies), slowed to
 * half and to a third (its update and animation every second or third tick).
 * Since 1.29. */
#define OPENRAC_MOBY_STATUS_NONE 0u
#define OPENRAC_MOBY_STATUS_FREEZE 1u
#define OPENRAC_MOBY_STATUS_SLOW_HALF 2u
#define OPENRAC_MOBY_STATUS_SLOW_THIRD 3u

/* The most mobys with a status at once, all mods together. Since 1.29. */
#define OPENRAC_MOBY_STATUS_MAX 256

/* The most shots weapon_refire and moby_spawn_live make in one tick, all mods
 * together. Since 1.29. */
#define OPENRAC_SHOTS_PER_TICK_MAX 128

/* The most eyes (openrac_api.play_eyes). Since 1.9. */
#define OPENRAC_EYES_MAX 8

/* The most figures the mods together have at once (openrac_api.figure_create). Since 1.8. */
#define OPENRAC_FIGURES_MAX 8

/* The pieces the hero wears and holds (openrac_api.hero_held, figure_held): the item in his hand
 * (Ratchet & Clank: the wrench, or the weapon or gadget equipped), and the others the game draws on
 * him (boots, helmet, the pack or Clank on his back). Since 1.9. */
#define OPENRAC_HELD_MAX 8

/* openrac_held_piece.flags. Since 1.9. */
/* Not drawn now (the game hides it). */
#define OPENRAC_HELD_HIDDEN 0x1u
/* Its animation is blending into `seq`, as OPENRAC_POSE_BLENDING. */
#define OPENRAC_HELD_BLENDING 0x2u
/* Off the body (a thrown wrench): at `position` and `rotation`, not on its joint. */
#define OPENRAC_HELD_LOOSE 0x4u

/* One piece: the game's slot it is worn in and which of the slot's mobys it is (0 or 1), the item
 * and the class of its moby, the body's joint it follows, OPENRAC_HELD_* flags, where it is (only
 * read for a loose piece), and its own animation (as openrac_pose's: a swing, a shot). Since 1.9. */
typedef struct openrac_held_piece {
    int32_t slot;
    int32_t part;
    int32_t item;
    int32_t oclass;
    int32_t joint;
    uint32_t flags;
    float position[3];
    float rotation[3];
    uint32_t seq;
    uint32_t frame;
    uint32_t next_frame;
    float anim_time;
    float anim_speed;
} openrac_held_piece;

/* What a body wears and holds: `count` pieces. Since 1.9. */
typedef struct openrac_held {
    /* sizeof(openrac_held), set by the mod. */
    uint32_t size;
    int32_t count;
    openrac_held_piece pieces[OPENRAC_HELD_MAX];
} openrac_held;

/* A shot the hero fired (openrac_api.hero_shots), or one a figure fires (figure_shot): the weapon
 * (the game's item id), where it starts, its velocity (game units a tick, as the game keeps it; for
 * a shot the game aims by angles, its direction) and the game's own aim angles (Ratchet & Clank's
 * Blaster: the heading's yaw and pitch, then the shot's first yaw and pitch). Since 1.9. */
typedef struct openrac_shot {
    /* sizeof(openrac_shot), set by whoever fills it. */
    uint32_t size;
    int32_t item;
    float position[3];
    float velocity[3];
    float aim[4];
} openrac_shot;

/* The most shots kept for hero_shots between two calls. Since 1.9. */
#define OPENRAC_SHOTS_MAX 16

/* A save of the player's (openrac_api.save_slot), read from the game's own save file on the
 * memory card. Since 1.8. */
typedef struct openrac_save_info {
    /* sizeof(openrac_save_info), set by the mod before the call. */
    uint32_t size;
    /* The level it continues in, its bolts, its gold bolts and its time played in seconds. */
    int32_t level;
    int32_t bolts;
    int32_t gold_bolts;
    int32_t seconds;
} openrac_save_info;

/* ------------------------------------------------------------------------------------------ *
 * Movement: the hero moved by a mod, the level's collision, props and sounds (since 1.12)
 *
 * For a mod that replaces how the hero moves (a hoverboard): it takes the hero's update (Ratchet &
 * Clank: the hook point rac1.player.update, Hero_Update, `void()`), runs its own physics on the
 * collision triangles around him (collision_triangles), puts him in the pose it worked out
 * (hero_set_pose), draws a mesh of its own under his feet (prop_*) and plays its own sounds
 * (sound_*). Nothing here runs for a game where no mod calls it.
 * ------------------------------------------------------------------------------------------ */

/* openrac_collision_triangle.moby for a triangle of the level's own collision. Since 1.12. */
#define OPENRAC_COLLISION_LEVEL (-1)

/* One collision triangle (openrac_api.collision_triangles), in the game's units and axes (z up). Its
 * corners in the order the game's data has them, its unit normal (the corners' (b - a) x (c - a)),
 * the face's collision byte as the game's collision queries read it (Ratchet & Clank: the low 5 bits
 * its surface, the material the hero's footsteps and the game's states read; bit 7 a face the
 * queries with flag 0x80 leave out), and whose it is: OPENRAC_COLLISION_LEVEL, or the slot of the
 * moby it moves with (openrac_moby.slot), in the place the moby is now. Since 1.12. */
typedef struct openrac_collision_triangle {
    float corners[3][3];
    float normal[3];
    uint32_t type;
    int32_t moby;
} openrac_collision_triangle;

/* The most props the mods together have at once (openrac_api.prop_create): enough for a few meshes
 * and the sprites of a mod's particles. Since 1.12. */
#define OPENRAC_PROPS_MAX 256

/* The most distinct meshes the props of one level load may use (openrac_api.prop_create): each is
 * read once into the level and kept until the level is left, so this bounds that memory. A mesh a
 * prop of the load already uses costs nothing more. Past it prop_create answers OPENRAC_HOOK_UNKNOWN
 * and the log says why. The cost of a mesh is its own: see prop_create. */
#define OPENRAC_PROP_MESHES_MAX 1024
/* The most joints one prop's skin has (openrac_api.prop_set_skin): a joint is numbered 0 to 255. Since
 * 1.33. */
#define OPENRAC_PROP_JOINTS_MAX 256

/* Where a prop is (openrac_api.prop_pose), in the game's units and axes. With `matrix` set
 * (OPENRAC_PROP_MATRIX in flags) the 4 by 4 matrix, column-major (matrix[12..14] the place), takes
 * the mesh's own coordinates to the world's; otherwise the place, the rotation as a unit
 * quaternion (x, y, z, w) and one scale for all three axes. Since 1.12. */
typedef struct openrac_prop_pose {
    /* sizeof(openrac_prop_pose), set by the mod. */
    uint32_t size;
    uint32_t flags;
    float position[3];
    float rotation[4];
    float scale;
    float matrix[16];
    /* With OPENRAC_PROP_TINT: the mesh's colour multiplied by `tint` (RGBA, 1 as the mesh is), and
     * drawn as `blend` says (OPENRAC_PROP_OPAQUE, _ALPHA or _ADD): a glow, a spark or a fading
     * flash, as the game draws its explosions. A blended prop casts no shadow. Since 1.12. */
    float tint[4];
    uint32_t blend;
} openrac_prop_pose;

/* openrac_prop_pose.flags: the pose is `matrix`. Since 1.12. */
#define OPENRAC_PROP_MATRIX 0x1u
/* openrac_prop_pose.flags: `tint` and `blend` are set. Since 1.12. */
#define OPENRAC_PROP_TINT 0x2u

/* openrac_prop_pose.blend: drawn as it is, blended at its alpha (the tint's alpha times the
 * texture's), or added to what is behind it (its colour times its alpha). Since 1.12. */
#define OPENRAC_PROP_OPAQUE 0u
#define OPENRAC_PROP_ALPHA 1u
#define OPENRAC_PROP_ADD 2u

/* The most models the mods together have at once (openrac_api.model_create). Since 1.33. */
#define OPENRAC_MODELS_MAX 64

/* The mesh a moby is drawn with instead of its class's (openrac_api.moby_model_slot). `model` is a
 * handle from model_create, or -1 to give the moby its own model back. `matrix` (column-major)
 * takes the mesh's own coordinates to the coordinates the game's model of the moby's class is
 * in (the class's own unscaled model units, before the moby's scale and turn, which the game keeps
 * on top); the identity for a mesh made in the same units. `flags` is 0 or
 * OPENRAC_MODEL_HIDE_NATIVE. Since 1.33. */
typedef struct openrac_moby_model {
    /* sizeof(openrac_moby_model), set by the mod. */
    uint32_t size;
    uint32_t flags;
    int32_t model;
    float matrix[16];
} openrac_moby_model;

/* openrac_api.moby_model_at only: hide this moby instead of drawing its native model. Set model to
 * -1. Clearing the override (model -1 without this flag) gives the moby its native model back. Since 1.33. */
#define OPENRAC_MODEL_HIDE_NATIVE 0x2u

/* openrac_api.moby_model_class's `scope`: the mobys of the level's world (array mobys, drawn with
 * the level's camera), and the mobys a menu draws with a camera of its own, in the array or not
 * (docs/port/MODS.md says which). Since 1.33. */
#define OPENRAC_MODEL_WORLD 0x1u
#define OPENRAC_MODEL_MENU 0x2u

/* One joint of the hero turned and moved by a mod (openrac_api.hero_set_joints): `joint` his
 * skeleton's joint, turned by the unit quaternion `rotation` (x, y, z, w) after his animation's
 * own turn of it, in the joint's own frame, and moved by `translation` (in its parent's frame, in
 * his model's units: his mesh's, before his moby's scale), as the game's joint modifiers compose.
 * Since 1.12. */
typedef struct openrac_joint_offset {
    uint32_t joint;
    float rotation[4];
    float translation[3];
} openrac_joint_offset;

/* scene_air flags: what of the air a mod sets. Since 1.35. */
#define OPENRAC_AIR_FOG 0x1u        /* the fog: fog_colour, fog_near, fog_far, fog_thickness */
#define OPENRAC_AIR_BACKGROUND 0x2u /* the colour behind the world, where no sky covers */

/* The air a scene asks for (scene_air): laid over the game's by `weight`, in the picture only.
 * Since 1.35. */
typedef struct openrac_air {
    /* sizeof(openrac_air), set by the caller. */
    uint32_t size;
    /* OPENRAC_AIR_* bits. */
    uint32_t flags;
    /* Fog colour (0 to 1 each), start and full distance from the camera (game units), and
     * thickness at full distance (0 none, 1 hides the world). */
    float fog_colour[3];
    float fog_near;
    float fog_far;
    float fog_thickness;
    /* The colour behind the world (0 to 1 each). */
    float background[3];
    /* 0 is the game's own, 1 is these values; in between blends them. */
    float weight;
} openrac_air;

/* One cell of a 2D-layer texture that the mod paints in game memory, and a sharper picture of it
 * (openrac_api.sharp_cells). Since 1.36. */
typedef struct openrac_sharp_cell {
    /* sizeof(openrac_sharp_cell), set by the mod. */
    uint32_t size;
    /* The cell, in texels of the texture: inside it, w and h 1 or more. */
    int32_t x, y, w, h;
    /* w * h * 3 bytes: the cell's colours as its painted texels make them (the palette applied,
     * RGB, top row first), to know the texture by. */
    const uint8_t* rgb;
    /* (w * scale) * (h * scale) * 3 bytes: its sharper picture, RGB, top row first. */
    const uint8_t* sharp;
} openrac_sharp_cell;

/* A texture with sharper cells (openrac_api.sharp_cells). Since 1.36. */
typedef struct openrac_sharp_page {
    /* sizeof(openrac_sharp_page), set by the mod. */
    uint32_t size;
    /* The texture, in texels: 1 to 1024 each. */
    int32_t width, height;
    /* How many times as wide and tall the sharper pictures are: 1 to 16, and width * scale and
     * height * scale at most 4096. */
    int32_t scale;
    /* Its cells. */
    const openrac_sharp_cell* cells;
    /* How many: 1 to 4096. */
    int32_t count;
} openrac_sharp_page;

/* openrac_text.kind: what `key` names. Since 1.43. */
/* A text id of the game's (Ratchet & Clank: msg_string's, the help messages'). */
#define OPENRAC_TEXT_ID 0u
/* A line the game has no id for (Ratchet & Clank: the subtitles of the travel scenes), by its
 * text in the disc's first language: the 32-bit FNV-1a of its bytes, without the 0 that ends it
 * (offset basis 2166136261, prime 16777619). */
#define OPENRAC_TEXT_LINE 1u
/* A caption the game shows as a picture (Ratchet & Clank: 0 to 18 the caption of the flight to that
 * level, "Planet Novalis"; 0x100 + k the story's caption k, 0 to 16, "Approaching Planet
 * Veldin..."): the port draws the text in the game's large font, as the disc's pictures are drawn,
 * for every language; a line break starts another line. */
#define OPENRAC_TEXT_CAPTION 2u

/* One text of a mod's table (openrac_api.text_table). Since 1.43. */
typedef struct openrac_text {
    /* OPENRAC_TEXT_ID, OPENRAC_TEXT_LINE or OPENRAC_TEXT_CAPTION. */
    uint32_t kind;
    /* The id, the line's hash, or the level. */
    uint32_t key;
    /* What the game shows instead, in its own bytes, ending with a 0. */
    const char* text;
} openrac_text;

/* The most joints one hero_set_joints call turns. Since 1.12. */
#define OPENRAC_JOINT_OFFSETS_MAX 128

/* The most sounds a mod loads (openrac_api.sound_load), and the most voices the mods play at once
 * (openrac_api.sound_play). Since 1.12. */
#define OPENRAC_SOUNDS_MAX 64
#define OPENRAC_SOUND_VOICES_MAX 16

/* The most frames a camera shake may count down (openrac_api.camera_shake). Since 1.33. */
#define OPENRAC_CAMERA_SHAKE_FRAMES_MAX 600

/* A camera (openrac_api.camera_view and camera_set), in the game's units and axes (z up): the
 * eye, and the unit rows the view is built from: where it looks (forward), its left and its up,
 * each at right angles to the others. Since 1.12. */
typedef struct openrac_camera {
    /* sizeof(openrac_camera), set by the mod. */
    uint32_t size;
    float eye[3];
    float forward[3];
    float left[3];
    float up[3];
} openrac_camera;

/* One patch of heat haze (openrac_api.haze_set): the picture behind a ball of `radius` (the game's
 * units) around `position` wobbles, as air over a jet does, by up to `strength` of the ball's size
 * on the screen (0.05 a shimmer, 0.3 a strong wobble), fading out to its edge. Since 1.12. */
typedef struct openrac_haze {
    float position[3];
    float radius;
    float strength;
} openrac_haze;

/* The most heat haze patches the mods together draw at once. Since 1.12. */
#define OPENRAC_HAZE_MAX 64

/* openrac_hud_text.flags. Since 1.12. */
/* The game's small font, else its large one. */
#define OPENRAC_HUD_SMALL 0x1u
/* A dark copy of the line a pixel down and right, under it. */
#define OPENRAC_HUD_SHADOW 0x2u

/* One line of text in the game's own HUD (openrac_api.hud_text_set), drawn with the game's font
 * after its HUD's elements, and hidden with them (in a scene, under a menu). `text` ends with a 0;
 * characters outside 32 to 126 are left out but the button tokens (since 1.31: 0x10 to 0x19,
 * OPENRAC_UI_CROSS ... OPENRAC_UI_RIGHT_STICK, drawn as the game draws its own prompts: its icons on
 * a pad, the bound keys on the keyboard and mouse), and so are those the font has no glyph for
 * (such as & * = [ ] { } ~); # % @ are the game's icons of Square, Cross and Circle. `x` and `y` are the line's centre on the
 * game's 4:3 screen, 0 to 1 across and down; `scale` its size (1 the game's 16 pixels a glyph,
 * 0.25 to 4); `rgba` its colour and opacity, 0 to 255 each, the colour as the game's own HUD gives it (128 a
 * channel keeps the font's own shade, 255 about doubles it). Since 1.12. */
typedef struct openrac_hud_text {
    char text[64];
    float x;
    float y;
    float scale;
    uint8_t rgba[4];
    uint32_t flags;
} openrac_hud_text;

/* The most HUD lines the mods together show at once. Since 1.12. */
#define OPENRAC_HUD_TEXTS_MAX 16

/* openrac_card.icon: the mark and colour at a card's left. Since 1.43. */
/* The menu's three bars, in the accent: a hint, a mod's line. */
#define OPENRAC_CARD_INFO 0u
/* A tick, green: something done. */
#define OPENRAC_CARD_DONE 1u
/* An exclamation mark, amber: something the player can do something about. */
#define OPENRAC_CARD_WARNING 2u
/* A cross, red: something that failed. */
#define OPENRAC_CARD_ERROR 3u
/* A lightning bolt, violet: something happening in the game now, such as a timed event. */
#define OPENRAC_CARD_BOLT 4u

/* A card at the top of the screen (openrac_api.play_card), drawn as the port's own messages. The
 * port copies the strings. Since 1.43. */
typedef struct openrac_card {
    /* sizeof(openrac_card), set by the mod. */
    uint32_t size;
    /* The first line (UTF-8), bold; at most two lines, wrapped. Null or "" takes the card away. */
    const char* title;
    /* A quieter line under it (UTF-8), at most three lines; null or "" for none. */
    const char* text;
    /* OPENRAC_CARD_*. */
    uint32_t icon;
    /* Seconds on screen, counted while the card shows; 0 keeps it until the mod changes it or takes
     * it away. A later call with another title or time starts the count again. */
    float seconds;
    /* The bar along the card's bottom: 0 (empty) to 1 (full), set by the mod as it goes (a timed
     * event's time left, say). Below 0: the time left of `seconds`, or no bar when that is 0. */
    float progress;
} openrac_card;

/* ------------------------------------------------------------------------------------------ *
 * Callbacks
 * ------------------------------------------------------------------------------------------ */

/* A function the port calls after each game tick (openrac_api.on_frame), with the `user` pointer
 * the mod gave. Since 1.0. */
typedef void (*openrac_frame_fn)(void* user);

/* Called after the game's vertical-blank handlers have run. Snapshot operations are only accepted
 * from this callback, at the port's tick boundary. Since 1.6. */
typedef void (*openrac_tick_boundary_fn)(void* user, uint32_t tick);

/* One row of a mod's tab in OpenRAC's menu (the overlay the player opens over the game).
 * `group` is an optional heading: rows of a group go on a card under it. `action` is a nonzero
 * mod-defined id. Since 1.10. */
typedef struct openrac_developer_menu_item {
    const char* label;
    const char* shortcut;
    uint32_t action;
    const char* group;
} openrac_developer_menu_item;

/* openrac_developer_menu_look.flags. Since 1.28. */
/* A row to read, not to press: the cursor passes over it (so a controller scrolls a long tab), a
 * press queues nothing. For a plain row; a switch or a choice ignores it. */
#define OPENRAC_DEVELOPER_MENU_INFO 0x1u
/* Drawn dim, as a locked entry: a press, a switch's turn or a choice's step does nothing. */
#define OPENRAC_DEVELOPER_MENU_LOCKED 0x2u

/* How a row of a mod's tab looks besides its label (openrac_api.developer_menu_look). The mod's;
 * its strings are copied during the call. Since 1.28. */
typedef struct openrac_developer_menu_look {
    /* sizeof(openrac_developer_menu_look) as the mod was built. */
    uint32_t size;
    /* OPENRAC_DEVELOPER_MENU_INFO, OPENRAC_DEVELOPER_MENU_LOCKED, or 0. */
    uint32_t flags;
    /* Text at the row's right, in the accent's gold ("Earned", "24/40"); null or "" for none. A
     * plain row's: a switch and a choice show their own value there. */
    const char* value;
    /* A bar under the label, filled from 0 to 1; negative for none. */
    float progress;
    /* An icon left of the label: the name of one the mods added with touch_icon (#ff8000 drawn in
     * the accent, the rest in the label's colour); null or "" for none, and one not added draws
     * none. */
    const char* icon;
} openrac_developer_menu_look;

/* A function the port calls for each pad report (openrac_api.on_pad), with the `user` pointer the
 * mod gave. `report` is the report as the console's pad library hands it to the game (its bytes,
 * `size` of them), which the callback may change before the game reads it; `port` is the
 * controller's port, 0 or 1. Since 1.0. */
typedef void (*openrac_pad_fn)(void* user, int port, uint8_t* report, int size);

/* What a loaded mod is to a multiplayer party: its manifest's "multiplayer". A mod that does not say
 * is gameplay, the safe choice. Gameplay mods must be the same in every game of a party; input and
 * cosmetic mods are each player's own; a solo mod cannot be played in a party at all. Since 1.14. */
#define OPENRAC_PARTY_MOD_GAMEPLAY 0
#define OPENRAC_PARTY_MOD_INPUT 1
#define OPENRAC_PARTY_MOD_COSMETIC 2
#define OPENRAC_PARTY_MOD_SOLO 3

/* What a setting of a gameplay mod is to a party: its manifest's "multiplayer". Shared (the default)
 * must be the same in every game; own is each player's; host is the host's, the mod takes it through
 * the party's rules. Since 1.14. */
#define OPENRAC_PARTY_SETTING_SHARED 0
#define OPENRAC_PARTY_SETTING_OWN 1
#define OPENRAC_PARTY_SETTING_HOST 2

/* The most bytes of a mod's party rules. Since 1.14. */
#define OPENRAC_PARTY_RULES_MAX 1024

/* One loaded mod (openrac_api.mod_entry). The strings stay valid for the life of the program.
 * Since 1.14. */
typedef struct openrac_mod_entry {
    /* sizeof(openrac_mod_entry), set by the caller. */
    uint32_t size;
    const char* id;
    const char* name;
    const char* version;
    /* An OPENRAC_PARTY_MOD_* value. */
    int32_t party;
    /* How many settings it has (openrac_api.mod_setting). */
    int32_t settings;
} openrac_mod_entry;

/* One setting of a loaded mod (openrac_api.mod_setting), as that mod reads it this run. The strings
 * stay valid for the life of the program. Since 1.14. */
typedef struct openrac_mod_setting {
    /* sizeof(openrac_mod_setting), set by the caller. */
    uint32_t size;
    const char* key;
    const char* name;
    /* Its value as text: two games with the same text have the same value ("true", "1.5", a choice's
     * value). */
    const char* value;
    /* Its value in words for a player ("on", "1.5", a choice's name). */
    const char* shown;
    /* An OPENRAC_PARTY_SETTING_* value. */
    int32_t party;
    /* Non-zero while it is the manifest's default. */
    int32_t is_default;
} openrac_mod_setting;

/* openrac_mod_setting_info.type: the manifest's "type". Since 1.43. */
#define OPENRAC_SETTING_BOOL 0
#define OPENRAC_SETTING_INT 1
#define OPENRAC_SETTING_FLOAT 2
#define OPENRAC_SETTING_CHOICE 3
#define OPENRAC_SETTING_STRING 4
#define OPENRAC_SETTING_KEYBIND 5

/* openrac_mod_setting_info.flags: which of `minimum`, `maximum` and `step` the manifest gives.
 * Since 1.43. */
#define OPENRAC_SETTING_HAS_MINIMUM 0x1u
#define OPENRAC_SETTING_HAS_MAXIMUM 0x2u
#define OPENRAC_SETTING_HAS_STEP 0x4u
/* Its mod keeps other mods from setting it (openrac_api.mod_settings_lock). Since 1.43. */
#define OPENRAC_SETTING_LOCKED 0x8u
/* Its mod takes a new value while the game runs. Without this bit a value set counts from the
 * game's next start, and mod_setting gives the old one until then. Since 1.43. */
#define OPENRAC_SETTING_LIVE 0x10u
/* The setting is for another game (its "games"): it is its default here and cannot be set.
 * Since 1.43. */
#define OPENRAC_SETTING_OTHER_GAME 0x20u

/* What a setting of a loaded mod takes (openrac_api.mod_setting_info), as its manifest declares it.
 * The strings stay valid for the life of the program, "" where the manifest says nothing. Since
 * 1.43. */
typedef struct openrac_mod_setting_info {
    /* sizeof(openrac_mod_setting_info), set by the caller. */
    uint32_t size;
    /* An OPENRAC_SETTING_BOOL ... OPENRAC_SETTING_KEYBIND value. */
    uint32_t type;
    /* OPENRAC_SETTING_HAS_MINIMUM ... OPENRAC_SETTING_OTHER_GAME bits. */
    uint32_t flags;
    /* How many choices it has (openrac_api.mod_setting_choice): 0 but for a choice. */
    uint32_t choices;
    /* A number's range and one notch of it; 0 without their flag. */
    double minimum;
    double maximum;
    double step;
    /* The most characters of a string (0: no limit) and the most inputs of a keybind. */
    uint32_t max_length;
    uint32_t binds;
    /* Its default, as mod_setting gives a value. */
    const char* fallback;
    /* The line under its name, and the heading it is shown under. */
    const char* description;
    const char* section;
} openrac_mod_setting_info;

/* A setting of a loaded mod got another value (openrac_api.on_mod_settings): setting `setting` of
 * mod `index`, as mod_setting takes them. Since 1.43. */
typedef void (*openrac_mod_setting_fn)(void* user, int index, int setting);

/* The host's rules for this mod reached this game (openrac_api.party_rules_deliver), `size` bytes
 * as the same mod published them in the host's game; null and 0 when there are none any more (the
 * party went): the mod's own settings count again. Since 1.14. */
typedef void (*openrac_party_rules_fn)(void* user, const void* data, uint32_t size);

/* ---- Interface 1.14: what a shared game needs of the port ---- */

/* What card_filter does with the game's writes to its memory card. Since 1.14. */
#define OPENRAC_CARD_PASS 0     /* the game's writes reach the card as always */
#define OPENRAC_CARD_DISCARD 1  /* they are dropped, the game told they succeeded */
#define OPENRAC_CARD_REDIRECT 2 /* they go to the card folder the mod names */

/* hero_place flags. Since 1.14. */
#define OPENRAC_PLACE_INVULNERABLE 0x1u /* the hero takes no damage for a few seconds */
#define OPENRAC_PLACE_GROUND 0x2u       /* the position is dropped to the ground below it */
#define OPENRAC_PLACE_BESIDE 0x4u       /* a spot beside the position, behind `yaw` and looking at it */

/* hero_revive flags: with none, a dead hero is brought back. HOLD and LET_GO say what comes of a
 * hero who dies on his feet from now on: he stays down, or goes to his checkpoint as always. RESPAWN
 * sends the hero to his checkpoint now, dead or not. Since 1.14. */
#define OPENRAC_REVIVE_HOLD 0x1u
#define OPENRAC_REVIVE_LET_GO 0x2u
#define OPENRAC_REVIVE_RESPAWN 0x4u

/* openrac_api.hero_grab's flags. Since 1.14. */
/* The grab kills him: he dies as the holder holds him. */
#define OPENRAC_GRAB_FATAL 0x1u
/* He turns on the spot while held, whatever yaw hero_hold_at asks. */
#define OPENRAC_GRAB_SPIN 0x2u

/* openrac_stand_in.flags. Since 1.14. */
/* In: the player's feet are off the ground. */
#define OPENRAC_STAND_IN_AIRBORNE 0x1u
/* Out: the update ended the hero the way a kill volume does, whatever his health says. */
#define OPENRAC_STAND_IN_KILLED 0x2u

/* A player a moby's update takes the hero for (openrac_api.hero_stand_in_as), and what the update
 * did to him (hero_stand_in_read), none of which reaches this game's hero. Since 1.14. */
typedef struct openrac_stand_in {
    float position[3];
    /* Out only. */
    float yaw;
    /* The hero's state (openrac_pose.state), and his health. */
    int32_t state;
    int32_t health;
    /* OPENRAC_STAND_IN_*. */
    uint32_t flags;
} openrac_stand_in;

/* The bytes of one level's mission state (mission_state_read, mission_state_write): 0 not done,
 * 0xFF done. Since 1.14. */
#define OPENRAC_MISSION_STATE_SIZE 16

/* openrac_shot2.flags: a weapon that is no single shot (a flame, a beam, a steered missile) is a
 * track, and each of its shots says where in it this one is; aux[0] tells a player's tracks apart.
 * Each may be lost: a MOVE stands in for a lost START, a track that goes silent ends by itself. No
 * flag: one shot, fired once. Since 1.14. */
#define OPENRAC_SHOT_START 0x1u
#define OPENRAC_SHOT_MOVE 0x2u
#define OPENRAC_SHOT_STOP 0x4u
#define OPENRAC_SHOT_BURST 0x8u /* with STOP: it ended in a blast */

/* shared_read and shared_give's sections, a byte each, non-zero had; numbers both discs share.
 * Since 1.14. */
#define OPENRAC_SHARED_GOLD_WEAPONS 1  /* by item id, 40 bytes */
#define OPENRAC_SHARED_SKILL_POINTS 2  /* 32 bytes */
#define OPENRAC_SHARED_LEVEL_FLAGS 3   /* every level's mission state, 20 x 16 bytes */
#define OPENRAC_SHARED_SPECIAL_ITEMS 4 /* the game's other things had, 128 bytes */

/* A shot with more to say than openrac_shot (hero_shots2, figure_shot2): the same fields, then the
 * shot's flags (OPENRAC_SHOT_*), the key of the moby it homes on (-1 for none), a second velocity
 * (a weapon that throws two things) and four more values of the weapon's own. Since 1.14. */
typedef struct openrac_shot2 {
    /* sizeof(openrac_shot2), set by whoever fills it. */
    uint32_t size;
    int32_t item;
    float position[3];
    float velocity[3];
    float aim[4];
    uint32_t flags;
    int32_t target_key;
    float velocity2[3];
    float aux[4];
} openrac_shot2;

/* A moby of the level as moby_list2 gives it: everything openrac_moby has, and the mission that
 * deletes it when done (-1 for none; the game's byte, 0xFF, is none). Since 1.14. */
typedef struct openrac_moby2 {
    /* sizeof(openrac_moby2), set by the mod. */
    uint32_t size;
    int32_t slot;
    int32_t key;
    int32_t oclass;
    uint32_t flags;
    uint32_t state;
    int32_t mission;
    float position[3];
    float rotation[3];
    float scale;
    uint32_t seq;
    uint32_t frame;
    uint32_t next_frame;
    float anim_time;
    float anim_speed;
} openrac_moby2;

/* The phases a mod's overlay is drawn in (on_overlay_phases' `phases`, openrac_overlay.phase):
 * bits, not the game's OPENRAC_PLAY_* values. A level with the player in control (the game's
 * OPENRAC_PLAY_PLAYING), what on_overlay always drew over. Since 1.31. */
#define OPENRAC_OVERLAY_PLAYING 0x1u
/* A level with a menu up (OPENRAC_PLAY_MENU): the pause menu, the Gadgetron vendor, a dialog, the
 * map. Since 1.31. */
#define OPENRAC_OVERLAY_MENU 0x2u
/* A level with a scene playing (OPENRAC_PLAY_SCENE): a cutscene, the ship's landing. Since 1.31. */
#define OPENRAC_OVERLAY_SCENE 0x4u
/* The title's menus (OPENRAC_PLAY_FRONT_END), where no level is loaded: `project` always answers 0.
 * Since 1.43. */
#define OPENRAC_OVERLAY_TITLE 0x10u
/* Not a phase but a layer, for on_overlay_phases' `phases` with the phases it is for: the callback
 * is also called once a frame before the game's own 2D (its HUD, text and menus) is drawn, over the
 * world, and what it draws in that call goes under the game's 2D, as heat haze does
 * (openrac_overlay.layer says which call it is). That call comes before the frame is drawn: its
 * `project` always answers 0. Drawn only in a frame that draws the level. Since 1.41. */
#define OPENRAC_OVERLAY_UNDER_HUD 0x8u

/* openrac_overlay.layer: the call over the finished frame (the game's 2D and menus included), or
 * the one under the game's 2D (OPENRAC_OVERLAY_UNDER_HUD). Since 1.41. */
#define OPENRAC_OVERLAY_LAYER_TOP 0u
#define OPENRAC_OVERLAY_LAYER_UNDER_HUD 1u

/* openrac_overlay_image.flags: sampled smoothly (bilinear, with mipmaps), not by the nearest pixel.
 * Since 1.41. */
#define OPENRAC_OVERLAY_IMAGE_SMOOTH 0x1u
/* The largest side of an openrac_overlay_image, in pixels. Since 1.41. */
#define OPENRAC_OVERLAY_IMAGE_SIDE_MAX 4096

/* A picture of the mod's for its overlay (openrac_api.overlay_image_create), which the port
 * copies. Since 1.41. */
typedef struct openrac_overlay_image {
    /* sizeof(openrac_overlay_image), set by the mod. */
    uint32_t size;
    /* Its size in pixels, 1 to OPENRAC_OVERLAY_IMAGE_SIDE_MAX each. */
    int32_t width;
    int32_t height;
    /* width * height * 4 bytes: R G B A, top row first, the colour straight (not premultiplied). */
    const uint8_t* rgba;
    /* OPENRAC_OVERLAY_IMAGE_SMOOTH or 0. */
    uint32_t flags;
} openrac_overlay_image;

/* The port's drawing over the game, handed to an overlay callback for the length of the call.
 * Screen positions are in the game's 512 x 448 picture, as menu_rect and menu_text's. It goes over
 * the finished picture, the game's 2D and menus included. Since 1.14. */
typedef struct openrac_overlay {
    /* sizeof(openrac_overlay), set by the port. */
    uint32_t size;
    void* context;
    /* Where the level's point `world` (x, y, z) is on the picture, with the game's camera, into
     * `sx` and `sy`. Returns 1 when it is in front of the camera and on the picture, else 0. In a
     * menu's frame always 0 unless the level is drawn live under the menu (the pause menu); the
     * other calls need no camera. */
    int (*project)(void* context, const float world[3], float* sx, float* sy);
    /* A filled rectangle; `rgba` is 0xRRGGBBAA. */
    void (*rect)(void* context, float x, float y, float w, float h, uint32_t rgba);
    /* One line of UTF-8 text, its top left at (x, y), `height` tall. Since 1.31 the button tokens
     * (OPENRAC_UI_CROSS ... OPENRAC_UI_RIGHT_STICK) are drawn as the player's device has the
     * button: the PlayStation icon or name, the pad's letter, or the bound key. */
    void (*text)(void* context, float x, float y, float height, uint32_t rgba, const char* text);
    /* 1 up close to `near_distance` away, falling to 0 at `far_distance` (the level's units). */
    float (*fade)(void* context, float distance, float near_distance, float far_distance);
    /* How wide `text` is at `height`, on the picture: text keeps its shape on a wide picture, so a
     * mod that centres a line asks. */
    float (*text_width)(void* context, float height, const char* text);
    /* The phase the frame shows: one OPENRAC_OVERLAY_* bit, the phase the game was in when the
     * frame's tick was captured. Only if `size` reaches it. Since 1.31. */
    uint32_t phase;
    /* How the rectangles and text this callback draws after this call go over the frame, until
     * the next call: OPENRAC_OVERLAY_BLEND_*. Each callback starts with OPENRAC_OVERLAY_BLEND_ALPHA,
     * as before, whatever the one before it set. Returns 1 when it is taken, 0 when it is not (a
     * blend this port does not have: the last stays). Only if `size` reaches it (mod.hpp:
     * overlay_has_set_blend). Since 1.33. */
    int (*set_blend)(void* context, uint32_t blend);
    /* Picture `image` of the mod's (overlay_image_create) centred on (x, y), `w` by `h` in the
     * picture's units down (448 the picture's height), so that it keeps its shape on a wide
     * picture as text does (w == h is square as shown), turned `angle` radians counter-clockwise as
     * shown about its centre. Each texel is times `rgba` (0xRRGGBBAA: 0xFFFFFFFF as it is; the
     * alpha fades it) and goes over the frame as set_blend says. An id that is not the mod's draws
     * nothing. Only if `size` reaches it (mod.hpp: overlay_has_images). Since 1.41. */
    void (*image)(
        void* context, int image, float x, float y, float w, float h, float angle, uint32_t rgba
    );
    /* Picture `image` stretched over the four corners `xy` (x, y pairs in the picture's 512 x 448
     * units, not kept in shape: top left, top right, bottom left, bottom right), each taking the
     * place `uv` gives it in the picture (u, v pairs, 0 to 1 from the picture's top left), times
     * `rgba`. Since 1.41. */
    void (*image_quad)(
        void* context, int image, const float xy[8], const float uv[8], uint32_t rgba
    );
    /* Which call this is: OPENRAC_OVERLAY_LAYER_TOP or OPENRAC_OVERLAY_LAYER_UNDER_HUD. Since
     * 1.41. */
    uint32_t layer;
    /* The frame's width to its height as shown (16:9 is 1.78): a unit of the picture across is
     * aspect * 448 / 512 of one down. Since 1.41. */
    float aspect;
} openrac_overlay;

/* openrac_overlay.set_blend's `blend`: how an overlay's colour (a rectangle's or a letter's: `src`,
 * with the alpha `a` it has) goes over the frame's (`dst`), the frame's own alpha kept in all of
 * them. This one: `src * a + dst * (1 - a)`, the colour as stored (straight, not premultiplied).
 * The values are open: more come as the port learns them (the number says which), and a blend a
 * port does not have is refused (set_blend answers 0), never drawn another way. The result of each
 * is held between 0 and full, per colour channel, by the usual 8-bit frame (an HDR frame's float
 * colour is not held at 0 by the blend, as for the game's own subtracts). Since 1.33. */
#define OPENRAC_OVERLAY_BLEND_ALPHA 0u
/* `dst + src * a`: light added to the frame (a glow, a flash). Since 1.33. */
#define OPENRAC_OVERLAY_BLEND_ADD 1u
/* `dst - src * a`: the frame loses colour, for a darkening, a shadow or a colour taken out; a cyan
 * (0, 255, 255) takes green and blue and leaves red. Since 1.33. */
#define OPENRAC_OVERLAY_BLEND_SUBTRACT 2u


/* Called once a frame, after the world is drawn and before the port's own overlay, in the phases
 * it was taken for: a level in play (not a menu or a scene) for on_overlay, those of `phases` for
 * on_overlay_phases. Since 1.14. */
typedef void (*openrac_overlay_fn)(void* user, const openrac_overlay* overlay);

/* A camera script (a level's shot, a door's, a lift's: any moby's) started (`started` 1) or ended
 * (0) in this game. The game has no list of them: `id` is the class of the moby that runs it, the
 * same on every disc, -1 for none. Since 1.14. */
typedef void (*openrac_camera_script_fn)(void* user, int id, int started);

/* What openrac_api.camera_script_play takes to end a script shown here. Since 1.14. */
#define OPENRAC_CAMERA_SCRIPT_END (-1)
#define OPENRAC_CAMERA_SCRIPT_CUT (-2)

/* The metal detector found a buried moby (`slot`, `key`) as the game was about to give its bolts.
 * Return non-zero to let the game go on, 0 to hold it back (the mod has asked someone else, and
 * tells the game of the outcome with moby_kill and bolts). Since 1.14. */
typedef int (*openrac_metal_detect_fn)(void* user, int slot, int key);

/* The data packs that change the game in this run (packs_info): gameplay data, collision, a map. A
 * pack of looks alone is each player's own and is not counted. Since 1.14. */
typedef struct openrac_packs_info {
    /* sizeof(openrac_packs_info), set by the caller. */
    uint32_t size;
    int32_t count;
    /* A number that is the same in two games with the same packs in the same order. */
    uint32_t digest;
} openrac_packs_info;

/* One data pack (packs_entry). The strings stay valid for the life of the program. Since 1.14. */
typedef struct openrac_pack_entry {
    /* sizeof(openrac_pack_entry), set by the caller. */
    uint32_t size;
    const char* id;
    const char* version;
    uint32_t digest;
    /* The name a player knows it by. Past `size` in an older caller. */
    const char* name;
} openrac_pack_entry;

/* ------------------------------------------------------------------------------------------ *
 * The table the port offers
 * ------------------------------------------------------------------------------------------ */

/* The kinds of the game's own particle effect (openrac_api.particle_spawn_ex). Each one is a routine
 * of the game that makes its particle records: the game then moves, fades, ends and draws them
 * itself, and the mod keeps no record. A field a kind does not use is ignored.
 *   SMOKE: a puff trailing a moving thing. `color` is the packed word, alpha in the top byte;
 *          `color_end` is not used.
 *   BURST: a spray that fades from `color` to `color_end`.
 *   SPARK: a spark that falls and shrinks, fading from `color` to `color_end`.
 * The rest of each effect's values are the game's own (docs/port/MODS.md). Since 1.33. */
#define OPENRAC_PARTICLE_SMOKE 0u
#define OPENRAC_PARTICLE_BURST 1u
#define OPENRAC_PARTICLE_SPARK 2u
/* The most game ticks an effect lives (a life_ticks past it is refused). Since 1.33. */
#define OPENRAC_PARTICLE_LIFE_MAX 600u
/* The largest size (the game's units) an effect takes. Since 1.33. */
#define OPENRAC_PARTICLE_SIZE_MAX 2000000.0f
/* openrac_particle_spawn.flags: the effect's secondary spawns (the game's spawn-children flag,
 * which its spark and burst routines take). Since 1.33. */
#define OPENRAC_PARTICLE_CHILDREN 0x1u
/* The largest texture or blend an effect takes (openrac_particle_spawn): one byte of the game's
 * particle record. Since 1.33. */
#define OPENRAC_PARTICLE_BYTE_MAX 255
/* The largest spin rate an effect takes in magnitude (openrac_particle_spawn.rot). Since 1.33. */
#define OPENRAC_PARTICLE_ROT_MAX 1.0f

/* The options of openrac_api.particle_spawn_ex. Every field is checked, whatever the kind; a field
 * the kind does not use is ignored. Zero-fill the struct, then set what the effect needs. Since 1.33. */
typedef struct openrac_particle_spawn {
    /* sizeof(openrac_particle_spawn), set by the mod. */
    uint32_t size;
    /* OPENRAC_PARTICLE_SMOKE, _BURST or _SPARK. */
    uint32_t kind;
    /* Where the effect starts and how it moves at the start (the game's units). */
    float position[3];
    float velocity[3];
    /* Particle size (game units), life in game ticks (1 to OPENRAC_PARTICLE_LIFE_MAX), and packed
     * start/end colours. */
    float particle_size;
    uint32_t life_ticks;
    uint32_t color;
    uint32_t color_end;
    /* 0 or OPENRAC_PARTICLE_CHILDREN. */
    uint32_t flags;
    /* SMOKE and SPARK: the game's texture (0 to OPENRAC_PARTICLE_BYTE_MAX), or -1 for the game's
     * own. */
    int32_t texture;
    /* SMOKE and SPARK: the game's blend (0 to OPENRAC_PARTICLE_BYTE_MAX), or -1 for the game's own. */
    int32_t blend;
    /* SMOKE: the game's spin rate, added to the particle's rotation each tick (-1 to 1). */
    float rot;
} openrac_particle_spawn;

/* A particle texture of the mod's (openrac_api.particle_texture_register), in the game's own format:
 * the 32 x 32 texture's 8-bit indices (1024 bytes, row by row, as the game stores them) and its palette
 * (256 colours of 4 bytes, the game's 16 x 16 CSM1 layout, 1024 bytes). Zero-fill, then set. Since 1.33. */
#define OPENRAC_PARTICLE_TEXTURE_SIDE 32
/* The ids particle_texture_register returns: the value a particle record's texture byte takes. Since 1.33. */
#define OPENRAC_PARTICLE_TEXTURE_FIRST 128
#define OPENRAC_PARTICLE_TEXTURE_COUNT 128

typedef struct openrac_particle_texture {
    /* sizeof(openrac_particle_texture), set by the mod. */
    uint32_t size;
    uint8_t indices[OPENRAC_PARTICLE_TEXTURE_SIDE * OPENRAC_PARTICLE_TEXTURE_SIDE];
    uint8_t clut[1024];
} openrac_particle_texture;

/* What the port offers a mod. Filled by the port; valid for the life of the program. Every function
 * is called on the game's thread. Members from "1.2" on are at the end: a mod built for 1.1 never
 * sees them, and one built for 1.2 loads on a 1.2 port or newer. */
/* RAC1: another game's reward, drawn as a Gold Bolt with its own vendor framing.
 * Render-only identity, not an inventory item or gameplay moby class. Since 1.32. */
#define OPENRAC_RAC1_OTHER_GAME_VISUAL 0x7FF

/* Generic visual definitions: copied from the mod, retained until it unloads. Since 1.43. */
#define OPENRAC_VISUAL_FRAMES 5
#define OPENRAC_VISUAL_COLOURS_MAX 8
#define OPENRAC_VISUAL_DEFINITIONS_MAX 64
#define OPENRAC_VISUAL_IMAGE_MAX 512
#define OPENRAC_VISUAL_ID_FIRST 65536
/* Framing paths, Ratchet & Clank only (other games keep the game's placing): world, inset picture,
 * preview model, animated pickup, display case. */
#define OPENRAC_VISUAL_WORLD 0
#define OPENRAC_VISUAL_INSET 1
#define OPENRAC_VISUAL_PREVIEW 2
#define OPENRAC_VISUAL_ANIMATED_PICKUP 3
#define OPENRAC_VISUAL_DISPLAY_CASE 4
/* Frame flags: preserve spin, and enable the local pivot. Zero holds the model still. */
#define OPENRAC_VISUAL_SPIN 1u
#define OPENRAC_VISUAL_PIVOT 2u
/* Material options: remove texture hue, and remove material tint/metal reflection. */
#define OPENRAC_VISUAL_NEUTRAL_TEXTURE 1u
#define OPENRAC_VISUAL_NEUTRAL_MATERIAL 2u
/* Replace original vertex RGB with the tint/ramp instead of multiplying it; vertex alpha is preserved. */
#define OPENRAC_VISUAL_REPLACE_COLOUR 4u

typedef struct openrac_visual_frame {
    /* Offset in world units; inset and preview X/Y are screen pixels at the model's depth. */
    float x, y, z;
    /* Multiplier, at most 1000; rotation in degrees about local X/Y/Z. Scale 0 keeps the game's
     * framing for this path (the rest of the frame is then ignored), so a zeroed frame is valid. */
    float scale, pitch, yaw, roll;
    /* Optional local rotation pivot and OPENRAC_VISUAL_SPIN/PIVOT flags. */
    float pivot[3];
    uint32_t flags;
} openrac_visual_frame;

typedef struct openrac_visual_overlay {
    /* Straight-alpha RGBA8, row-major, copied during registration. Both dimensions zero disables it. */
    uint32_t width, height;
    const uint8_t* rgba;
    /* Crop of the original texture beneath the overlay: left, top, right, bottom in 0..1 UVs. */
    float source_uv[4];
    /* The model's box faces to put the image on: bits 2*axis (negative) and 2*axis+1 (positive),
     * axes X/Y/Z. A face takes the triangles that lie flat on it and cover most of it; the image is
     * laid upright on each (local Z up, Y up on the Z faces). */
    uint32_t faces;
} openrac_visual_overlay;

typedef struct openrac_visual_definition {
    /* sizeof(openrac_visual_definition); source_class names an extracted native class, never another definition. */
    uint32_t size;
    int32_t source_class;
    /* Multiplicative RGBA tint, each 0..1, and OPENRAC_VISUAL_NEUTRAL_* / OPENRAC_VISUAL_REPLACE_COLOUR flags. */
    float tint[4];
    uint32_t flags;
    /* Optional piecewise-linear vertex colour ramp along a bounds-normalised local axis (0=X, 1=Y, 2=Z).
     * Stops are strictly increasing in 0..1; multiple stops begin at 0 and end at 1. Count 0 disables it. */
    uint32_t colour_axis, colour_count;
    float positions[OPENRAC_VISUAL_COLOURS_MAX];
    float colours[OPENRAC_VISUAL_COLOURS_MAX][4];
    /* Caller-defined transparent overlay and framing for each display path (OPENRAC_VISUAL_WORLD
     * and on). A frame left at scale 0 keeps the game's framing for the source class. */
    openrac_visual_overlay overlay;
    openrac_visual_frame frames[OPENRAC_VISUAL_FRAMES];
} openrac_visual_definition;

/* A render-only replacement: the live moby's address and a class from the extracted game (-1 hides it).
 * oclass may also be an id returned by moby_visual_register for this mod.
 * height 0 preserves the original model's displayed height; positive values set world units.
 * Neither the moby's class, animation, collision nor update state is modified. Since 1.22. */
typedef struct openrac_moby_visual {
    openrac_gaddr moby;
    int32_t oclass;
    float height;
} openrac_moby_visual;

/* Maximum replacements a mod submits for one frame. Since 1.22. */
#define OPENRAC_MOBY_VISUALS_MAX 512

/* What moby_material draws a moby with (openrac_api.moby_material). Render-only: the game's memory
 * and the moby's behaviour stay as they are. Since 1.23. */
/* None: the moby drawn as the game draws it again (clears the mod's material on it). */
#define OPENRAC_MOBY_MATERIAL_NONE 0
/* Its colours times rgb (0xRRGGBB, 0xFF a channel as it is). */
#define OPENRAC_MOBY_MATERIAL_TINT 1
/* Platinum: a cool white metal. Its texture's colours desaturated, brightened and turned a little
 * blue, with a stronger, tighter shine and a bright rim; then times rgb as TINT. */
#define OPENRAC_MOBY_MATERIAL_PLATINUM 2
/* Obsidian: glossy black with an inner glow. Its colours turned near black, with a sharp white
 * highlight, a glow from within strongest where it faces the eye, and its glow packets in the glow's
 * colour: rgb (0xRRGGBB), 0xFFFFFF for the default violet-red. Going Commando: a bolt coin's trail
 * is drawn in the glow's colour too. A port older than 1.24 refuses it (OPENRAC_HOOK_UNKNOWN), so a
 * mod can fall back to another. Since 1.24. */
#define OPENRAC_MOBY_MATERIAL_OBSIDIAN 3
/* Energy: the moby charged with rgb's colour, and the effects it makes drawn in it. Its body keeps
 * its colours with a little of rgb (OPENRAC_MOBY_MATERIAL_ENERGY_BODY) and a glowing rim in rgb; its
 * glow packets, the world quads its draw callbacks draw and the particles tied to it (attached to
 * it, or naming it as their owner) are drawn in rgb at their own colour's brightness, so a blue
 * weapon flash comes out in the mod's colour. A level from 0 to OPENRAC_MOBY_MATERIAL_ENERGY_TOP in
 * the material's bits 8 to 11 (OPENRAC_MOBY_MATERIAL_ENERGY_AT) makes the effects brighter and its
 * particles larger, step by step: at the top, about half again as bright and a third larger.
 * Render-only, as the others: the game's particles and quads keep their colours in its memory. A
 * port older than 1.25 refuses it (OPENRAC_HOOK_UNKNOWN), so a mod can fall back to another. Since
 * 1.25. */
#define OPENRAC_MOBY_MATERIAL_ENERGY 4
/* The highest energy level (OPENRAC_MOBY_MATERIAL_ENERGY_AT). Since 1.25. */
#define OPENRAC_MOBY_MATERIAL_ENERGY_TOP 15
/* OPENRAC_MOBY_MATERIAL_ENERGY at `level` (0 to OPENRAC_MOBY_MATERIAL_ENERGY_TOP). Since 1.25. */
#define OPENRAC_MOBY_MATERIAL_ENERGY_AT(level) \
    (OPENRAC_MOBY_MATERIAL_ENERGY | ((uint32_t)(level) & 0xFu) << 8)
/* What a moby_material value draws: its low byte (OPENRAC_MOBY_MATERIAL_*), without energy's level.
 * Since 1.25. */
#define OPENRAC_MOBY_MATERIAL_KIND(material) ((uint32_t)(material) & 0xFFu)
/* Energy's share of rgb in its body's colours (the rest the body's own). Since 1.25. */
#define OPENRAC_MOBY_MATERIAL_ENERGY_BODY 0.35f
/* Paint: the moby repainted in rgb. Each texel keeps its brightness and shading (its grey, its
 * contrast raised a little) but takes rgb's colour, as a coat of paint over the same model and
 * texture: an armour recoloured, not lit over. A white highlight follows the sun, and a rim
 * glows in rgb where the surface turns from the eye, by a level from 0 (none) to
 * OPENRAC_MOBY_MATERIAL_PAINT_TOP in bits 8 to 11 (OPENRAC_MOBY_MATERIAL_PAINT_AT). Its glow
 * packets take rgb at their luminance. Render-only, as the others; the effects the moby makes
 * keep their colours (energy recolours them). A port older than 1.34 refuses it
 * (OPENRAC_HOOK_UNKNOWN). Since 1.34. */
#define OPENRAC_MOBY_MATERIAL_PAINT 5
/* The highest paint glow level (OPENRAC_MOBY_MATERIAL_PAINT_AT). Since 1.34. */
#define OPENRAC_MOBY_MATERIAL_PAINT_TOP 15
/* OPENRAC_MOBY_MATERIAL_PAINT with its rim glowing at `level` (0 to
 * OPENRAC_MOBY_MATERIAL_PAINT_TOP). Since 1.34. */
#define OPENRAC_MOBY_MATERIAL_PAINT_AT(level) \
    (OPENRAC_MOBY_MATERIAL_PAINT | ((uint32_t)(level) & 0xFu) << 8)
/* The bit of a moby_material value that says its paint carries an accent (bits 12 to 23 hold the
 * accent's colour, 4 bits a channel, red highest). Since 1.38. */
#define OPENRAC_MOBY_MATERIAL_PAINT_ACCENT 0x1000000u
/* Paint with an accent: OPENRAC_MOBY_MATERIAL_PAINT_AT(level), and the texels of the model that
 * are strongly saturated (a visor, a lamp, a stripe: the model's own coloured details, where the
 * rest is grey metal or cloth) drawn in `accent_rgb` (0xRRGGBB) instead of the body's `rgb`, a
 * little brighter, as a lit glass would be. The accent takes the texel's own brightness and the
 * moby's lighting, as the body does; the rim glows in the body's colour. The accent keeps the
 * top 3 bits of each channel (eight steps). A model with no such texels is painted as without the
 * accent. A port older than 1.38 refuses it (OPENRAC_HOOK_UNKNOWN): call
 * OPENRAC_MOBY_MATERIAL_PAINT_AT there. Since 1.38. */
#define OPENRAC_MOBY_MATERIAL_PAINT_ACCENT_AT(level, accent_rgb)    \
    (OPENRAC_MOBY_MATERIAL_PAINT_AT(level) | OPENRAC_MOBY_MATERIAL_PAINT_ACCENT \
     | ((((uint32_t)(accent_rgb) >> 20) & 0xFu) << 20)              \
     | ((((uint32_t)(accent_rgb) >> 12) & 0xFu) << 16)              \
     | ((((uint32_t)(accent_rgb) >> 4) & 0xFu) << 12))
/* The bit of a paint material (OPENRAC_MOBY_MATERIAL_PAINT_AT, with or without an accent) that
 * draws the effects the moby makes in the paint's rgb too, as energy draws them: the world quads
 * its draw callbacks draw and the particles tied to it (attached to it, naming it as their owner,
 * or made by a shot that weapon_look gave this paint) take rgb at their own brightness, brighter
 * and larger with the paint's level as energy's are with its level. The model is painted as
 * without the bit. A paint without it leaves the effects their colours. A port older than 1.39
 * refuses the bit (OPENRAC_HOOK_UNKNOWN), and weapon_look takes paint only since 1.39. Since
 * 1.39. */
#define OPENRAC_MOBY_MATERIAL_PAINT_EFFECTS 0x2000000u
/* What moby_copy_check says of a moby: OPENRAC_COPY_OK when moby_copy may copy it, else why not.
 * Since 1.25. */
#define OPENRAC_COPY_OK 0
/* Not an enemy: its class is not of the kind the game counts as one (the bestiary's, which the kill
 * streak counts). */
#define OPENRAC_COPY_NOT_ENEMY 1
/* Not one the level placed (the game made it), or one that gives no reward when it dies. */
#define OPENRAC_COPY_NOT_PLACED 2
/* The level's own data needs it alone: one of a set piece's group (a wave, an arena, a door that
 * opens when its group is defeated; Going Commando's squads of one class are not), named by the
 * level's scripts or by another moby, or naming another itself. */
#define OPENRAC_COPY_SCRIPTED 3
/* In the port's table of classes never copied: bosses, turrets, spawners, and the creatures a
 * level's own trade needs (Going Commando: Tabora's and Grelbin's crystal fields). */
#define OPENRAC_COPY_LISTED 4
/* Its data is larger than a copy may have. */
#define OPENRAC_COPY_NO_ROOM 5

/* The mobys one mod has a material on at once. Since 1.23. */
#define OPENRAC_MOBY_MATERIALS_MAX 1024
/* Fire a registered RAC1 weapon, on the game thread. Return nonzero when the
 * shot was made. The SDK then deducts ammo and starts the cooldown. */
typedef int (*openrac_rac1_weapon_fire_fn)(void* user, uint32_t item_id);

/* An existing mod can keep its own commerce or ammo rules. */
#define OPENRAC_RAC1_WEAPON_EXTERNAL_SHOP 1u
#define OPENRAC_RAC1_WEAPON_EXTERNAL_AMMO 2u
#define OPENRAC_RAC1_WEAPON_NO_HELD_MODEL 4u

typedef struct openrac_rac1_weapon {
    uint32_t size;
    uint32_t item_id;          /* native extension slot 1 or 36 */
    uint32_t presentation;     /* retail weapon providing native pose and default art */
    uint32_t icon;             /* zero uses the presentation weapon's icon */
    uint32_t capacity;         /* zero for unlimited ammunition */
    uint32_t initial_ammo;
    uint32_t ammo_per_shot;
    uint32_t ammo_price;       /* bolts per round at the normal vendor and PDA */
    uint32_t weapon_price;     /* zero if the weapon is granted by mod gameplay */
    uint32_t cooldown_ticks;
    uint32_t repeat_fire;      /* 0 once per press, 1 while held */
    uint32_t flags;
    float weapon_mesh_scale;   /* zero uses 1 */
    float weapon_preview_scale; /* optional scale for the pause 3D preview */
    float weapon_preview_z;     /* optional local z offset in the pause preview */
    const char* weapon_mesh;   /* optional mod-relative GLB for held and preview models */
    const char* ammo_mesh;     /* optional mod-relative GLB for the ammo previews */
    const char* display_name;  /* optional game-font label for Quick Select and Weapons */
    openrac_rac1_weapon_fire_fn fire;
    void* user;
    /* Optional. Local X, Y, Z rotations in radians for the pause weapon preview. */
    float weapon_preview_rotation[3];
    /* Optional. Icon key for the in-play ammunition box; zero uses `icon`. */
    uint32_t hud_icon;
} openrac_rac1_weapon;

/* The menus whose rows OpenRAC draws inside the game's own (openrac_api.menu_view, menu_row,
 * menu_rows_take), one bit each. OpenRAC's pages in the title's and the pause menu: Video, and the
 * mods' pages. Since 1.43. */
#define OPENRAC_MENU_PAGES 0x1u
/* The "MODS" label on each save made with mods, on the Load and Save pages: a row for each, its
 * `item` the save's slot from 0. Since 1.43. */
#define OPENRAC_MENU_SAVE_MARKS 0x2u

/* What a menu shows now (openrac_api.menu_view). Since 1.43. */
typedef struct openrac_menu_view {
    /* sizeof(openrac_menu_view), set by the mod. */
    uint32_t size;
    /* The rows on the screen (openrac_api.menu_row). */
    int32_t rows;
    /* A page longer than the screen scrolls: how many rows it has in all, and which of them is
     * row 0 on the screen. */
    int32_t total;
    int32_t first;
    /* The page's title, "" for none, and the question asked in place of its rows (its answers are
     * then the rows, or Cross for yes and Triangle for no when it has none), "" for none. UTF-8,
     * with the button tokens openrac_overlay.text draws. */
    const char* title;
    const char* question;
} openrac_menu_view;

/* openrac_menu_row.kind. Cross chooses it. Since 1.43. */
#define OPENRAC_MENU_ROW_BUTTON 0
/* A value Left and Right step. Since 1.43. */
#define OPENRAC_MENU_ROW_CHOICE 1
/* A line to read. Since 1.43. */
#define OPENRAC_MENU_ROW_TEXT 2

/* openrac_menu_row.flags. The cursor is on it. Since 1.43. */
#define OPENRAC_MENU_ROW_SELECTED 0x1u
/* Greyed out: it cannot be chosen or stepped now. Since 1.43. */
#define OPENRAC_MENU_ROW_DISABLED 0x2u
/* `x`, `y`, `width` and `height` say where OpenRAC puts it. Without this bit the game places the
 * row itself (Ratchet & Clank's pages) and they are 0. Since 1.43. */
#define OPENRAC_MENU_ROW_PLACED 0x4u

/* One row of a menu as OpenRAC shows it (openrac_api.menu_row). Since 1.43. */
typedef struct openrac_menu_row {
    /* sizeof(openrac_menu_row), set by the mod. */
    uint32_t size;
    /* An OPENRAC_MENU_ROW_BUTTON, _CHOICE or _TEXT value. */
    uint32_t kind;
    /* OPENRAC_MENU_ROW_SELECTED, _DISABLED and _PLACED bits. */
    uint32_t flags;
    /* Its place among all of the page's rows, from 0; a save mark's slot. */
    int32_t item;
    /* Its texts, UTF-8; `value` is "" for a row with none. */
    const char* label;
    const char* value;
    /* Its box in the game's 512 x 448 picture, as openrac_overlay's calls take it. */
    float x;
    float y;
    float width;
    float height;
} openrac_menu_row;

/* The states of an option of the port's menu (openrac_api.menu_option_set). Since 1.37. */
#define OPENRAC_MENU_OPTION_DEFAULT 0 /* the port's own choice */
#define OPENRAC_MENU_OPTION_ON 1      /* usable, even where the port greys it out */
#define OPENRAC_MENU_OPTION_OFF 2     /* greyed out: shown, but it cannot be changed */

/* Synchronous gameplay decisions, since 1.40. Values are not persisted. A mod
 * takes exclusive ownership of each requested kind until it unloads. The host
 * supplies original and alternate values; only value is an output. subject is
 * a game address, or zero where the decision has no object. index is a record,
 * menu slot or item ID, documented by the game's query-point catalogue. */
#define OPENRAC_PLAY_QUERY_CHALLENGE_AVAILABLE (1u << 0)
#define OPENRAC_PLAY_QUERY_ITEM_RESPAWN (1u << 1)
#define OPENRAC_PLAY_QUERY_REVISIT_BOLTS (1u << 2)
#define OPENRAC_PLAY_QUERY_REVISIT_XP (1u << 3)
#define OPENRAC_PLAY_QUERY_MENU_TEXT (1u << 4)
#define OPENRAC_PLAY_QUERY_MENU_DATA (1u << 5)
#define OPENRAC_PLAY_QUERY_MENU_ACTION (1u << 6)
#define OPENRAC_PLAY_QUERY_HERO_OVERRIDE (1u << 7)
#define OPENRAC_PLAY_QUERY_ALL 0xffu

typedef struct openrac_play_query {
    uint32_t size;
    uint32_t kind;
    int32_t level;
    openrac_gaddr subject;
    int32_t index;
    int32_t original;
    int32_t alternate;
    int32_t value;
} openrac_play_query;

typedef void (*openrac_play_query_fn)(void* user, openrac_play_query* query);

/* A service one mod offers others (openrac_api.service_provide, service_find): a table of the
 * providing mod's, a plain C struct of function pointers (and data) whose first member is its
 * `uint32_t size`, as openrac_api's is, so it grows at its end as the table does. Both mods include
 * the provider's header for it. The port keeps only the pointer: what the functions do, and on
 * which thread, is the provider's to say. Since 1.42. */
typedef struct openrac_service {
    /* sizeof(openrac_service), set by the caller. */
    uint32_t size;
    /* The version the provider offers (service_provide's `version`). */
    uint32_t version;
    /* The size the provider gave for its table. */
    uint32_t table_size;
    /* Padding; zero. */
    uint32_t reserved;
    /* The provider's table, valid until the program ends; null when service_find refuses. */
    const void* table;
    /* The provider's id. Valid until the program ends. */
    const char* provider;
} openrac_service;

/* The longest service name, in characters (openrac_api.service_provide). Since 1.42. */
#define OPENRAC_SERVICE_NAME_MAX 128

typedef struct openrac_api {
    /* sizeof(openrac_api) as the port was built: a newer port's is larger. Since 1.0. */
    uint32_t size;
    /* The port's interface version: at least what the mod was built for, else it is not loaded.
     * Since 1.0. */
    uint16_t api_major;
    uint16_t api_minor;

    /* The game's id, "rac1" (games/<game>/game.json). Since 1.0. */
    const char* game;
    /* The disc's version, "pal" or "ntsc". Since 1.0. */
    const char* version;
    /* OpenRAC's version, "0.9.0". Since 1.0. */
    const char* openrac_version;
    /* The platform, "macos-arm64", "linux-x86_64", "windows-x86_64", ... Since 1.0. */
    const char* platform;

    /* The base of game memory: game address a is memory + a. Fixed for the life of the program.
     * Since 1.0. */
    uint8_t* memory;

    /* Writes a line to the session's log, after the mod's id. `level` is an OPENRAC_LOG_* value.
     * Since 1.0. */
    void (*log)(openrac_mod* mod, int level, const char* text);

    /* Says why the mod refuses to load (status.json and the launcher show it). Only during
     * openrac_mod_load, which then returns non-zero. Since 1.0. */
    void (*fail)(openrac_mod* mod, const char* reason);

    /* Read the mod's settings (its manifest's "settings"; the values the launcher wrote). A key
     * the manifest does not declare, or of another type, gives 0, 0.0 or "". A string stays valid
     * for the life of the program. Since 1.0. */
    int (*setting_bool)(openrac_mod* mod, const char* key);
    int64_t (*setting_int)(openrac_mod* mod, const char* key);
    double (*setting_float)(openrac_mod* mod, const char* key);
    const char* (*setting_string)(openrac_mod* mod, const char* key);

    /* Takes the hook point `name` (games/<game>.h: its name and signature) for `replacement`, a
     * function of the hook point's signature, which `signature` spells. Sets `*original` to what
     * the replacement goes on to: the game's own function, or the replacement of a mod loaded
     * earlier, so the mod loaded last runs first. Returns OPENRAC_HOOK_OK or one of the other
     * OPENRAC_HOOK_* results. Only during openrac_mod_load. Since 1.0. */
    int (*hook)(
        openrac_mod* mod,
        const char* name,
        const char* signature,
        void* replacement,
        void** original
    );

    /* Calls `fn(user)` after each game tick, in load order. Returns 0, or non-zero when refused
     * (after openrac_mod_load). Only during openrac_mod_load. Since 1.0. */
    int (*on_frame)(openrac_mod* mod, openrac_frame_fn fn, void* user);

    /* Calls `fn(user, port, report, size)` for each pad report, before the game reads it, in load
     * order. Returns 0, or non-zero when refused (after openrac_mod_load). Only during
     * openrac_mod_load. Since 1.0. */
    int (*on_pad)(openrac_mod* mod, openrac_pad_fn fn, void* user);

    /* Returns a game function by its name in this disc's build ("func_001F9F90" on PAL,
     * "FUN_001f9dc8" on NTSC-U), as a host function to call with its signature; null when there is
     * none. Since 1.0. */
    void* (*function)(const char* name);

    /* Returns the function at a code address, in the level loaded now (a function pointer the game
     * keeps); null when there is none. Since 1.0. */
    void* (*function_at)(openrac_gaddr address);

    /* Return a global's address for the code loaded now: one of the executable's (guest.h,
     * OPENRAC_DATA), or of level `level`'s program (OPENRAC_LDATA). Ask each time: a level moves
     * its globals. Since 1.0. */
    openrac_gaddr (*relocate_data)(openrac_gaddr address);
    openrac_gaddr (*relocate_level_data)(int level, openrac_gaddr address);

    /* Returns the level whose program is loaded, -1 for none (the executable's). Since 1.0. */
    int (*loaded_level)(void);

    /* Gives `size` bytes (aligned to 16) of room on the game's stack for a call that takes the
     * address of a local, and keeps the stack as it was in `*saved`. Returns the room's address.
     * Pair each push with a stack_pop, innermost first. Since 1.0. */
    openrac_gaddr (*stack_push)(uint32_t size, openrac_gaddr* saved);

    /* Gives back what the matching stack_push took: `saved` is what it stored. Since 1.0. */
    void (*stack_pop)(openrac_gaddr saved);

    /* Returns the keyboard and mouse for the tick about to run. Never null: without a window (a
     * test, a server) nothing is held and nothing moves. Valid until the next tick. Since 1.2. */
    const openrac_input* (*input)(void);

    /* Takes `devices` (OPENRAC_INPUT_*) from the port: with OPENRAC_INPUT_KEYBOARD the port's own
     * keyboard table (WASD, Space, ...) no longer presses pad 0's buttons, and the mod presses
     * them through on_pad instead. A gamepad goes on as before; the port's window keys (F3, F11)
     * stay the port's. Returns 0, or OPENRAC_HOOK_TOO_LATE after openrac_mod_load. Since 1.2. */
    int (*take_input)(openrac_mod* mod, uint32_t devices);

    /* Asks for the cursor captured (`capture` 1: hidden, held in the window, motion relative, as
     * a game's mouse look wants it) or let go (0). Any time; the latest asking of any mod counts.
     * The port lets it go anyway while the window is not focused or its overlay is open, and takes
     * it back when the reason is gone and the mod still asks. Since 1.2. */
    void (*capture_mouse)(openrac_mod* mod, int capture);

    /* Returns what the port draws with (openrac_graphics). Never null: before
     * the window opens, and without one, its backend is OPENRAC_GRAPHICS_NONE.
     * Any time. Since 1.4. */
    const openrac_graphics* (*graphics)(void);

    /* Asks the port to draw views of the game besides the window's picture each
     * frame, through `source` (openrac_view_source).
     * A view source from a mod targeting API 1.19 or earlier keeps Vulkan on
     * the game's thread. From 1.20, the manifest's "vulkan_queue": true
     * declares native Vulkan access and selects game-thread rendering for the
     * session.
     * Returns OPENRAC_HOOK_OK, OPENRAC_HOOK_TAKEN when another mod has them,
     * OPENRAC_HOOK_UNKNOWN for a source without begin or end, or
     * OPENRAC_HOOK_TOO_LATE after openrac_mod_load. Since 1.4. */
    int (*on_views)(openrac_mod* mod, const openrac_view_source* source);

    /* Has the port make its Vulkan device through `setup`
     * (openrac_vulkan_setup) when the window opens, so that the mod can share
     * it. Without a window nothing is called.
     * Returns OPENRAC_HOOK_OK, OPENRAC_HOOK_TAKEN when another mod has it,
     * OPENRAC_HOOK_UNKNOWN for a setup too small, or OPENRAC_HOOK_TOO_LATE
     * after openrac_mod_load. Since 1.4. */
    int (*setup_vulkan)(openrac_mod* mod, const openrac_vulkan_setup* setup);
    /* Adds an entry named `label` (ASCII, up to 31 characters) to the game's front-end menu, which
     * opens a page of the mod's own: `fn(user, frame)` each frame it is open (openrac_menu_fn).
     * Ratchet & Clank has it in the title's Options list, after the port's own entries (Video,
     * and Planets with developer tools). A game whose front end the port does not know shows
     * none. Returns OPENRAC_HOOK_OK, OPENRAC_HOOK_UNKNOWN for no label or fn or past
     * OPENRAC_MENU_ENTRIES_MAX, or OPENRAC_HOOK_TOO_LATE after openrac_mod_load. Since 1.5. */
    int (*menu_entry)(openrac_mod* mod, const char* label, openrac_menu_fn fn, void* user);

    /* Fills the rectangle of `width` by `height` pixels whose top left is (x, y) on the menu page
     * (OPENRAC_MENU_WIDTH by OPENRAC_MENU_HEIGHT) with `rgba` (OPENRAC_RGBA), blended by its
     * alpha; what is outside the page is left out. Only during the mod's own menu callback;
     * ignored otherwise. Since 1.5. */
    void (*menu_rect)(openrac_mod* mod, int x, int y, int width, int height, uint32_t rgba);

    /* Writes `text` (ASCII; a newline starts a line below) on the menu page with its first
     * character's top left at (x, y), each character OPENRAC_MENU_CHAR_WIDTH by
     * OPENRAC_MENU_CHAR_HEIGHT times `size` (1 to 8), in `rgba`. Only during the mod's own menu
     * callback; ignored otherwise. Since 1.5. */
    void (*menu_text)(openrac_mod* mod, int x, int y, int size, uint32_t rgba, const char* text);

    /* Calls `fn(user, tick)` after the game's vertical-blank handlers have run, the port's tick
     * boundary, the only place the savestate calls below are accepted (openrac_tick_boundary_fn).
     * Returns OPENRAC_HOOK_OK, or OPENRAC_HOOK_TOO_LATE for no fn or after openrac_mod_load.
     * Since 1.6. */
    int (*on_tick_boundary)(openrac_mod* mod, openrac_tick_boundary_fn fn, void* user);

    /* The byte size of this port build's warm, same-process snapshot; 0 where the running game
     * has none (Ratchet & Clank PAL and NTSC have one). Since 1.6. */
    size_t (*savestate_size)(void);

    /* Captures a snapshot into `out`, `size` being savestate_size(). Only inside on_tick_boundary;
     * returns 0 on success. The bytes are private to this process and build, not for a cold
     * restore or another version. Since 1.6. */
    int (*savestate_save)(void* out, size_t size);

    /* Restores a snapshot savestate_save made, under the same constraints; returns 0 on success.
     * It may refuse when the runtime allocated new guest statics or strings since the snapshot,
     * because translated call sites cache those addresses in process memory. Since 1.6. */
    int (*savestate_load)(const void* data, size_t size);

    /* Makes a page of the game's own menus (OPENRAC_UI_OWN_BACK or 0 in `flags`), with nothing on
     * it yet (ui_set), whose events go to `fn(user, page, event)` (openrac_ui_fn). Returns the
     * page's id (0 or more), OPENRAC_HOOK_UNKNOWN for no fn or past OPENRAC_UI_PAGES_MAX, or
     * OPENRAC_HOOK_TOO_LATE after openrac_mod_load. Since 1.7. */
    int (*ui_page)(openrac_mod* mod, uint32_t flags, openrac_ui_fn fn, void* user);

    /* Adds an item named `label` to the title's main menu, after its own item `after`
     * (OPENRAC_UI_NEW_GAME, OPENRAC_UI_LOAD_GAME, OPENRAC_UI_OPTIONS), which opens the mod's
     * `page`. Two after the same item go in the order they were added. Returns OPENRAC_HOOK_OK,
     * OPENRAC_HOOK_UNKNOWN for an unknown `after`, no label, a page that is not the mod's, or past
     * OPENRAC_UI_MAIN_ITEMS_MAX, or OPENRAC_HOOK_TOO_LATE after openrac_mod_load. Since 1.7. */
    int (*ui_main_item)(openrac_mod* mod, const char* after, const char* label, int page);

    /* Puts `content` on the mod's `page` (openrac_ui_content), in place of what it had: shown at
     * once if the page is on the screen. Any time. The cursor stays on its item (on the last when
     * there are fewer, and off a TEXT). Returns OPENRAC_HOOK_OK, or OPENRAC_HOOK_UNKNOWN for a page
     * that is not the mod's or no content. Since 1.7. */
    int (*ui_set)(openrac_mod* mod, int page, const openrac_ui_content* content);

    /* While one of the mod's pages is on the screen: shows its `page`, a level under a page the
     * main menu opened or in place of one under it; a page that is on a level above goes back to
     * it. OPENRAC_UI_GO_BACK goes back a level, as Triangle does. Since 1.9 also while the title's
     * main menu itself is on the screen: shows the page one of the mod's main-menu items opens
     * (openrac_api.ui_main_item), as choosing the item does, so a mod brings the player back to
     * its page after a game it ended. Returns OPENRAC_HOOK_OK, or OPENRAC_HOOK_UNKNOWN when none
     * of the mod's pages (nor the main menu, for an item's page) is on the screen or the page is
     * not the mod's. Since 1.7. */
    int (*ui_open)(openrac_mod* mod, int page);

    /* While the mod's `page` is on the screen: asks `question` with the game's prompt box in place
     * of the list, the footer saying Cross is yes and Triangle no; the answer is an
     * OPENRAC_UI_ANSWER with `tag`. Returns OPENRAC_HOOK_OK, or OPENRAC_HOOK_UNKNOWN when the page
     * is not on the screen or another question is open. Since 1.7. */
    int (*ui_confirm)(openrac_mod* mod, int page, const char* question, uint32_t tag);

    /* Returns the item under the cursor of the mod's `page` (-1 for a page that is not the mod's),
     * after moving it to `item` when that is 0 or more and an item the cursor takes. Since 1.7. */
    int (*ui_cursor)(openrac_mod* mod, int page, int item);

    /* Plays one of the game's menu sounds (OPENRAC_UI_SOUND_*) while one of the mod's pages is on
     * the screen. Returns OPENRAC_HOOK_OK, or OPENRAC_HOOK_UNKNOWN otherwise. Since 1.7. */
    int (*ui_sound)(openrac_mod* mod, int sound);

    /* Fills `out` (its size set) with what the game is doing: its phase (OPENRAC_PLAY_*), its
     * level. Returns OPENRAC_HOOK_OK, or OPENRAC_HOOK_UNKNOWN for a game the port knows no play of
     * (phase OPENRAC_PLAY_NONE). Since 1.8. */
    int (*play_status)(openrac_play_status* out);

    /* The name of the game's level `level` ("Veldin"), or null for none. Since 1.8. */
    const char* (*level_name)(int level);

    /* Fills `out` (its size set) with the hero's pose as it is drawn now. Returns OPENRAC_HOOK_OK,
     * or OPENRAC_HOOK_UNKNOWN when there is no hero (no level, the hero not placed yet). Since
     * 1.8. */
    int (*hero_pose)(openrac_pose* out);

    /* Makes a figure in the level: a moby that looks like the hero, in his pose, drawn but never
     * running his logic, colliding with nothing and targeted by nothing, until figure_remove or the
     * level goes (a new play_status.loads). Returns its id (0 or more), or OPENRAC_HOOK_UNKNOWN
     * outside a level, past OPENRAC_FIGURES_MAX, or when the level has no room for a moby. Since
     * 1.8. */
    int (*figure_create)(openrac_mod* mod);

    /* Puts the mod's figure `id` in `pose`: where it is, its rotation and scale, and its animation
     * (a new seq blends into it; the figure animates by itself, at anim_speed nudged faster or
     * slower to keep to the pose's key and anim_time, and is put on the key only when more than a
     * few keys away). Each tick the mod wants it to move.
     * Returns OPENRAC_HOOK_OK, or OPENRAC_HOOK_UNKNOWN for a figure that is not the mod's or is
     * gone with its level (then the mod makes another). Since 1.8. */
    int (*figure_pose)(openrac_mod* mod, int id, const openrac_pose* pose);

    /* Takes the mod's figure `id` out of the level. Returns OPENRAC_HOOK_OK, or
     * OPENRAC_HOOK_UNKNOWN for one that is not the mod's (gone already). Since 1.8. */
    int (*figure_remove)(openrac_mod* mod, int id);

    /* From the front end (phase OPENRAC_PLAY_FRONT_END): starts a game, after this frame, as the
     * title's New Game and Load Game do: with `save` null a new game in `level` (0 the first);
     * otherwise the `size` bytes of `save` (a save as save_read or save_capture give it), which
     * continue in its own level, or in `level` when that is 0 or more. Nothing is written to the
     * memory card. Returns OPENRAC_HOOK_OK, OPENRAC_HOOK_TAKEN while a start or travel asked
     * before is still to happen, or OPENRAC_HOOK_UNKNOWN outside the front end, for a level the
     * game has not, or a save it does not take. Since 1.8. */
    int (*play_start)(openrac_mod* mod, int level, const void* save, size_t size);

    /* In a level with the player in control (phase OPENRAC_PLAY_PLAYING), and since 1.9 also in
     * its scenes and menus (OPENRAC_PLAY_SCENE, OPENRAC_PLAY_MENU: a cutscene, the pause menu, a
     * vendor): leaves it for `level`, after this frame, as the ship's travel does (the flight
     * between planets, then the level); -1 goes back to the title, as the pause menu's Quit Game
     * does (since 1.9).
     * Returns OPENRAC_HOOK_OK, OPENRAC_HOOK_TAKEN while a start or travel is still to happen, or
     * OPENRAC_HOOK_UNKNOWN otherwise. Since 1.8. */
    int (*play_travel)(openrac_mod* mod, int level);

    /* The game's progress now, as a save (the memory card's save file's bytes): written to `out`
     * when `size` is large enough. Returns its size in bytes (call with a null `out` to ask), or 0
     * when there is none (no game started). Since 1.8. */
    size_t (*save_capture)(void* out, size_t size);

    /* Fills `out` (its size set) with what the memory card's save `slot` holds. Returns 1 for a
     * save, 0 for an empty slot (or one the game would not load), -1 past the game's last slot.
     * Since 1.8. */
    int (*save_slot)(int slot, openrac_save_info* out);

    /* The bytes of the memory card's save `slot`, for play_start: written to `out` when `size` is
     * large enough. Returns their size, or 0 for no save there. Since 1.8. */
    size_t (*save_read)(int slot, void* out, size_t size);

    /* Fills `out` with the level's live mobys and its placed ones deleted (OPENRAC_MOBY_DEAD), at
     * most `max` of them (each one's size set by the port), in slot order, whatever menu is up. Returns how many there are (more than `max`: the rest left out); 0
     * outside a level. Since 1.9. */
    int (*moby_list)(openrac_moby* out, int max);

    /* Returns the slot of the placed moby `key` (openrac_moby.key, its record's index, not its
     * spawn id), or -1 if there is none (killed, or no such record). Since 1.9. */
    int (*moby_slot)(int key);

    /* Drives the moby in `slot` (`on` 1: its update no longer runs, the mod poses it) or lets it go
     * (0). A drive ends with its level. Returns OPENRAC_HOOK_OK, or OPENRAC_HOOK_UNKNOWN for no
     * moby there, or OPENRAC_HOOK_TAKEN when another mod drives it. Since 1.9. */
    int (*moby_drive)(openrac_mod* mod, int slot, int on);

    /* Puts the moby in `slot` in the pose `pose` gives (its position, rotation, scale when above 0,
     * and animation, as figure_pose does). Returns OPENRAC_HOOK_OK, or OPENRAC_HOOK_UNKNOWN for no
     * moby there. Since 1.9. */
    int (*moby_pose)(openrac_mod* mod, int slot, const openrac_moby* pose);

    /* Deletes the moby in `slot` as the game deletes one (a placed one stays dead until its level
     * loads again). Returns OPENRAC_HOOK_OK or OPENRAC_HOOK_UNKNOWN. Since 1.9. */
    int (*moby_kill)(openrac_mod* mod, int slot);

    /* Makes a moby of class `oclass` (one the level has) in `pose`, driven by the mod. Returns its
     * slot, or OPENRAC_HOOK_UNKNOWN (no level, no room, a class the level has not). Since 1.9. */
    int (*moby_spawn)(openrac_mod* mod, int oclass, const openrac_moby* pose);

    /* Returns the slot of the mod's figure `id` (figure_create), or of the hero's moby with -1;
     * -1 for none. Since 1.9. */
    int (*figure_slot)(openrac_mod* mod, int id);

    /* Calls `fn(user, slot, phase)` around each moby's update (openrac_moby_update_fn). One mod's.
     * Returns OPENRAC_HOOK_OK, OPENRAC_HOOK_TAKEN when another mod has it, or
     * OPENRAC_HOOK_TOO_LATE after openrac_mod_load. Since 1.9. */
    int (*on_moby_update)(openrac_mod* mod, openrac_moby_update_fn fn, void* user);

    /* Only in the gate's call before an update: for that update the hero is at `position`, and his
     * moby is the mod's figure `figure` (-1: his own), as another player would be there; put back
     * after it. Returns OPENRAC_HOOK_OK, or OPENRAC_HOOK_UNKNOWN outside that call. Since 1.9. */
    int (*hero_stand_in)(openrac_mod* mod, const float position[3], int figure);

    /* Calls `fn(user, &hit)` for each hit the game posts (openrac_hit_fn). One mod's. Returns as
     * on_moby_update. Since 1.9. */
    int (*on_moby_hit)(openrac_mod* mod, openrac_hit_fn fn, void* user);

    /* Posts `hit` to its victim as the game posts one (the victim's update reads it: an enemy
     * takes the damage, the hero is hurt), not told to on_moby_hit. Returns OPENRAC_HOOK_OK, or
     * OPENRAC_HOOK_UNKNOWN for no victim there. Since 1.9. */
    int (*moby_hit)(openrac_mod* mod, const openrac_hit* hit);

    /* Sets up to OPENRAC_EYES_MAX points (x, y, z each) besides the camera: the mobys within their
     * update distance of one run too (the world near other players). `count` 0 clears them.
     * Returns OPENRAC_HOOK_OK. Since 1.9. */
    int (*play_eyes)(openrac_mod* mod, const float* xyz, int count);

    /* Adds `add` to the player's bolts (0: none) and returns them. Since 1.9. */
    int (*bolts)(int add);

    /* While `on` (1), the level's mobys keep being updated under the game's pause menu and its
     * freeze dialogs, in the level's own mobys (the hero stays as the menu left it, and the picture
     * goes on as play_live_picture says): a game that plays with others never stops their world for a menu. 0: as the game
     * does. Returns OPENRAC_HOOK_OK, or OPENRAC_HOOK_UNKNOWN for a game without it. Since 1.9. */
    int (*play_overlay_pause)(openrac_mod* mod, int on);

    /* Returns the slot of the moby at game address `moby` (a hook point's argument), -1 for none.
     * Since 1.9. */
    int (*moby_slot_of)(openrac_gaddr moby);

    /* Skips the scene playing (a cutscene, the ship's landing or take-off, the flight between
     * planets) the way the game's own skip does, as Start does with the port's "Skip cutscenes":
     * for the next ticks, until the scene is over. For a party whose scenes end together. Returns
     * OPENRAC_HOOK_OK, or OPENRAC_HOOK_UNKNOWN for a game the port has no skip of. Since 1.9. */
    int (*play_skip)(openrac_mod* mod);

    /* Fills `out` (its size set) with what the hero wears and holds now (openrac_held), the pieces
     * in the game's slot order. Returns OPENRAC_HOOK_OK, or OPENRAC_HOOK_UNKNOWN when there is no
     * hero (as hero_pose) or the port knows no pieces of the game. Since 1.9. */
    int (*hero_held)(openrac_held* out);

    /* Has the mod's figure `id` wear and hold `held`: each piece a moby of its class on the
     * figure's joint (a loose one where it says), animated as it says, made when the level has its
     * class loaded or can load it beside the hero's own (a piece it cannot have is left out, the
     * hand's falling back to the wrench), taken off when left out of a later call, with the figure
     * or with its level. Call it each tick the figure is posed. Returns OPENRAC_HOOK_OK, or
     * OPENRAC_HOOK_UNKNOWN for a figure that is not the mod's or is gone. Since 1.9. */
    int (*figure_held)(openrac_mod* mod, int id, const openrac_held* held);

    /* The shots the hero fired since the last call (any mod's), oldest first: at most `max` into
     * `out` (each one's size set by the port), at most OPENRAC_SHOTS_MAX kept between calls.
     * Returns how many were written. Since 1.9. */
    int (*hero_shots)(openrac_shot* out, int max);

    /* Has the mod's figure `id` fire `shot` as the hero would: the game's own projectile and its
     * effects, owned by the figure, hitting and breaking nothing in this game (the shooter's game
     * tells what it hit). Returns OPENRAC_HOOK_OK, or OPENRAC_HOOK_UNKNOWN for a figure that is not
     * the mod's, or a weapon the port cannot fire for a figure. Since 1.9. */
    int (*figure_shot)(openrac_mod* mod, int id, const openrac_shot* shot);

    /* Shows `text` (one line, UTF-8) at the top of the game's picture until the mod shows another
     * or clears it (null or ""): what the game's own words cannot say, such as a party waiting for
     * its players. Returns OPENRAC_HOOK_OK. Since 1.9. */
    int (*play_notice)(openrac_mod* mod, const char* text);

    /* Adds an item named `label` to the Options page of the pause menu in a level, after the
     * game's own items (and the port's Video), which opens the mod's `page` (ui_page). Ratchet &
     * Clank: the page is a copy of the game's Camera options page, its title the page's and its
     * list a row per item, the label on the left and a choice's value on the right, a few rows at
     * a time; the game's cursor, sounds and Triangle (back to Options, but for OPENRAC_UI_OWN_BACK
     * and while a question is open, which Triangle answers no); a question (ui_confirm) is the
     * title with two rows, Yes and No; the footer is the game's. ui_open swaps another of the
     * mod's pages into its place, ui_cursor only reads the cursor and ui_sound plays nothing
     * there. Two go in the order they were added. Returns OPENRAC_HOOK_OK, OPENRAC_HOOK_UNKNOWN
     * for no label, a page that is not the mod's, or past OPENRAC_UI_PAUSE_ITEMS_MAX, or
     * OPENRAC_HOOK_TOO_LATE after openrac_mod_load. Since 1.9. */
    int (*ui_pause_item)(openrac_mod* mod, const char* label, int page);

    /* The in-level scene playing now: a cutscene of the level's own, which the game starts from
     * the level's mobys (a person spoken to, a place reached, a level's opening) or play_scene
     * started; not a movie, a slideshow, the ship's landing and take-off, or a scene the pause
     * menu plays again for its player. Returns its number in the level (the game's
     * own, the same in every game of that level), or -1 with none playing; `frame` (when not null)
     * gets how many of the scene's frames have played. Since 1.9. */
    int (*scene_playing)(int* frame);

    /* Starts the level's scene `scene` (scene_playing's number) as the game's own trigger does,
     * from its start: its actors made, its camera, sound and music, the hero held until it ends
     * (or is skipped: play_skip). It starts at the end of a tick with the player in control in the
     * level (OPENRAC_PLAY_PLAYING, the hero alive); asked before that (a menu up, another scene
     * playing), the request waits, until it starts, the level is left or loaded again, or another
     * call replaces it (-1 drops it). For a party whose games play the same scenes. Returns
     * OPENRAC_HOOK_OK, or OPENRAC_HOOK_UNKNOWN outside a level, or for a game the port starts no
     * scenes of. Since 1.9. */
    int (*play_scene)(openrac_mod* mod, int scene);

    /* Hides the moby in `slot` from drawing (`hidden` 1), as the game hides
     * one, or shows it again (0); the game's own update may change it again
     * (one a mod drives keeps it). Since 1.18, a piece the hero holds
     * (hero_held) stays hidden while it is in that slot, though the game shows
     * his pieces again each tick: for a mod's own model in its place
     * (prop_attach). Listed with OPENRAC_MOBY_HIDDEN while hidden. Returns
     * OPENRAC_HOOK_OK, or OPENRAC_HOOK_UNKNOWN for no moby there. Since 1.9. */
    int (*moby_hide)(openrac_mod* mod, int slot, int hidden);

    /* Fills `out` (its size set by the mod) with the last deletion the game made of the moby in
     * `slot` in this level load: whose update did it, or a mod. For a mod that wants to know why a
     * moby left the level (a spawned one's slot is used again: ask on the tick it went). Returns
     * OPENRAC_HOOK_OK, or OPENRAC_HOOK_UNKNOWN for none seen (none, or it left the level some
     * other way). Since 1.9. */
    int (*moby_deletion)(int slot, openrac_moby_deletion* out);

    /* Writes where the game's camera is (x, y, z, the level's units) into `out`: the level's,
     * also under a pause menu whose own camera is no place in the level. Returns
     * OPENRAC_HOOK_OK, or OPENRAC_HOOK_UNKNOWN outside a level. Since 1.9. */
    int (*camera_position)(float out[3]);

    /* Fills `out` (its size set by the mod) with how the game ran the level's mobys in the last
     * tick (the run list's camera, what the last menu update did) and the moby in `slot` (-1: none)
     * in it (openrac_moby_run). Returns OPENRAC_HOOK_OK, or OPENRAC_HOOK_UNKNOWN outside a level or
     * for a game without it. Since 1.9. */
    int (*moby_run)(int slot, openrac_moby_run* out);
    /* Adds a tab `title` to OpenRAC's menu (the overlay the player opens over the game), after the
     * port's own tabs, its items as rows drawn as the port's own. `title`, item labels, shortcuts
     * and groups are copied. Selections are queued for the mod and retrieved from its
     * tick-boundary callback; this never calls mod code from UI drawing. Items may be placed in
     * groups (each a card under its heading), and use nonzero mod-defined action ids. Returns
     * OPENRAC_HOOK_OK, OPENRAC_HOOK_TAKEN for a duplicate title or action, OPENRAC_HOOK_UNKNOWN
     * for invalid items, or OPENRAC_HOOK_TOO_LATE unless called during openrac_mod_load. Since 1.10. */
    int (*developer_menu)(
        openrac_mod* mod,
        const char* title,
        const openrac_developer_menu_item* items,
        uint32_t item_count
    );

    /* Returns and removes the next queued action for this mod, or 0 if none. Only from its
     * on_tick_boundary callback. Since 1.10. */
    uint32_t (*take_developer_menu_action)(openrac_mod* mod);

    /* Changes a registered item's label, copying `label`. Only from this mod's tick-boundary
     * callback. Since 1.10. */
    int (*developer_menu_set_label)(openrac_mod* mod, uint32_t action, const char* label);

    /* A folder of the mod's own for the files it keeps (a seed, a list of games played): in the
     * player's data folder beside the memory cards, made by the port, kept across runs and the
     * mod's updates, and never shared with another mod. Its path in UTF-8, valid until the mod is
     * unloaded; null when there is none (a session without a data folder, or it cannot be made).
     * Since 1.11. */
    const char* (*data_dir)(openrac_mod* mod);

    /* The memory card slot of the game in progress (openrac_api.save_slot's numbers): the save it
     * was loaded from (Load Game) or last saved to. -1 for none: at the title, while a level loads,
     * a new game not saved yet, a game started by play_start, or a game without slots. Since 1.11. */
    int (*save_slot_current)(void);

    /* The hero put in a pose by the mod that has taken his update (Ratchet & Clank: the hook point
     * rac1.player.update), from its replacement, which then does not call the original: his place,
     * rotation (radians, z the yaw; all three) and velocity (units a second, as hero_pose gives it);
     * his animation, a new `seq` started through the game's own (Ratchet: set_hero_animation, the
     * pose's `frame` its first key, blending in over 4 ticks) and `anim_speed` his animation's
     * speed (0 holds it); then what the game's update does after his movement to show him: his
     * animation moved on, his moby and its matrices from the pose, what he holds, his drawing. The
     * pose's state, health, item and scale are not read, and of its flags only
     * OPENRAC_POSE_ON_GROUND and OPENRAC_POSE_IN_AIR. In a level with the hero there, and only the
     * mod holding that hook point: else OPENRAC_HOOK_UNKNOWN. Since 1.12. */
    int (*hero_set_pose)(openrac_mod* mod, const openrac_pose* pose);

    /* The collision triangles inside the box [lo, hi] (the game's units): the level's collision
     * whose triangle's bounds meet the box, cell by cell (z, y, x, each from low to high), each
     * cell's faces in the game's order, then the meshes of the mobys with collision whose bounding
     * sphere meets it, by slot, as they are placed now. The same box in the same world gives the
     * same triangles in the same order. Up to `max` into `out`; returns how many there are (more
     * than `max`: the rest left out), 0 outside a level. Reads the game's data only: no query of the
     * game's is made, nothing of its state changes. Moby primitives (spheres and capsules on a
     * creature's joints) are not triangles and are left out. Since 1.12. */
    int (*collision_triangles)(
        const float lo[3], const float hi[3], openrac_collision_triangle* out, int max
    );

    /* A prop: a mesh of the mod's (`mesh_path`, a .glb inside the mod's folder, or since 1.35
     * "pack:<path>" inside pack_folder's, read as the meshes of an assets classes.json are) drawn
     * in the level loaded, by the renderer each frame, at the pose prop_pose last gave it; not a moby of the game's: nothing collides
     * with it and the game never sees it. Hidden until it is first posed. At most
     * OPENRAC_PROPS_MAX for all mods; it goes with its level (prop_pose then answers
     * OPENRAC_HOOK_UNKNOWN, and the mod makes another). The first prop of a mesh in a level load
     * has the port read the mesh and add it to the level that is up when the next frame is
     * captured (the level is not read again; the cost is that of the mesh); a mesh stays until
     * the level is left, and the next level load starts without it. Memory: a mesh costs the
     * process about 0.2 to 0.3 MB of working set for the small meshes measured (40 boxes +10 MB,
     * 72 effect sprites and model parts +13 MB, 6 dense 4000-triangle spheres +2 MB); a larger mesh
     * costs more, in proportion to its size. The graphics memory is not counted in that. Returns its
     * id (0 or more), or OPENRAC_HOOK_UNKNOWN outside a level, for a path outside the mod's folder or
     * a file that is not there, past OPENRAC_PROPS_MAX, or for a new mesh past OPENRAC_PROP_MESHES_MAX
     * in one level load. Since 1.12. */
    int (*prop_create)(openrac_mod* mod, const char* mesh_path);
    /* Places a prop of the mod's (openrac_prop_pose). OPENRAC_HOOK_UNKNOWN for a prop that is not
     * the mod's or went with its level, or a pose with a value that is not a number. Since 1.12. */
    int (*prop_pose)(openrac_mod* mod, int id, const openrac_prop_pose* pose);
    /* Hides the prop (hidden 1) or shows it again at its pose (0). Since 1.12. */
    int (*prop_hide)(openrac_mod* mod, int id, int hidden);
    int (*prop_remove)(openrac_mod* mod, int id);

    /* A sound of the mod's: `path`, a .wav (PCM, 8, 16, 24 or 32 bits, or float; mono or stereo)
     * or .ogg (Vorbis) inside the mod's folder, read whole ("pack:<path>": inside pack_folder's,
     * since 1.35). Returns its id (0 or more), or OPENRAC_HOOK_UNKNOWN for a path outside the
     * folder, a file it cannot read, without a sound output, or past OPENRAC_SOUNDS_MAX. Kept until
     * the program ends. Since 1.12. */
    int (*sound_load)(openrac_mod* mod, const char* path);
    /* Plays a loaded sound, mixed with the game's at the game's sound volume (its effects' group:
     * the Options page's Sound volume, as the game lowers it in its menus): `volume` 0 to 1 (more
     * is louder still), `pitch` the speed it plays at (1 its own, 2 an octave up), `loop` non-zero
     * to play it over and over until sound_stop. Returns the voice (above 0), or 0 when no voice is
     * free (OPENRAC_SOUND_VOICES_MAX for all mods) or the sound is not the mod's. Since 1.12. */
    uint32_t (*sound_play)(openrac_mod* mod, int sound, float volume, float pitch, int loop);
    /* A voice's volume and pitch from now on. OPENRAC_HOOK_UNKNOWN for a voice that has ended or
     * is not the mod's. Since 1.12. */
    int (*sound_set)(openrac_mod* mod, uint32_t voice, float volume, float pitch);
    /* Stops a voice of the mod's (one that has ended, or another mod's: nothing). Since 1.12. */
    void (*sound_stop)(openrac_mod* mod, uint32_t voice);

    /* Turns and moves joints of the hero on top of his animation (openrac_joint_offset): the
     * `count` offsets replace the mod's last ones and stay until the next call; 0 (or `joints`
     * null) takes them off. Every mod's offsets apply together, each mod's composed after those of
     * the mods that set theirs before it. His drawing, shadow and what he carries follow.
     * OPENRAC_HOOK_UNKNOWN outside a level, or past OPENRAC_JOINT_OFFSETS_MAX (for one call, or for
     * all mods together). Since 1.12; the first ports with it (to SDK 1.14.0) take them only from
     * the holder of the hero's update hook (as hero_set_pose), OPENRAC_HOOK_UNKNOWN for another. */
    int (*hero_set_joints)(openrac_mod* mod, const openrac_joint_offset* joints, int count);

    /* Fills `out` (its size set by the mod) with the camera the game made itself for the last
     * view it built in the level (before a mod's camera_set goes over it). Returns
     * OPENRAC_HOOK_OK, or OPENRAC_HOOK_UNKNOWN outside a level or before its first view. Since
     * 1.12. */
    int (*camera_view)(openrac_camera* out);
    /* Puts the game's camera where `camera` says, from the next view the game builds on: the
     * picture, the sky and what the game's logic reads of its camera (the hero walks along the
     * view). The game's own camera goes on underneath (camera_view). It stays until the mod calls
     * this with null, or the level goes; under the pause menu the menu's own camera is kept. One
     * mod at a time: OPENRAC_HOOK_TAKEN while another mod holds the camera, OPENRAC_HOOK_UNKNOWN
     * outside a level or for rows that are not unit vectors at right angles. Since 1.12. */
    int (*camera_set)(openrac_mod* mod, const openrac_camera* camera);

    /* Draws heat haze (openrac_haze) over the picture, behind the HUD: the `count` patches replace
     * the mod's last ones and stay until the next call; 0 (or `patches` null) takes them off. They
     * go with the level. OPENRAC_HOOK_UNKNOWN outside a level, past OPENRAC_HAZE_MAX for all mods,
     * or for a patch with a value that is not a number, or a radius or strength below 0. Since
     * 1.12. */
    int (*haze_set)(openrac_mod* mod, const openrac_haze* patches, int count);

    /* Shows lines of text in the game's HUD (openrac_hud_text): the `count` lines replace the
     * mod's last ones and stay until the next call; 0 (or `lines` null) takes them off. They go
     * with the level. OPENRAC_HOOK_UNKNOWN outside a level, past OPENRAC_HUD_TEXTS_MAX for all
     * mods, or for a line whose text has no end, or whose place or scale is out of range or not a
     * number. Since 1.12. */
    int (*hud_text_set)(openrac_mod* mod, const openrac_hud_text* lines, int count);

    /* Plays one of the hero's own sounds, the game's, on him (Ratchet & Clank: entry `sound` of
     * Ratchet's class sound table; 26 his jump, 36 his double jump, 27 and 53 his wrench swing, 13
     * landing on a rail, 0 the rail grind's loop). `loop` 1 plays it until hero_sound_stop (or the
     * level or the mod goes). Its voice (0 up), or -1 outside a level, past the table or with no
     * voice free. Since 1.12. */
    int (*hero_sound_play)(openrac_mod* mod, int sound, int loop);

    /* Stops a voice hero_sound_play gave, if it still plays on the hero. Since 1.12. */
    void (*hero_sound_stop)(openrac_mod* mod, int voice);

    /* Takes `damage` hit points from the hero as a hit of the game's does, his health shown on the
     * HUD (Ratchet & Clank: hero_change_health, at most 1 a hit). Not below 0, and his death is
     * not started: that is his own update's, so a mod that has taken it hands a last hit to the
     * game (on_moby_hit returning 0). His health after, or -1 outside a level. Since 1.12. */
    int (*hero_hurt)(openrac_mod* mod, int damage);

    /* Touch pad action buttons (docs/port/MODS.md, "Touch controls").
     * touch_define adds a set of buttons, the same JSON as a manifest's "touch"
     * file. It adds to the game's contexts or makes new ones.
     * OPENRAC_HOOK_UNKNOWN for bad JSON. Since 1.13. */
    int (*touch_define)(openrac_mod* mod, const char* json);

    /* Adds the SVG icon `name`. #ff8000 is drawn in the game's accent, the rest
     * white. OPENRAC_HOOK_UNKNOWN for no name or bad SVG. Since 1.13. */
    int (*touch_icon)(openrac_mod* mod, const char* name, const char* svg);

    /* Shows the buttons of `context` instead of the game's (a mod's vehicle or
     * mini-game). Null or "" ends it. If several mods push, the last one wins.
     * Since 1.13. */
    void (*touch_push)(openrac_mod* mod, const char* context);

    /* Turns a hint on (`on` 1) or off. Buttons with that "when" show while it
     * is on. Since 1.13. */
    void (*touch_hint)(openrac_mod* mod, const char* hint, int on);

    /* The mods loaded this run, in load order: how many, and mod `index` (0 up) into `out`, whose
     * `size` the caller sets. Returns OPENRAC_HOOK_OK, or OPENRAC_HOOK_UNKNOWN past the last.
     * Since 1.14. */
    int (*mod_count)(void);
    int (*mod_entry)(int index, openrac_mod_entry* out);

    /* Setting `setting` (0 up, in its manifest's order) of mod `index` into `out`, whose `size` the
     * caller sets. Returns OPENRAC_HOOK_OK, or OPENRAC_HOOK_UNKNOWN past the last. Since 1.14. */
    int (*mod_setting)(int index, int setting, openrac_mod_setting* out);

    /* The rules this mod plays by in this game, for a party whose host this game is: at most
     * OPENRAC_PARTY_RULES_MAX bytes of the mod's own format, and `text`, a line or more (\n between
     * them) saying them to a player ("Bolts x2\nChaos on"). Publish again when they change. Nothing
     * reads them but a mod that carries them to other games, and with no party they change nothing.
     * Returns OPENRAC_HOOK_OK, or OPENRAC_HOOK_UNKNOWN for no data or too much. Since 1.14. */
    int (*party_rules_publish)(openrac_mod* mod, const void* data, uint32_t size, const char* text);

    /* The rules mod `index` published: copies up to `size` bytes to `out` and returns how many there
     * are, -1 for none published. `*version` (when not null) grows with each publish. Since 1.14. */
    int (*party_rules_read)(int index, void* out, uint32_t size, uint32_t* version);

    /* The words mod `index` published with its rules, "" for none. Valid until it publishes again.
     * Since 1.14. */
    const char* (*party_rules_text)(int index);

    /* Calls `fn(user, data, size)` when the host's rules for this mod reach this game. One a mod.
     * Returns 0, or non-zero when refused (after openrac_mod_load). Only during openrac_mod_load.
     * Since 1.14. */
    int (*on_party_rules)(openrac_mod* mod, openrac_party_rules_fn fn, void* user);

    /* Hands mod `index` the host's rules, as it published them there (null and 0: there are none any
     * more). Returns OPENRAC_HOOK_OK, or OPENRAC_HOOK_UNKNOWN for a mod past the last, one that takes
     * no rules, or too much. Since 1.14. */
    int (*party_rules_deliver)(int index, const void* data, uint32_t size);

    /* While on, what a mod makes the game do is another player's doing passed on, already decided in
     * that player's game (an item that player got, given here too): a mod that changes what the game
     * gives lets it through as it is. `party_replaying` reads it. Since 1.14. */
    void (*party_replay)(int on);
    int (*party_replaying)(void);

    /* ---- Interface 1.14. Each call answers OPENRAC_HOOK_UNKNOWN (0, or a size of 0) in a port that
     * does not have it yet; a mod tests the feature before it depends on it. ---- */

    /* What the game's memory card writes do while a party plays (OPENRAC_CARD_*): in a mode that
     * discards or redirects, a player's own saves stay as they were, and the game saves as it does
     * when loaded from the card. `folder`, one word of letters, digits or '_', names the card
     * folder of mode OPENRAC_CARD_REDIRECT beside the game's own ("coop": <game's folder>-coop),
     * ignored otherwise. One mod holds the filter. Returns OPENRAC_HOOK_OK, OPENRAC_HOOK_UNKNOWN
     * for a mode or folder the port refuses, or for OPENRAC_CARD_PASS OPENRAC_HOOK_TAKEN while a
     * write of the party's still runs: ask again, the filter stays on till then. Since 1.14. */
    int (*card_filter)(openrac_mod* mod, int mode, const char* folder);

    /* The slot the game's next card write goes to in the folder card_filter redirects to, in place
     * of the one the game chose (-1: the game's). Since 1.14. */
    int (*card_slot_hint)(openrac_mod* mod, int slot);

    /* Writes `size` bytes (a save as save_capture gives it) as slot `slot` of the redirect folder,
     * as the game would have written it, the save before it kept; refused for bytes the game would
     * not read, wherever they came from. Since 1.14. */
    int (*coop_save_write)(openrac_mod* mod, int slot, const void* bytes, uint32_t size);

    /* save_slot and save_read for the saves in the card folder `folder` ("" is the game's own).
     * Since 1.14. */
    int (*save_slot2)(const char* folder, int slot, openrac_save_info* out);
    size_t (*save_read2)(const char* folder, int slot, void* out, size_t size);

    /* The game's shared progress section `tag` (OPENRAC_SHARED_*: gold weapons, skill points, the
     * levels' flags) read into `out`, returning its size, or -1 for none; and given from other
     * players' games: `data` merged in, upward only and without a sound or a banner. Since 1.14. */
    int (*shared_read)(int tag, void* out, uint32_t size);
    int (*shared_give)(int tag, const void* data, uint32_t size);

    /* The 16 bytes (OPENRAC_MISSION_STATE_SIZE) of the mission state the game keeps for level
     * `level`, and the same merged back, upward only (a byte done stays done). The copy the level
     * took when it loaded is left as it is: the game reads it as "not done on arrival". Since 1.14. */
    int (*mission_state_read)(int level, uint8_t* out);
    int (*mission_state_write)(int level, const uint8_t* in);

    /* Puts the hero at `position` (x, y, z) facing `yaw`, its speed cleared, with OPENRAC_PLACE_*
     * `flags`, in a level; a place asked for in a menu, a scene or on a ride waits until the player
     * is in control, on foot, and goes with the level. OPENRAC_HOOK_OK says it was asked, not done:
     * the hero's pose says when he is there, and with OPENRAC_PLACE_BESIDE, where no spot beside
     * the position has ground, he never goes. Since 1.14. */
    int (*hero_place)(openrac_mod* mod, const float position[3], float yaw, uint32_t flags);

    /* Holds the hero as a grab does, controls locked, playing animation `animation` (below 0: the
     * hold's own), with OPENRAC_GRAB_* `flags`, once the player is in control and on foot, until
     * hero_release or the game's own end of it (he dies, or the level goes); and lets go. Asked, not
     * done: the hero's pose says when he is held. Since 1.14. */
    int (*hero_grab)(openrac_mod* mod, int animation, uint32_t flags);
    int (*hero_release)(openrac_mod* mod);

    /* Brings a dead hero back where it fell, or at `position` when not null, or does what
     * OPENRAC_REVIVE_* `flags` say. Since 1.14. */
    int (*hero_revive)(openrac_mod* mod, const float position[3], uint32_t flags);

    /* Calls `fn(user, overlay)` once a frame to draw over the game (openrac_overlay), while a level
     * is in play: on_overlay_phases (1.31) draws over menus too. One a mod. Only during
     * openrac_mod_load. Since 1.14. */
    int (*on_overlay)(openrac_mod* mod, openrac_overlay_fn fn, void* user);

    /* hero_shots and figure_shot with openrac_shot2. Since 1.14. */
    int (*hero_shots2)(openrac_shot2* out, int max);
    int (*figure_shot2)(openrac_mod* mod, int id, const openrac_shot2* shot);

    /* moby_list with openrac_moby2. Since 1.14. */
    int (*moby_list2)(openrac_moby2* out, int max);

    /* Calls `fn(user, id, started)` when a camera script starts or ends in this game (one a mod,
     * only during openrac_mod_load, once a tick). And shows a script of another game here: from
     * the end of this tick, only the camera, the player's control stays his; `id` as `fn` had it,
     * camera_script_show gives its views. OPENRAC_CAMERA_SCRIPT_END hands the camera back eased,
     * OPENRAC_CAMERA_SCRIPT_CUT behind the hero at once. Asked in first person or with a script of
     * this game's playing it does not start: camera_script_show then answers
     * OPENRAC_HOOK_UNKNOWN, as it does once the game has taken the camera away. Since 1.14. */
    int (*on_camera_script)(openrac_mod* mod, openrac_camera_script_fn fn, void* user);
    int (*camera_script_play)(openrac_mod* mod, int id);

    /* Reserved for play_scene from frame `start_frame` of the scene. No port does this: a scene is read
     * from the disc as it plays and cannot start part way, so it answers OPENRAC_HOOK_UNKNOWN.
     * Since 1.14. */
    int (*play_scene_from)(openrac_mod* mod, int scene, int start_frame);

    /* Whether the picture behind the game's pause menus is the world still running (`on` 1, as it
     * is until asked otherwise) or stands as the menu found it (0), when play_overlay_pause is on:
     * the mobys go on either way. Returns OPENRAC_HOOK_OK, or OPENRAC_HOOK_UNKNOWN for a game
     * without it. Since 1.14. */
    int (*play_live_picture)(openrac_mod* mod, int on);

    /* Calls `fn(user, slot, key)` when the metal detector finds a buried moby (one a mod, only
     * during openrac_mod_load). Since 1.14. */
    int (*on_metal_detect)(openrac_mod* mod, openrac_metal_detect_fn fn, void* user);

    /* The data packs that change the game this run, in the order they apply: how many and their
     * digest, and entry `index` (0 up). A pack holding the same has the same digest on any disc.
     * Since 1.14. */
    int (*packs_info)(openrac_packs_info* out);
    int (*packs_entry)(int index, openrac_pack_entry* out);

    /* Puts `text` (UTF-8) on the system clipboard. Since 1.14. */
    int (*clipboard_set)(const char* text);

    /* Opens `url` in the system's handler; only a mod code's link (openrac://modset/...) is
     * accepted. Ask the player first: a button of the mod's own page is that asking. Returns
     * OPENRAC_HOOK_OK when it went to the system. Since 1.14. */
    int (*open_link)(const char* url);

    /* The world this game's disc belongs to, as text into `out` (`size` bytes, ending in a zero):
     * two discs with the same text have levels, items and classes that mean the same. Returns its
     * length, or 0 when the port does not say. Since 1.14. */
    int (*world_family)(char* out, uint32_t size);

    /* A key that stays the same for this installation across runs and is not its owner's name, as
     * text into `out` (as world_family): for a host that bans a player. Since 1.14. */
    int (*identity_key)(char* out, uint32_t size);

    /* What must agree for two games to share `level`, as a number into `out`: its placed things,
     * their order and places, and none of what each game runs by itself. Two games of one
     * world_family with another number cannot share that level. Returns OPENRAC_HOOK_OK, or
     * OPENRAC_HOOK_UNKNOWN for a level not loaded or a game that does not say. Since 1.14. */
    int (*sim_digest)(int32_t level, uint32_t* out);

    /* How many of the game's own saves have reached the redirect folder since the program
     * started: it moving says the game has just saved. Since 1.14. */
    uint32_t (*card_saves)(void);

    /* A short text kept beside slot `slot` of the redirect folder (under 1024 bytes), and read back
     * from the card folder `folder` into `out`, its length returned, 0 for none: what a mod has to
     * remember of a slot; the launcher shows nothing of it but what is documented there. Since 1.14. */
    int (*card_note_write)(openrac_mod* mod, int slot, const char* text);
    int (*card_note_read)(const char* folder, int slot, char* out, uint32_t size);

    /* The folder the mods are in, <data>/plugins, as text into `out` (`size` bytes, ending in a
     * zero): the launcher's file for the game, modset.json, is there. Returns its length, or 0 when
     * there is none or it does not fit. Since 1.14. */
    int (*plugins_folder)(char* out, uint32_t size);

    /* The view of the camera script running in this game: where the camera is and its rotation
     * (radians, x y z, as the game's), into `eye` and `rotation`, and where its moby is into
     * `where`; `stand_in`, when not null, says it runs for another player standing in
     * (hero_stand_in): this game's camera is not in it, and these are the views it would have
     * shown. OPENRAC_HOOK_UNKNOWN with none. Since 1.14. */
    int (*camera_script_view)(float eye[3], float rotation[3], float where[3], int* stand_in);

    /* The view of the script shown here by camera_script_play, each tick. Returns
     * OPENRAC_HOOK_OK while it is asked for or up, else OPENRAC_HOOK_UNKNOWN. Since 1.14. */
    int (*camera_script_show)(openrac_mod* mod, const float eye[3], const float rotation[3]);
    /* While the hero is held (hero_grab), he goes on towards `position`, a share of the way a tick,
     * facing `yaw`. Since 1.14. */
    int (*hero_hold_at)(openrac_mod* mod, const float position[3], float yaw);

    /* hero_stand_in, for the update of a moby that looks at more of the hero than where he is: it
     * also sees `as`'s state, health and flags. Since 1.14. */
    int (*hero_stand_in_as)(openrac_mod* mod, const openrac_stand_in* as, int figure);

    /* Only in the gate's call after an update under a stand-in: what the update did to the hero who
     * stood in. A stand-in's hero is never this game's: what an update does to him, its state, its
     * health, a kill, a place, stays there and ends here. Since 1.14. */
    int (*hero_stand_in_read)(openrac_mod* mod, openrac_stand_in* out);

    /* Writes into `blocked` whether the level's own walls and ground stand on the straight line
     * between two points (the level's units): 1 for blocked, 0 for clear. Mobys do not count, a
     * door among them. The game sees no query, so it may be asked at any time. Returns
     * OPENRAC_HOOK_OK, or OPENRAC_HOOK_UNKNOWN outside a level. Since 1.14. */
    int (*level_line)(const float from[3], const float to[3], int* blocked);
    /* Clears the flags of level `level`'s mission state that `flags` (OPENRAC_MISSION_STATE_SIZE
     * bytes, nonzero for each) names; mission_state_write sets them again. Returns OPENRAC_HOOK_OK,
     * or OPENRAC_HOOK_UNKNOWN outside a level or for a port without it. Since 1.14. */
    int (*mission_state_clear)(int level, const uint8_t* flags);

    /* Set the mod's setting `key` (its manifest's) to `value`, as an options
     * page of the mod's own would: the setting_* calls answer it from now on,
     * and it is written into the launcher's list of mods (plugins.json), so the
     * launcher shows it and the next start has it. The value is checked as the
     * launcher checks the list: the setting's type (setting_set_bool for
     * "bool", _int for "int", _float for "float", _string for "choice",
     * "string" and "keybind"), its range, its choices, its length and its
     * binds. Returns OPENRAC_HOOK_OK, or OPENRAC_HOOK_UNKNOWN for a key the
     * manifest does not declare, a setting of another type or a value it
     * refuses. A list that cannot be written (purist mode, none, a disk that
     * refuses) keeps the value for this run, and the log says why. Since 1.15.
     */
    int (*setting_set_bool)(openrac_mod* mod, const char* key, int value);
    int (*setting_set_int)(openrac_mod* mod, const char* key, int64_t value);
    int (*setting_set_float)(openrac_mod* mod, const char* key, double value);
    int (*setting_set_string)(openrac_mod* mod, const char* key,
                              const char* value);

    /* Calls `fn(user)` after the tick in which the mod's settings changed from
     * outside the game: the launcher's list of mods written while the game
     * runs, which the port looks at about once a second. The setting_* calls
     * answer the new values from then on. A mod's own setting_set_* calls are
     * not told. Returns OPENRAC_HOOK_OK, or OPENRAC_HOOK_TOO_LATE for no fn or
     * after openrac_mod_load. Since 1.15. */
    int (*on_settings)(openrac_mod* mod, openrac_frame_fn fn, void* user);

    /* A mod's data kept with the game's saves (since 1.16): what a mod has to remember of a game
     * (a weapon's experience, a new weapon owned, a counter) goes with the save it belongs to, so
     * loading an older save brings back what the mod had then, and a new game starts with none.
     *
     * save_data_set: the mod's data for the game in progress, `size` bytes (at most
     * OPENRAC_SAVE_DATA_MAX; 0 forgets it). The port keeps a copy and writes it beside each save
     * the game writes from then on (`<save>.moddata`, with the other mods' data; the save file
     * itself is never changed). Call it whenever the data changes: the port never asks. Returns
     * OPENRAC_HOOK_OK, or OPENRAC_HOOK_UNKNOWN for a size past the most or no bytes. */
    int (*save_data_set)(openrac_mod* mod, const void* bytes, uint32_t size);
    /* save_data_get: the mod's data for the game in progress (what the save it came from held, or
     * what the mod set since): written to `out` when `size` is large enough. Returns its size in
     * bytes (call with a null `out` to ask), 0 for none. */
    uint32_t (*save_data_get)(openrac_mod* mod, void* out, uint32_t size);
    /* on_save_data: calls `fn(user)` after the tick in which the game in progress changed: a save
     * loaded (its data now save_data_get's, none when it was saved without the mod) or a new game
     * started (none). Returns OPENRAC_HOOK_OK, or OPENRAC_HOOK_TOO_LATE for no fn or after
     * openrac_mod_load. */
    int (*on_save_data)(openrac_mod* mod, openrac_frame_fn fn, void* user);

    /* The game's own segment query, as its shots ask it each tick (since 1.17):
     * the nearest of what `flags` says (OPENRAC_LINE_LEVEL, OPENRAC_LINE_MOBYS)
     * on the straight line from `from` to `to` (the game's units), the moby in
     * slot `ignore` passed over (-1 for none: the mod's own shot needs none,
     * the hero's slot for one he fires). Fills `out` (its size set by the mod):
     * a hit's point, normal, surface and moby. The game sees nothing of it (no
     * hit posted: a mod that wants damage posts it with moby_hit), so it may be
     * asked at any time in a level, as often as a mod's shots move. Returns
     * OPENRAC_HOOK_OK (out->hit says whether something is on the line), or
     * OPENRAC_HOOK_UNKNOWN outside a level, for no flags or a port without it.
     */
    int (*collision_line)(const float from[3], const float to[3],
                          uint32_t flags, int32_t ignore,
                          openrac_line_hit* out);

    /* Fixes a prop of the mod's (prop_create) to joint `joint` of the moby in
     * slot `slot` (since 1.18): its skeleton's joint, or with
     * OPENRAC_ATTACH_HELD in `flags` one of the hero's attach points as
     * hero_held names them (openrac_held_piece.joint: where the game puts the
     * piece in his hand, his helmet, his pack), for a moby of the hero's class.
     * From the next frame the renderer draws it at that joint's frame as the
     * moby is drawn, times `offset` (a 4 by 4 matrix, column-major, in the
     * joint's frame: the prop's own place, turn and scale on the joint, in the
     * game's units, the moby's own scale left out; null for none), every
     * frame, so it never lags behind the moby's animation. With no offset at an
     * attach point, the prop's origin is where the game puts its own piece (a
     * weapon model's grip, in the hero's hand). It is not drawn while the moby
     * is not (hidden, culled, gone), nor for a joint the moby's class does not
     * have. Its tint and blend stay as prop_pose last gave them. prop_pose
     * takes it off the joint again. Returns OPENRAC_HOOK_OK, or
     * OPENRAC_HOOK_UNKNOWN for a prop that is not the mod's, no moby in the
     * slot, a joint below 0, an attach point the game does not have or an
     * offset that is not numbers. */
    int (*prop_attach)(openrac_mod* mod, int id, int32_t slot, int32_t joint,
                       uint32_t flags, const float offset[16]);

    /* Where a prop of the mod's was drawn last (since 1.18): into `out` the 4
     * by 4 matrix, column-major, that took its mesh's coordinates to the
     * world's in the last frame drawn. For a prop fixed to a joint
     * (prop_attach) that is the joint's frame then times its offset: the way
     * a weapon in the hero's hand points, and where its muzzle is (a point of
     * its mesh carried by the matrix), through a somersault as through a
     * walk. For a posed one, its pose. Returns OPENRAC_HOOK_OK, or
     * OPENRAC_HOOK_UNKNOWN for a prop that is not the mod's, not posed, or not
     * drawn on its joint since it was fixed there. */
    int (*prop_frame)(openrac_mod* mod, int id, float out[16]);

    /* Makes the mod's developer menu item `action` a switch (since 1.19), on
     * when `on` is nonzero. The menu draws it on or off and turns it over as
     * soon as the player presses it, while the menu pauses the game too, and
     * queues `action` as for a press: the mod reads the state it was left in
     * with developer_menu_value at its tick boundary (two presses before then
     * queue it twice and leave it as it was). Called again, it sets the state,
     * for one the mod changed itself. From openrac_mod_load, after
     * developer_menu, or the mod's tick-boundary callback. Returns
     * OPENRAC_HOOK_OK, OPENRAC_HOOK_UNKNOWN for an action the mod has not
     * registered, or OPENRAC_HOOK_TOO_LATE at another time. */
    int (*developer_menu_switch)(openrac_mod* mod, uint32_t action, int on);

    /* Makes the mod's developer menu item `action` a choice (since 1.19)
     * among `count` values (`values`, their labels, copied), `index` the one
     * shown. The menu shows the value between two arrows and moves it back or
     * on as soon as the player presses one, queuing `action` as for a press;
     * developer_menu_value says which it is at the mod's tick boundary. Called
     * again, it sets the values and the index. The same times and returns as
     * developer_menu_switch, and OPENRAC_HOOK_UNKNOWN for no values, a null
     * one, or an index outside them. */
    int (*developer_menu_choice)(openrac_mod* mod, uint32_t action,
                                 const char* const* values, uint32_t count,
                                 uint32_t index);

    /* The state of the mod's developer menu item `action` (since 1.19): a
     * switch's 0 or 1, a choice's index, or -1 for a plain item or an action
     * the mod has not registered. At any time. */
    int (*developer_menu_value)(openrac_mod* mod, uint32_t action);

    /* The entry of the hook point `name` (its id, name or an alias, as hook
     * takes them), checked against `signature` as hook checks it (since 1.21):
     * the function the game calls there, which runs the mods' replacements
     * (the mod loaded last first) and then the game's own function. Calling it
     * is calling the hook point as the game does, by a name that is the same on
     * every disc (function() needs the disc's own). A mod that took the hook
     * point runs its own replacement too. Null for a hook point this OpenRAC
     * lacks, another signature, or no function of it in this program. At any
     * time. */
    void* (*hook_entry)(const char* name, const char* signature);

    /* Replaces this mod's render-only moby appearances for this level load. count 0 clears them.
     * The renderer imports requested classes from this disc's extracted levels, including classes
     * not resident in the current level. Missing assets leave the original visible. Replacement
     * meshes draw in bind pose, including menu/render-to-texture cameras. Requests expire on
     * level changes or mod unload. Returns OPENRAC_HOOK_OK, or UNKNOWN for invalid input. Since 1.22. */
    int (*moby_visuals)(openrac_mod* mod, const openrac_moby_visual* visuals, int count);
    /* A persistent, deduplicated game-memory copy of UTF-8 text, for a text hook's return value.
     * At most 1,023 bytes per string and 64 KiB of unique text per mod. Returns 0 at the limit.
     * Allocations are included in guest snapshots; callers need not hold native storage. Since 1.22. */
    openrac_gaddr (*guest_text)(openrac_mod* mod, const char* text);
    /* Temporarily overrides native UI sprite RGB (PS2 0..128 per channel). UINT32_MAX disables it.
     * Returns the previous value; restore it before returning from the enclosing draw hook.
     * Alpha is preserved. Since 1.22. */
    uint32_t (*sprite_tint)(openrac_mod* mod, uint32_t rgb);
    /* Local pickup presentation: 1 Gold Bolt, 2 weapon demo (item is its base ID),
     * 3 Infobot capture/video/close (item is the destination planet ID).
     * 4 special-item receiving motion (item is its native moby class: 37, 407,
     * 645, 1002, 1428 or 1433). Background music resumes from its paused position.
     * -1 polls an active sequence. Returns 1 active,
     * 0 unsupported/finished, -1 busy (retry). Does not grant items. Since 1.22. */
    int (*pickup_animation)(openrac_mod* mod, int kind, int item);

    /* Draws the live moby at `moby` with `material` (OPENRAC_MOBY_MATERIAL_*) and `rgb` (0xRRGGBB,
     * 0xFFFFFF: no tint; obsidian's glow colour, 0xFFFFFF its default) until the moby is removed
     * (it leaves the level's list of live mobys, or its slot holds a moby of another class), the
     * level changes, the mod sets OPENRAC_MOBY_MATERIAL_NONE on it or is unloaded. Render-only
     * and per mod: no game memory is written, the moby's class, animation, collision and update
     * are untouched; two mods on one moby, the last set is drawn. Every game's mobys (the port's renderer, all its back ends); a
     * mod marks the moby it means as the game makes it (Going Commando: rac2.bolt.spawn_pickup's
     * result) and clears it where the game removes it (rac2.bolt.collect), so a slot the game
     * reuses at once never shows it. Returns OPENRAC_HOOK_OK, or OPENRAC_HOOK_UNKNOWN for no moby,
     * an unknown material, rgb over 0xFFFFFF, or OPENRAC_MOBY_MATERIALS_MAX reached. At any time.
     * Since 1.23; OPENRAC_MOBY_MATERIAL_OBSIDIAN since 1.24, OPENRAC_MOBY_MATERIAL_ENERGY (with its
     * level, OPENRAC_MOBY_MATERIAL_ENERGY_AT) since 1.25. */
    int (*moby_material)(openrac_mod* mod, openrac_gaddr moby, uint32_t material, uint32_t rgb);

    /* Copies of a level's placed enemies (since 1.25; Going Commando's, a game without them answers
     * OPENRAC_HOOK_UNKNOWN). Ask at the level's load, as its load hook point returns (Going
     * Commando: rac2.level.load): the checks read the level's own data, which the game reuses
     * later, and a copy made then starts as its original does.
     *
     * moby_copy_check: whether moby_copy may copy the moby in `slot`: OPENRAC_COPY_OK, or why not
     * (OPENRAC_COPY_*). OPENRAC_HOOK_UNKNOWN for no moby there, outside a level, or once the level's
     * own data is gone. */
    int (*moby_copy_check)(openrac_mod* mod, int slot);
    /* moby_copy: makes copy `index` (0 for the first, 1 the second...) of the moby in `slot` (one
     * moby_copy_check allows) at a clear spot beside it: on its floor, in the open, 2.5 to 4 units
     * from it (out to 8.5 when a pack takes every nearer spot) and 2 from any other of its class,
     * each index turned to its own spot. The copy is the game's moby, not the mod's: it runs on its
     * own and is never driven. Its death drops its original's bolts and experience and counts
     * toward the kill streak as its original's would, through the game's own path (the bolt hook
     * points see it), while the level's record of the original (killed, and how often) stays as it
     * was. The pool keeps room for what the level spawns. Since 1.26 the copy is in the moby cells
     * and on its squad's group list, so it wakes, is alerted and is counted with its squad (a 1.25
     * port's copies of a squad's enemies never woke), and it dies once. A moby whose pvars hold
     * spawned mobys of its own (its parts: a trooper's torso and arms) gets copies of them, which
     * its copy drives; one whose pvars hold a spawned moby other mobys share is not copied.
     * Returns the copy's slot, or OPENRAC_HOOK_UNKNOWN (not allowed, no clear spot, no room, a
     * shared moby named). */
    int (*moby_copy)(openrac_mod* mod, int slot, int index);

    /* The pool of spawned mobys (since 1.27; Going Commando's, a game without the call answers
     * OPENRAC_HOOK_UNKNOWN). The game makes every spawned moby (a bolt, a shot, an effect, a
     * copy) from a pool of spare slots its level's file sets, and a spawn with none free is lost,
     * a bolt with it. A level has 200 to 400 and Barlow's enemy copies alone take 79.
     *
     * moby_pool_raise: asks for `extra` more spare slots in every level loaded from now on (each
     * takes 0x180 bytes of the level's heap; the largest request of any mod counts, at most
     * OPENRAC_MOBY_POOL_EXTRA_MAX). Ask in the mod's load, before the first level loads; a level
     * already loaded keeps its pool. A level gets fewer when its heap has less room below the data
     * the game keeps above it (Smolg 431, Barlow 549, Boldan 727 on NTSC-U v1.01; moby_pool_status
     * says what it got). Returns the slots granted (the request cut to the most), or
     * OPENRAC_HOOK_UNKNOWN. */
    int (*moby_pool_raise)(openrac_mod* mod, int extra);
    /* moby_pool_status: fills `out` (out->size set by the mod) with the level's pool as it is now.
     * Returns OPENRAC_HOOK_OK, or OPENRAC_HOOK_UNKNOWN outside a level or for a game without a
     * pool. */
    int (*moby_pool_status)(openrac_mod* mod, openrac_moby_pool* out);

    /* Sets how the mod's tab row `action` looks besides its label (openrac_developer_menu_look:
     * a row to read, a locked one, a value at its right, a progress bar, an icon), or with `look`
     * null as a plain row again. Called again, it replaces the look. From openrac_mod_load, after
     * developer_menu, or the mod's tick-boundary callback, as developer_menu_switch. Returns
     * OPENRAC_HOOK_OK, OPENRAC_HOOK_UNKNOWN for an action the mod has not registered, a look whose
     * size is too small or a progress that is not a number, or OPENRAC_HOOK_TOO_LATE at another
     * time. Since 1.28. */
    int (*developer_menu_look)(
        openrac_mod* mod,
        uint32_t action,
        const openrac_developer_menu_look* look
    );

    /* The hero's weapons and their shots (since 1.29; Going Commando's, a game
     * without them answers OPENRAC_HOOK_UNKNOWN). on_weapon_fire: calls
     * `fn(user, shot)` for each shot the hero's weapon fires, after the game's
     * tick that made it and before the mods' tick callbacks, every mod that
     * asked in load order. A weapon whose shot is a moby (the Minirocket Tube,
     * RYNO II, Seeker Gun, Hoverbomb Gun, Bomb Glove, Gravity Bomb, Bouncer,
     * Decoy Glove, Miniturret Glove) is told each shot, with its slot and
     * serial; any other weapon the hero holds is told once a tick it spends
     * rounds (OPENRAC_WEAPON_SHOT_ROUNDS, slot -1, no serial). Only during
     * openrac_mod_load. Returns OPENRAC_HOOK_OK, OPENRAC_HOOK_TOO_LATE, or
     * OPENRAC_HOOK_UNKNOWN. */
    int (*on_weapon_fire)(openrac_mod* mod, openrac_weapon_fire_fn fn,
                          void* user);
    /* weapon_refire: from within the mod's on_weapon_fire callback for the shot
     * `serial`, fires that shot again through the game's own spawn for its
     * class, `yaw` radians turned about the up axis and `pitch` radians up from
     * it, at no ammo: the copy is the game's shot, run, aimed, hitting and
     * exploding as the first does. The copy is told to no mod's on_weapon_fire
     * (no recursion), and on_shot_end tells its end with
     * OPENRAC_WEAPON_SHOT_REFIRED. At most OPENRAC_SHOTS_PER_TICK_MAX a tick
     * with moby_spawn_live, and none while the level's pool keeps fewer than 32
     * spare slots. Returns the copy's slot, or OPENRAC_HOOK_UNKNOWN (outside
     * the callback, another serial, a shot with none, the cap, the pool, the
     * game's spawn made none). */
    int (*weapon_refire)(openrac_mod* mod, uint32_t serial, float yaw,
                         float pitch);
    /* on_shot_end: calls `fn(user, end)` for each shot of the hero's weapons
     * that ended (those on_weapon_fire told, weapon_refire and moby_spawn_live
     * made), after the game's tick it ended in, every mod that asked in load
     * order. Only during openrac_mod_load. */
    int (*on_shot_end)(openrac_mod* mod, openrac_shot_end_fn fn, void* user);
    /* moby_spawn_live: makes a shot of class spawn->oclass with the game's own
     * spawn for the class, so the game runs it (it flies, homes, hits and
     * explodes by its own update): 1498 the Minirocket Tube's homing rocket,
     * 3799 the RYNO II's rocket, 3329 the Seeker Gun's seeker, 1496 the
     * hoverbomb, 121 the Bomb Glove's bomb (a mini bomb), 3300 the gravity
     * bomb, 3684 the Bouncer's bomblet, 203 a decoy, 4966 a miniturret.
     * on_shot_end tells its end (OPENRAC_WEAPON_SHOT_LIVE). Counts toward
     * OPENRAC_SHOTS_PER_TICK_MAX. Returns its slot, or OPENRAC_HOOK_UNKNOWN
     * (another class, outside a level, the cap, the pool, the spawn made none).
     * From the mod's tick callbacks, on_weapon_fire or on_shot_end. */
    int (*moby_spawn_live)(openrac_mod* mod, const openrac_spawn_live* spawn);
    /* weapon_look: draws every shot of weapon `item` from now on (the ones
     * fired, refired and spawned live), what its update makes (its blast,
     * debris and sparks, detached ones too) and the gun's own muzzle effects as
     * moby_material draws one moby: `material` (OPENRAC_MOBY_MATERIAL_*;
     * energy, with its level, recolours the effects, and so does paint with
     * OPENRAC_MOBY_MATERIAL_PAINT_EFFECTS; paint since 1.39) in `rgb`, until
     * the mod sets OPENRAC_MOBY_MATERIAL_NONE for the item or is unloaded.
     * Render-only.
     * Returns OPENRAC_HOOK_OK, or OPENRAC_HOOK_UNKNOWN (an item outside 0 to
     * 63, a material or rgb moby_material refuses). */
    int (*weapon_look)(openrac_mod* mod, int32_t item, uint32_t material,
                       uint32_t rgb);
    /* moby_status: puts the moby in `slot` under `status`
     * (OPENRAC_MOBY_STATUS_*) for `ticks` game ticks (NONE ends it at once); a
     * later call replaces it. Writes no game memory: the moby loop leaves its
     * update and animation out. Not for the hero. Returns OPENRAC_HOOK_OK, or
     * OPENRAC_HOOK_UNKNOWN (no moby there, the hero, an unknown status,
     * OPENRAC_MOBY_STATUS_MAX). */
    int (*moby_status)(openrac_mod* mod, int32_t slot, uint32_t status,
                       int32_t ticks);
    /* weapon_record: the game address of weapon `item`'s record in the level's
     * weapon table (0xE0 bytes; Going Commando: +0x50 the shots' speed in units
     * a second, +0x54 the shots a second, +0x70 the damage, +0x8E the ammo it
     * holds), or 0 (outside a level, no such weapon). The table is the level
     * program's: a load writes it again, so a mod that changes it does so at
     * each level load (rac2.level.load). */
    openrac_gaddr (*weapon_record)(openrac_mod* mod, int32_t item);

    /* A weapon's targets on screen or not (Going Commando's; a game without it answers
     * OPENRAC_E_UNKNOWN). enabled 1 has weapon item's target picks take every enemy in its range
     * and in sight (no wall of the level in between), drawn last frame or not; 0 gives it back. The
     * game picks targets only among the mobys it drew last frame (their drawn flag), and its drones
     * aim along the camera, so a weapon that hits all around the hero misses what is behind the
     * camera or off screen. Only the target picks of that weapon's own gun, shots, drones or
     * turrets change: their range and caps stay the game's, and the drawn flag is the game's again
     * for everything else. Several mods may ask; it is on while any of them holds it, and goes with
     * the mod's unload. Going Commando: the Zodiac (item 43: its pulse), the Plasma Coil (28: the
     * arcs of the Plasma Coil's and the Plasma Storm's shots to the enemies around them), the
     * Synthenoid (31: its drones and the Kilonoids, their nearest enemy all around instead of in
     * the camera's cone), the Seeker Gun (24: its seekers homing), the Miniturret Glove (41: its
     * turrets and the Megaturrets), the Shield Charger (45: the shield's damage and the Tesla
     * Barrier's arcs) and the Tesla Claw (18: it keeps a held target). Returns OPENRAC_OK, or
     * OPENRAC_E_UNKNOWN (a weapon or game the port does not know: the first 1.30 ports knew only
     * 43 and 28, so a mod reads the answer for each item). Since 1.30. */
    int (*weapon_ignore_culling)(openrac_mod* mod, int32_t item, int32_t enabled);

    /* Calls `fn(user, overlay)` once a frame to draw over the game, as on_overlay, in the phases
     * of `phases` (OPENRAC_OVERLAY_PLAYING, _MENU, _SCENE; openrac_overlay.phase says which one a
     * frame is). It replaces the mod's on_overlay: one a mod. Only during openrac_mod_load.
     * Returns OPENRAC_HOOK_OK, OPENRAC_HOOK_TOO_LATE, or OPENRAC_HOOK_UNKNOWN (no fn, no phase, a
     * bit the port has not). Since 1.31. Since 1.41 OPENRAC_OVERLAY_UNDER_HUD may be added to the
     * phases: the callback is called a second time each frame, under the game's 2D. Since 1.43
     * OPENRAC_OVERLAY_TITLE is a phase too. */
    int (*on_overlay_phases)(openrac_mod* mod, openrac_overlay_fn fn, void* user, uint32_t phases);

    /* The label of the pad's button `button` (one OPENRAC_PAD_* bit) for the player's device now,
     * into `out` (`size` bytes, ended with a 0, cut to fit): on a PlayStation pad the game's token
     * for it where its font has an icon (OPENRAC_UI_CROSS ... OPENRAC_UI_RIGHT_STICK: L3 and R3
     * are the sticks') else its name ("START", "UP"); on a lettered pad its letter ("A", "LB",
     * "RT"); on the keyboard and mouse the key the player bound to it where the game is now ("F",
     * "SPACE", "LMB"), for the eight buttons with icons and the sticks ("WASD", "MOUSE"). Returns
     * which: OPENRAC_BUTTONS_PLAYSTATION, _LETTERS or _KEYS, or OPENRAC_HOOK_UNKNOWN (not one
     * button, no `out`, or a button with no key on the keyboard). Any time, from any thread.
     * Since 1.31. */
    int (*button_label)(openrac_mod* mod, uint32_t button, char* out, uint32_t size);
    /* Skins the mod's prop `id` with joint matrices of the mod's own: the prop's mesh (a .glb with
     * a skin, whose vertices are stored in their bind pose with their joints and weights) is drawn
     * deformed, as the game draws a creature, by a pose the mod computes each tick. A call replaces
     * the prop's last skin and holds until the next call (a mod that moves a joint calls it that
     * tick); without one, or after a call with `joint_count` 0 (and `joint_matrices` null or not),
     * the prop is drawn in its bind pose as before.
     *
     * `joint_matrices` holds `joint_count` matrices of 16 floats each, column-major (the same
     * layout as openrac_prop_pose.matrix: the images of the x, y and z axes, then the place, in
     * [12..14]), joint number j's at [16 j]. The convention is ONE: joint j's matrix takes a
     * vertex of the mesh as stored (its bind pose, the mesh's own coordinates) to where that joint
     * puts it, still in the mesh's own coordinates; a vertex with joints a, b, c, d and weights
     * wa, wb, wc, wd is drawn at M(a) wa v + M(b) wb v + M(c) wc v + M(d) wd v (v as (x, y, z, 1)),
     * its normal turned by the same sum's upper 3 by 3. So the identity for every joint is the
     * bind pose, and a joint's matrix is (the joint's pose) times (the inverse of its bind pose),
     * as glTF's jointMatrix with the mesh node's own transform left out. The prop's pose
     * (prop_pose's matrix) is applied after, taking the skinned mesh to the world as it does an
     * unskinned one.
     *
     * A joint is numbered by its node's name: `joint_` and digits only (`joint_12` is 12). Any
     * other name (`joint_`, `joint_a`, `bone_3`) takes the joint's place in the skin's `joints`
     * array. A number past 255 is 255: the port logs it and that joint shares slot 255 with it (a
     * clamp, not a refusal, as every model loads the same way). A joint the mesh uses beyond
     * `joint_count` stays in its bind pose (identity); matrices past the highest joint the mesh
     * uses are ignored. A mesh with no skin is not changed by it.
     * The prop's shadow still follows the bind pose's box.
     *
     * Every matrix must be finite, and `joint_count` at most OPENRAC_PROP_JOINTS_MAX: nothing is
     * changed otherwise. The port copies the matrices: the mod keeps its own. The frames between two
     * ticks may blend one tick's skin with the last's, as they do a prop's pose. The skin goes
     * with the prop (its level, prop_remove, the mod's unload). Returns OPENRAC_HOOK_OK, or
     * OPENRAC_HOOK_UNKNOWN for a prop that is not the mod's or went with its level, a count past
     * OPENRAC_PROP_JOINTS_MAX, no matrices for a count above 0, or a value that is not a number.
     * Since 1.33. */
    int (*prop_set_skin)(
        openrac_mod* mod, int id, const float* joint_matrices, uint32_t joint_count
    );

    /* A model: a mesh of the mod's (`mesh_path`, a .glb inside the mod's folder, read as
     * prop_create reads one) that moby_model_slot, moby_model_class and moby_model_at can draw a
     * moby with. The mesh is read and added to the level that is up when the next frame is
     * captured, as a prop's is (no new read of the level: the cost is that of the mesh). A path
     * the mod already made a model of in this level load answers that model. At most
     * OPENRAC_MODELS_MAX for all mods; a model goes with its level (moby_model_slot then answers
     * OPENRAC_HOOK_UNKNOWN for it, and the mod makes another) and with the mod's unload. A mesh
     * the port cannot read is not drawn: the moby keeps its own model, and the log says so once.
     * Returns the model's handle (0 or more), or OPENRAC_HOOK_UNKNOWN outside a level, for a path
     * outside the mod's folder, one that is not a .glb or a file that is not there, or past
     * OPENRAC_MODELS_MAX. Since 1.33. */
    int (*model_create)(openrac_mod* mod, const char* mesh_path);
    /* Draws the moby in array slot `slot` (openrac_moby.slot) with the model `m->model` instead of
     * its class's, from the next captured frame, until `m->model` is -1, the moby goes or its level
     * does. Only the drawing changes: the game's update, collision, hits, shadow, light, fade,
     * animation, placing and scale stay. The matrix takes the mesh into the moby's model space (see
     * openrac_moby_model); the mesh is drawn rigid, as stored. The moby's culling sphere is not used
     * (the mesh's bounds are). The override is bound to the moby in the slot now (its address and class) and is
     * dropped when the slot is freed or taken by a moby of another class. A slot freed and made
     * again for a moby of the same class between two ticks is not told apart: clear the override
     * (model -1) when the moby is gone. One mod per moby: another mod's override answers
     * OPENRAC_HOOK_TAKEN. A moby outside the array has no slot. Clearing a slot with no override
     * answers OPENRAC_HOOK_OK. Returns OPENRAC_HOOK_OK, or OPENRAC_HOOK_UNKNOWN for no level, a
     * slot with no moby, a null `m` or a short `size`, unknown `flags`, a matrix with a value that
     * is not a number, or a model that is not the mod's or went with its level (nothing changes).
     * Since 1.33. */
    int (*moby_model_slot)(openrac_mod* mod, int slot, const openrac_moby_model* m);

    /* Draws every moby of class `oclass` (openrac_moby.oclass) in `scope` (OPENRAC_MODEL_WORLD,
     * OPENRAC_MODEL_MENU or both) with `m->model` instead of the class's model: the same struct,
     * matrix, flags and rules as moby_model_slot, from the next captured frame. It also reaches the
     * menus' own pictures of an item, which are not in the moby array, and the class's mobys the
     * level makes later (docs/port/MODS.md has the Ratchet & Clank cases). ALL mobys of the class
     * in the scope change, for every player running the mod; use moby_model_slot for one. A slot's
     * override wins over the class's, and the class's override in the moby's scope over the game's
     * model. `m->model` -1 takes the override off in `scope`. One mod per class and scope: another
     * mod's override in an overlapping scope answers OPENRAC_HOOK_TAKEN, and nothing changes. The
     * override goes with its level and the mod's unload. Returns OPENRAC_HOOK_OK, or
     * OPENRAC_HOOK_UNKNOWN for a `scope` of 0 or with other bits, a class below 0, a null `m` or a
     * short `size`, unknown `flags`, a matrix with a value that is not a number, or a model that is
     * not the mod's or went with its level (nothing changes). Since 1.33. */
    int (*moby_model_class)(
        openrac_mod* mod, int oclass, uint32_t scope, const openrac_moby_model* m
    );

    /* Draws the moby at `address` (the game's address of a moby the game has, whether or not the level's
     * list holds it) with `model` instead of its class's model: the same mesh, matrix, flags and rules as
     * moby_model_slot, from the next captured frame. Only that moby is drawn so. The override goes when the
     * class the game reads at the address changes, with its level and the mod's unload; a moby freed and
     * made again of the same class keeps it, so the mod clears it when its moby is gone. Another mod's
     * override of the same address answers OPENRAC_HOOK_TAKEN and changes nothing. `m->model` -1 takes the
     * override off (or with OPENRAC_MODEL_HIDE_NATIVE hides the native model). Returns OPENRAC_HOOK_OK,
     * _TAKEN, or OPENRAC_HOOK_UNKNOWN for a null `m`, a short `size`, flags not known, a matrix with a
     * value that is not a number, a model that is not the mod's or went with its level, an address that is
     * 0 or not a moby of the game, or a port without it (nothing changes). Since 1.33. */
    int (*moby_model_at)(openrac_mod* mod, uint32_t address, const openrac_moby_model* m);

    /* Starts the game's own camera shake on the level's camera: channel 0 or 1. Channel 0 moves
     * the eye along the camera's up row, channel 1 along its forward row. `amplitude` is 0 to 1,
     * `frames` a countdown of 0 to OPENRAC_CAMERA_SHAKE_FRAMES_MAX game ticks; the game decays
     * the shake itself. A new call replaces the channel's shake; frames 0 stops it. The countdown
     * runs only in play (the game's cinematic_mode 0), so a shake started in a cutscene or movie
     * waits until play resumes. The shake ends with the level. Returns OPENRAC_HOOK_OK, or
     * OPENRAC_HOOK_UNKNOWN outside a level, for a channel other than 0 or 1, an amplitude that is
     * not a number or not between 0 and 1, a count out of range, or a port without it. Since 1.33. */
    int (*camera_shake)(openrac_mod* mod, int channel, float amplitude, int frames);

    /* Starts one of the game's own particle effects with the options of openrac_particle_spawn:
     * position, velocity, size, life, colours, texture, blend, spin rate and secondary spawns as
     * the game's routine takes them. The effect is the game's from then on: its update moves,
     * fades and ends it and its renderer draws it, so it ends with its life or with its level, and
     * it stays after the mod unloads until then. Only in a level being played (not in a menu or a
     * scene), from a play hook. The game's particle pool is shared with its own effects. Returns
     * OPENRAC_HOOK_OK, OPENRAC_HOOK_FULL when the pool has no room (nothing is made), or
     * OPENRAC_HOOK_UNKNOWN for no level being played, a null or short `spawn`, an unknown kind or
     * flag, non-finite position/velocity, a size or life out of range, a texture or blend outside
     * -1 to OPENRAC_PARTICLE_BYTE_MAX (-1 uses the game's own), a spin rate outside
     * -OPENRAC_PARTICLE_ROT_MAX to OPENRAC_PARTICLE_ROT_MAX, or a port without the effect.
     * Since 1.33. */
    int (*particle_spawn_ex)(openrac_mod* mod, const openrac_particle_spawn* spawn);

    /* Registers a particle texture of the game's own format (openrac_particle_texture) for the game's
     * particle renderer: the id a particle record's texture byte takes to draw it (openrac_particle_spawn
     * .texture, or a record the mod writes itself). The same content gets the same id; 128 ids in all
     * (OPENRAC_PARTICLE_TEXTURE_FIRST to +COUNT-1), kept for the life of the game. Returns the id, or
     * OPENRAC_HOOK_FULL when all are taken, or OPENRAC_HOOK_UNKNOWN for a null texture, a size too small,
     * or no level being played. Since 1.33. */
    int (*particle_texture_register)(openrac_mod* mod, const openrac_particle_texture* texture);

    /* The player's data folder of the installed game `game` (its id as games/<game>/game.json: "rac1",
     * "rac2", ...), in UTF-8 into `out` (`size` bytes, zero-ended): the same layout as the running game's
     * own data folder, so iso_data/<game>/... and port/<version>/level_NN/... resolve in it alike. Returns
     * its length in bytes (not counting the zero), 0 when that game is not installed or extracted, or
     * OPENRAC_HOOK_UNKNOWN when the port cannot say (a data folder it did not get from its install, or
     * `size` too small: nothing is written then). OPENRAC_HOOK_REFUSED when the mod's manifest does not
     * declare `game` in "reads_games" (the running game is always allowed). `game` is letters, digits and
     * dashes only; anything else is 0. Read only: the folder is the game's, and the mod writes its own files
     * in openrac_api.data_dir. Since 1.33. */
    int (*game_data_dir)(openrac_mod* mod, const char* game, char* out, uint32_t size);

    /* Use frustum culling without the level's baked camera visibility for this mod's
     * gameplay view until cleared or the level unloads. The camera pose is untouched.
     * Desktop and Android share this renderer setting. Since 1.33. */
    int (*camera_visibility_bypass)(openrac_mod* mod, int enabled);

    /* RAC1 only. Reserve a set of unused native item IDs during mod load. The mod verifies
     * that its IDs are unused by the game on the supported discs. Conflicts with another
     * mod's reservation refuse the entire request. Reservations last until unload.
     * Returns OPENRAC_HOOK_OK, OPENRAC_HOOK_REFUSED (conflict) or OPENRAC_HOOK_UNKNOWN
     * (unsupported game, invalid IDs or wrong phase). Since 1.33. */
    int (*rac1_reserve_item_ids)(openrac_mod* mod, const uint32_t* ids, uint32_t count);
    /* Move a native RAC1 ammo panel the mod queued. Pass its queue handle and offsets in HUD
     * reference units. Moves the whole panel without changing its width or guest record.
     * Set both offsets to zero before removing the panel. A replacement has a new handle.
     * Cleared on level or mod unload. Call on the game thread. Since 1.33. */
    int (*rac1_ammo_panel_offset)(openrac_mod* mod, int32_t handle, int32_t x, int32_t y);

    /* Registers a playable native-backed weapon and enrols it in the two
     * weapon menus. Call at mod load. Reserves item_id for the registering
     * mod. The definition is copied. RAC1 only (PAL and NTSC-U). Since 1.33. */
    int (*rac1_weapon_register)(openrac_mod* mod, const openrac_rac1_weapon* weapon);
    /* Give a registered weapon and its initial ammunition during play.
     * Granting an already owned weapon preserves its current ammo. Since 1.33. */
    int (*rac1_weapon_grant)(openrac_mod* mod, uint32_t item_id);

    /* Draws every moby of class `oclass` (openrac_moby.oclass) in `scope` (OPENRAC_MODEL_WORLD,
     * OPENRAC_MODEL_MENU or both, as moby_model_class's) with `material` and `rgb`, as
     * moby_material draws one moby: the mobys of the class the level has and makes later, and the
     * menus' own pictures, which are not in the level's list (Going Commando: the armour vendor's
     * Ratchet, class 0 in the armour it shows). A moby's own moby_material wins over its class's.
     * OPENRAC_MOBY_MATERIAL_NONE takes the mod's material off the class in `scope`. Two mods on one
     * class and scope: the last set is drawn. Only the class's own drawing changes: energy's
     * effects (its particles and quads) are moby_material's alone. The material goes with its
     * level and the mod's unload. Returns OPENRAC_HOOK_OK, or OPENRAC_HOOK_UNKNOWN for a class
     * below 0, a `scope` of 0 or with other bits, a material or rgb moby_material refuses, or a
     * port without it (nothing changes). At any time. Since 1.34. */
    int (*moby_material_class)(
        openrac_mod* mod, int oclass, uint32_t scope, uint32_t material, uint32_t rgb
    );
    /* Added in 1.35 for editor packs and cutscenes: check api->size before calling. */

    /* The folder of the level pack the game reads (the editor's pack, or the destination being
     * played), written to `out` (`size` bytes, zero-terminated). Its level_NN/ folders hold what
     * OpenRAC Editor packed, such as cutscenes. Returns the length, or 0 if there is no pack or it
     * does not fit. sound_load and prop_create read its files as "pack:level_NN/...". Since 1.35. */
    int (*pack_folder)(char* out, uint32_t size);

    /* The game's text language as a code in `out` (at least 3 bytes): "en", "fr", "de", "es",
     * "it", or "ja" on a Japanese disc. Returns the length, or 0 if `out` is too small. Since 1.35. */
    int (*game_language)(char* out, uint32_t size);

    /* Vertical field of view in degrees (1 to 150) while the mod holds the camera (camera_set).
     * Picture only: the game's logic keeps its own. 0, or releasing the camera, restores the
     * game's. Returns OPENRAC_HOOK_OK, or OPENRAC_HOOK_UNKNOWN if the mod does not hold the camera
     * or the value is out of range. Since 1.35. */
    int (*camera_fov)(openrac_mod* mod, float degrees);

    /* Hides the game's HUD (1) or shows it again (0); mods' hud_text lines stay. Reset when the
     * level or the mod ends. Returns OPENRAC_HOOK_OK, or OPENRAC_HOOK_UNKNOWN on a port without
     * it. Since 1.35. */
    int (*hud_hide)(openrac_mod* mod, int hidden);

    /* Sets the game's music volume to `gain` (0 silent, 1 normal), eased over 0.1 s to avoid
     * clicks. The lowest gain of all mods wins. Reset when the level or the mod ends. Returns
     * OPENRAC_HOOK_OK, or OPENRAC_HOOK_UNKNOWN for a bad value or a port without it. Since 1.35. */
    int (*music_volume)(openrac_mod* mod, float gain);

    /* hero_set_joints for any moby, by slot (moby_list): the `count` offsets replace the mod's
     * previous ones for that moby. A moby that reads its own joints (an item it holds) sees them
     * too. Reset with the level. Returns OPENRAC_HOOK_OK, or OPENRAC_HOOK_UNKNOWN outside a level,
     * for an empty slot, or past OPENRAC_JOINT_OFFSETS_MAX. Since 1.35. */
    int (*moby_set_joints)(openrac_mod* mod, int slot, const openrac_joint_offset* joints, int count);

    /* World position of joint `joint` of the moby in `slot`, as last drawn (with mods' offsets).
     * Returns OPENRAC_HOOK_OK, or OPENRAC_HOOK_UNKNOWN for no moby, no such joint or a port
     * without it. Since 1.35. */
    int (*moby_joint_position)(int slot, int joint, float out[3]);

    /* hero_sound_play for any moby: plays entry `sound` of its class's sound table from the
     * moby. Returns the voice (0 or more), or -1. A loop stops with moby_sound_stop, or when the
     * level or the mod ends. Since 1.35. */
    int (*moby_sound_play)(openrac_mod* mod, int slot, int sound, int loop);
    /* Stops a voice moby_sound_play gave, if it still plays on that moby. Since 1.35. */
    void (*moby_sound_stop)(openrac_mod* mod, int voice);

    /* Sets the picture's fog and background, blended over the game's by `air->weight` (null
     * restores the game's). Picture only: the game's own fog values stay. The last mod to set it
     * wins; reset when the level or the mod ends. Returns OPENRAC_HOOK_OK, or OPENRAC_HOOK_UNKNOWN
     * outside a level or for a bad value. Since 1.35. */
    int (*scene_air)(openrac_mod* mod, const openrac_air* air);

    /* Slow motion: each game tick lasts `stretch` times longer (1 to 8; 1 is normal). The game
     * runs the same ticks, and the picture moves smoothly between them. The slowest mod wins;
     * reset when the level or the mod ends. Returns OPENRAC_HOOK_OK, or OPENRAC_HOOK_UNKNOWN for a
     * bad value. Since 1.35. */
    int (*time_stretch)(openrac_mod* mod, float stretch);

    /* Hides tie `tie` (its index in the level, as the editor lists it) from the picture (1) or
     * shows it again (0). Its collision stays. Reset when the level or the mod ends. Returns
     * OPENRAC_HOOK_OK, or OPENRAC_HOOK_UNKNOWN outside a level or for a number below 0 or past
     * 65535 (a number the level has no tie for hides nothing). Since 1.35. */
    int (*tie_hide)(openrac_mod* mod, int tie, int hidden);

    /* Poses a skinned prop at `seconds` into animation `animation` (its index in the .glb),
     * looped if `loop` is 1, else held at the end; -1 shows the mesh as stored. A .glb without
     * that animation or a skin is shown as stored. Returns OPENRAC_HOOK_OK, or
     * OPENRAC_HOOK_UNKNOWN for a prop that is not the mod's or a bad time. Since 1.35. */
    int (*prop_animate)(openrac_mod* mod, int prop, int animation, float seconds, int loop);

    /* moby_joint_position with axes: `out` gets the joint's x, y and z axes in the world (scaled
     * with the moby), then its position, as last drawn. Returns OPENRAC_HOOK_OK, or
     * OPENRAC_HOOK_UNKNOWN for no moby, no such joint or a port without it. Since 1.35. */
    int (*moby_joint_frame)(int slot, int joint, float out[12]);

    /* Like moby_set_joints, but sets each joint's pose instead of adding a turn. `rotation` is
     * the turn from its parent as the game stores it (glTF's quaternion with x, y, z negated),
     * `translation` its position in the parent (model units); no scale. Lets a scene play its own
     * animation on any moby. Shares moby_set_joints' list and limit. Since 1.35. */
    int (*moby_set_joint_poses)(openrac_mod* mod, int slot, const openrac_joint_offset* joints, int count);

    /* Spawn id of the placed moby in `slot`: its record's uid, which saves use for kills and
     * pickups and which stays the same when the level is edited. -1 for none or a port without
     * it. Since 1.35. */
    int (*moby_uid)(int slot);

    /* Sharper pictures of cells a mod paints in a texture of the 2D layer (the game's font, its
     * icons): replaces this mod's pages with `count` new ones (0 clears them; the port copies the
     * data). When the game's texture of a page's size has every cell of the page in its colours
     * (`rgb`), the renderer draws it from a picture `scale` times as wide and tall: every texel
     * scaled up smoothly, the cells' `sharp` pictures put in (their opacity stays the texels').
     * Only the picture on the GPU changes; the texels, game memory and texture packs (a pack's
     * picture of the texture wins) stay. The built-in key prompts' pages and every mod's are
     * kept apart and all used: the matching pages of the first one's scale give their cells, the
     * built-ins' first, then the mods' in the order they first set pages (the earlier on top
     * where two overlap). Set the pages before painting the texels: a texture is read when its
     * texels change, so pages set later reach it at its next change. At most 64 pages, and 64 MB
     * of pictures, in one call. Kept through level loads; gone with the mod's unload. Returns
     * OPENRAC_HOOK_OK, or OPENRAC_HOOK_UNKNOWN for no mod, a count out of range, a null array, a
     * size below its struct's, a page or cell out of range (openrac_sharp_page,
     * openrac_sharp_cell) or null data (nothing changes then). Any thread. Since 1.36. */
    int (*sharp_cells)(openrac_mod* mod, const openrac_sharp_page* pages, int count);

    /* Drives pad `port`'s motors as the game's own vibration does (libvib): `port` the controller's
     * port, 0 or 1, as on_pad numbers it (the game's pad 1 and pad 2); `small_motor` 0 or 1 (the
     * small motor off or on), `large_motor` 0 to 255 (the large motor's strength). The player's
     * rumble setting and style apply. Each motor plays the stronger of the game's own value and
     * every mod's, so a mod adds to the game's rumble and never takes it away. Like the game's, a
     * command lasts a fifth of a second unless sent again, so a mod sends it every tick while it
     * rumbles; 0, 0 stops the mod's. A mod's motors stop with its unload. Once a mod has made a
     * call the port took (0, 0 too), the menu shows the player's vibration settings, which apply to
     * its motors, in a game without rumble of its own (Ratchet & Clank) as well, until the mod
     * unloads: a mod that will rumble sends 0, 0 at load. Call it on the game's thread only (from
     * openrac_mod_load, on_frame, a hook or another callback of the port's), never from a thread of
     * the mod's: the port's input reads the values without a lock. Returns OPENRAC_HOOK_OK, or
     * OPENRAC_HOOK_UNKNOWN for no mod, a port out of range, values out of range or a port without
     * pads (built without a window). Since 1.37. */
    int (*set_motors)(openrac_mod* mod, int port, int small_motor, int large_motor);

    /* Turns an option of the port's menu on or off, by its name (sdk/docs/menu-options.md, as
     * "frame_rate"). OPENRAC_MENU_OPTION_ON makes it usable even where the port greys it out;
     * OPENRAC_MENU_OPTION_OFF greys it out with the mod's name (a mod that sets the frame rate
     * itself; never the volume, the window or the controls);
     * OPENRAC_MENU_OPTION_DEFAULT gives the port's choice back. The last call for an option wins;
     * a mod's calls go with it when it unloads. Returns OPENRAC_OK, or OPENRAC_E_UNKNOWN for no
     * name or another state. Since 1.37. */
    int (*menu_option_set)(openrac_mod* mod, const char* option, int state);
    /* Register synchronous gameplay decisions during load. Since 1.40. */
    int (*on_play_query)(openrac_mod* mod, uint32_t kinds, openrac_play_query_fn fn, void* user);

    /* Keeps a copy of a picture of the mod's (openrac_overlay_image: RGBA, 1 to 4096 pixels a side)
     * for its overlay callbacks to draw with openrac_overlay.image and image_quad. Returns its id,
     * 1 or more (never given again in this run), or OPENRAC_HOOK_UNKNOWN for a null picture, a size
     * below its struct's, a side out of range or no pixels, or OPENRAC_HOOK_FULL when the mod keeps
     * 256 pictures or 128 MB of them already. Kept through level loads; gone with
     * overlay_image_destroy or the mod's unload. Any thread. Since 1.41. */
    int (*overlay_image_create)(openrac_mod* mod, const openrac_overlay_image* image);

    /* Lets go of the mod's picture image (overlay_image_create): it draws nothing from then on.
     * Returns OPENRAC_HOOK_OK, or OPENRAC_HOOK_UNKNOWN for an id that is not one of the mod's. Any
     * thread. Since 1.41. */
    int (*overlay_image_destroy)(openrac_mod* mod, int image);

    /* Calls fn(user) once, after the last mod's openrac_mod_load has returned and before the
     * game's first tick, in load order. During a load only the mods loaded before it are there
     * (mod_count, mod_entry, service_find); here every mod that loaded is, so this is the place to
     * look for another mod and ask for its services. Nothing is taken here: hooks, callbacks and
     * services are refused with OPENRAC_E_TOO_LATE, so a mod takes in its load what it may use and
     * decides here whether to use it. Only during openrac_mod_load. Returns OPENRAC_OK, or
     * OPENRAC_E_TOO_LATE after load or for no fn. Since 1.42. */
    int (*on_mods_loaded)(openrac_mod* mod, openrac_frame_fn fn, void* user);

    /* Offers other mods a service (openrac_service): `table`, `size` bytes, under `name`. The mod
     * keeps the table unchanged where it is until it unloads, at the program's end (static storage).
     * `name` is the mod's own id, a slash and one or more of a-z 0-9 - _ . / ("rumble/effects"), at
     * most OPENRAC_SERVICE_NAME_MAX characters. `version` (1 up) grows when the table grows at its
     * end; a change that breaks its callers takes a new name. Only during openrac_mod_load, and a
     * mod whose load fails takes its services with it. Returns OPENRAC_OK, OPENRAC_E_TAKEN when the
     * mod offers that name already (the first stays), OPENRAC_E_TOO_LATE after load, or
     * OPENRAC_E_UNKNOWN for a name of another form, a null table, or a size or version of 0.
     * Since 1.42. */
    int (*service_provide)(
        openrac_mod* mod,
        const char* name,
        uint32_t version,
        const void* table,
        uint32_t size
    );

    /* Finds the service `name` of `min_version` or above into `out`, whose `size` the caller sets.
     * During a load only the services of the mods loaded before it are there: ask in on_mods_loaded
     * or later, and keep the answer, which stays valid until the program ends. Returns OPENRAC_OK,
     * OPENRAC_E_SIGNATURE for a service older than min_version (`out` gets its version and provider,
     * its table null), or OPENRAC_E_UNKNOWN for no such service, no name or a bad `out`.
     * Since 1.42. */
    int (*service_find)(
        openrac_mod* mod,
        const char* name,
        uint32_t min_version,
        openrac_service* out
    );

    /* Shows a card at the top of the screen, as the port's own messages (openrac_card: a title, a
     * quieter line, an icon, a time and a bar). `key` is the mod's name for the card: a later call
     * with the same key updates it in place, and a null card or an empty title takes it away. Cards
     * wait while the menu is out; they go with the mod when it unloads. Returns OPENRAC_OK, or OPENRAC_E_UNKNOWN for no key, an icon this port lacks or a card of a
     * size it cannot read. Since 1.43. */
    int (*play_card)(openrac_mod* mod, const char* key, const openrac_card* card);
    /* The game's texts as the mod gives them (openrac_text): replaces the mod's table with `texts`
     * (count 0 clears it; the port copies them). Each text is in the game's own bytes, as the
     * game's text has them, at most 1,023 bytes. Wherever the game shows a text the table has, by
     * its id or by its original line, it shows the mod's, copied into game memory at its first
     * showing (the game's own when the port's string region is nearly full); a text of two mods'
     * tables is the one of the mod that set its table first. Ratchet & Clank only for now: its
     * msg_string, help window and travel scenes' subtitles. Any time. Returns OPENRAC_OK, or
     * OPENRAC_E_UNKNOWN for no mod, another game, a count below 0, a null array with a count, a
     * null or too long text or an unknown kind (nothing changes then). Since 1.43. */
    int (*text_table)(openrac_mod* mod, const openrac_text* texts, int count);

    /* Adds an item named `label` at the bottom of the pause menu's Specials page in a level, under
     * the game's own items, which opens the mod's `page` (ui_page) as ui_pause_item's items do.
     * Going Commando: the mods' items share one row with the Help page's Gadgets icon; one item
     * names the row and opens its page, several are named "Mods" and open a list of them to pick
     * from. The page is drawn as a pause item's (OPENRAC_UI_LIST suits a log). Returns
     * OPENRAC_HOOK_OK, OPENRAC_HOOK_UNKNOWN for no label, a page that is not the mod's, or past
     * OPENRAC_UI_SPECIALS_ITEMS_MAX, or OPENRAC_HOOK_TOO_LATE after openrac_mod_load. A game without such a page shows none.
     * Since 1.43. */
    int (*ui_specials_item)(openrac_mod* mod, const char* label, int page);
    /* Registers a private render-only variant of a native model with caller-defined colours,
     * texture overlay and framing. Copies all input, including image pixels. Returns an id for
     * moby_visuals, stable across level loads until the mod unloads, or OPENRAC_HOOK_UNKNOWN for
     * invalid input or the per-mod limit. Gameplay and native classes stay unchanged. Since 1.43. */
    int (*moby_visual_register)(openrac_mod* mod, const openrac_visual_definition* definition);

    /* A block of `size` bytes of the game's RAM for the mod, kept until the program ends: a level
     * load leaves it alone, so a picture or a table is made once. `name` (1 to 63 bytes) is the
     * mod's own: the same name gives the same block, and two mods may use one name. A new block is
     * zeroed; `align` is a power of two, 4096 at most (16 at least is used). The game loads its own
     * tables again with each level: point them at the block again then. A savestate holds the
     * blocks too, and one from another run may move or empty them: ask for the address each time
     * you use it (a quick lookup), and never write it in a save. All mods share
     * OPENRAC_GUEST_BLOCKS_SIZE bytes. Returns 0, and logs why, for a bad argument, a block made
     * smaller or less aligned than asked, no room left, or a game without it (Deadlocked). Call it
     * on the game's thread. Since 1.43. */
    openrac_gaddr (*guest_block)(openrac_mod* mod, const char* name, uint32_t size, uint32_t align);

    /* What setting `setting` (0 up, in its manifest's order) of loaded mod `index` takes: its type,
     * range, length and default (openrac_mod_setting_info), into `out`, whose `size` the caller
     * sets. Its value now is mod_setting's. Returns OPENRAC_OK, or OPENRAC_E_UNKNOWN past the last
     * or for a size it cannot fill. Since 1.43. */
    int (*mod_setting_info)(
        openrac_mod* mod,
        int index,
        int setting,
        openrac_mod_setting_info* out
    );

    /* Choice `choice` (0 up) of a setting of type OPENRAC_SETTING_CHOICE: the value mod_setting_set
     * takes into `*value` and the name a player reads into `*name` (each may be null). The strings
     * stay valid for the life of the program. Returns OPENRAC_OK, or OPENRAC_E_UNKNOWN past the
     * last or for a setting of another type. Since 1.43. */
    int (*mod_setting_choice)(
        openrac_mod* mod,
        int index,
        int setting,
        int choice,
        const char** value,
        const char** name
    );

    /* Sets setting `key` of loaded mod `index` to `value`, the text mod_setting gives ("true", "3",
     * "0.5", a choice's value, "KeyW"), checked as the launcher checks it: the type, range,
     * choices, length and binds. It is written into the launcher's list, and the player finds it
     * there. A mod that listens (on_settings) has the value from this call on and is told after the
     * tick; any other mod keeps the value it started with until the next start, as when the
     * launcher changes it (openrac_mod_setting_info.flags says which). Any mod may set its own this
     * way too. Only on the game's thread. Returns OPENRAC_OK, OPENRAC_HOOK_REFUSED when the mod
     * locked the setting (mod_settings_lock), or OPENRAC_E_UNKNOWN for no such mod or key, a
     * setting of another game, a value it cannot take, or a value for the next start that cannot be
     * written. Since 1.43. */
    int (*mod_setting_set)(openrac_mod* mod, int index, const char* key, const char* value);

    /* Keeps other mods from setting this mod's setting `key` (mod_setting_set), or any of its
     * settings when `key` is null. They can still be read, and the player, the launcher and the mod
     * itself still change them. Only during openrac_mod_load. Returns OPENRAC_OK,
     * OPENRAC_E_TOO_LATE after load, or OPENRAC_E_UNKNOWN for a key the manifest does not declare.
     * Since 1.43. */
    int (*mod_settings_lock)(openrac_mod* mod, const char* key);

    /* Calls `fn(user, index, setting)` after the tick in which a setting of any loaded mod got
     * another value, whoever changed it: the player, the launcher, the mod itself or another mod.
     * Once for each setting, however often it changed. One a mod. Only during openrac_mod_load.
     * Returns OPENRAC_OK, or OPENRAC_E_TOO_LATE after load or for no fn. Since 1.43. */
    int (*on_mod_settings)(openrac_mod* mod, openrac_mod_setting_fn fn, void* user);

    /* What menu `menu` (OPENRAC_MENU_PAGES or OPENRAC_MENU_SAVE_MARKS) shows now, into `out`, whose
     * `size` the mod sets: its title and how many rows are on the screen. Any mod may read it. Only
     * on the game's thread, best from an overlay callback; the strings stay valid until that
     * callback returns. Returns OPENRAC_OK, or OPENRAC_E_UNKNOWN while that menu is not on the
     * screen. Since 1.43. */
    int (*menu_view)(openrac_mod* mod, int menu, openrac_menu_view* out);

    /* Row `row` (0 up, from the top) of menu `menu` as OpenRAC shows it now (openrac_menu_row): its
     * label, value, kind, whether it is selected or greyed out, and where it is. As menu_view, and
     * OPENRAC_E_UNKNOWN past the last row. Since 1.43. */
    int (*menu_row)(openrac_mod* mod, int menu, int row, openrac_menu_row* out);

    /* This mod draws the rows of `menus` (OPENRAC_MENU_* bits) from now on, and OpenRAC leaves
     * their texts out; 0 gives them all back. OpenRAC keeps the input, the sounds, the values and
     * saving them, and the page's frame, title and hints stay. The mod draws from its overlay
     * callback (on_overlay_phases): OPENRAC_OVERLAY_MENU for the pause menu, OPENRAC_OVERLAY_TITLE
     * for the title's. In a phase its callback was not taken for, OpenRAC draws the rows itself.
     * Each call replaces the mod's last. Only on the game's thread. Returns OPENRAC_OK,
     * OPENRAC_E_TAKEN when another mod has one of them (nothing changes), or OPENRAC_E_UNKNOWN for
     * a bit this port has not or a mod without an overlay callback. Since 1.43. */
    int (*menu_rows_take)(openrac_mod* mod, uint32_t menus);
} openrac_api;

/* ------------------------------------------------------------------------------------------ *
 * The entry points a mod exports
 * ------------------------------------------------------------------------------------------ */

/* Tells the port which interface the mod was built for: sets `info`'s api_major, api_minor, id and
 * version. Called before the mod is loaded. Required; OPENRAC_MOD_DEFINE writes it. Since 1.0. */
typedef void (*openrac_mod_query_fn)(openrac_mod_info* info);

/* Loads the mod: takes its hook points and callbacks from `api`, and keeps `mod` for the calls
 * that are its own. Returns 0 to load, non-zero to refuse (after openrac_api.fail gave the
 * reason). Required. Since 1.0. */
typedef int (*openrac_mod_load_fn)(const openrac_api* api, openrac_mod* mod);

/* Lets go of what the mod holds, when the program ends. Optional. Since 1.0. */
typedef void (*openrac_mod_unload_fn)(void);

/* The names the entry points are exported under, for the port's lookup. Since 1.0. */
#define OPENRAC_MOD_QUERY "openrac_mod_query"
#define OPENRAC_MOD_LOAD "openrac_mod_load"
#define OPENRAC_MOD_UNLOAD "openrac_mod_unload"

/* ------------------------------------------------------------------------------------------ *
 * Helpers for a mod
 * ------------------------------------------------------------------------------------------ */

/* The host pointer to a game address's bytes. `api` is the openrac_api, `a` a game address.
 * Since 1.0. */
#define OPENRAC_G(api, a) ((void*)((api)->memory + (openrac_gaddr)(a)))

/* A typed value at a game address, as an lvalue: OPENRAC_GREF(api, int32_t, a) = 5. The address
 * must be aligned for `T`. Since 1.0. */
#define OPENRAC_GREF(api, T, a) (*(T*)OPENRAC_G(api, a))

/* Writes the usual openrac_mod_query: OPENRAC_MOD_DEFINE("lock-strafe", "1.0.0"). `mod_id` and
 * `mod_version` are string literals, the manifest's. Since 1.0. */
#define OPENRAC_MOD_DEFINE(mod_id, mod_version)                                                    \
    OPENRAC_MOD_EXPORT void openrac_mod_query(openrac_mod_info* info) {                            \
        info->api_major = OPENRAC_MOD_API_MAJOR;                                                   \
        info->api_minor = OPENRAC_MOD_TARGET_MINOR;                                                \
        info->id = (mod_id);                                                                       \
        info->version = (mod_version);                                                             \
    }

#ifdef __cplusplus
}
#endif

#endif /* OPENRAC_MOD_H */
