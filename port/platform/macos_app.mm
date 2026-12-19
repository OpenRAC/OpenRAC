// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// macOS only: the program's name in the menu bar, and menus of its own there; the focus handed
// back to the launcher when a play it started quits (launcher_session.h).

#include <SDL3/SDL.h>

#include "platform/launcher_session.h"
#include "platform/window.h"

#import <Cocoa/Cocoa.h>

// A menu item presses a key: its tag is the SDL keycode, which the port's loops read as they read
// the keyboard's.
@interface OpenRACMenuTarget : NSObject
// Pushes a down and an up of the key `sender`'s tag names, to the window with the keyboard focus.
- (void)press:(id)sender;
@end

@implementation OpenRACMenuTarget

- (void)press:(id)sender {
    SDL_Event event;
    SDL_zero(event);
    event.type = SDL_EVENT_KEY_DOWN;
    event.key.key = static_cast<SDL_Keycode>([sender tag]);
    event.key.down = true;
    event.key.windowID = SDL_GetWindowID(SDL_GetKeyboardFocus());
    SDL_PushEvent(&event);
    event.type = SDL_EVENT_KEY_UP;
    event.key.down = false;
    SDL_PushEvent(&event);
}

@end

namespace openrac::platform {

// A program started as a plain executable (not from its application bundle, cmake/MacApp.cmake:
// the build folder's link, say) has the menu bar name it after its file. The name is read from
// the main bundle's dictionary when the application object is made: putting it there before SDL
// starts gives the menu bar that name. A bundle's own name, its title, is left as it is.
void macos_set_app_name(const char* name) {
    @autoreleasepool {
        // A program started from its bundle already has its bundle's name in the menu bar.
        if ([[NSBundle mainBundle] bundleIdentifier] != nil) {
            return;
        }

        NSDictionary* info = [[NSBundle mainBundle] infoDictionary];

        // The bundle's dictionary can be changed in place only when it is mutable; a copy would not
        // be the one AppKit reads.
        if ([info isKindOfClass:[NSMutableDictionary class]]) {
            NSString* value = [NSString stringWithUTF8String:name];

            [(NSMutableDictionary*)info setObject:value forKey:@"CFBundleName"];
            [(NSMutableDictionary*)info setObject:value forKey:@"CFBundleDisplayName"];
        }

        [[NSProcessInfo processInfo] setProcessName:[NSString stringWithUTF8String:name]];
    }
}

namespace {

// The one target every menu item sends to, made by install_app_menus. Main thread only.
OpenRACMenuTarget* g_target = nil;

// One row of a menu.
struct Item {
    const char* title;  // The item's text; nullptr for a separator.
    SDL_Keycode key;    // The key the item presses.
    const char* shown;  // The key, as text after the title.
};

// Adds a menu `title` of `count` items to the menu bar, before the Window menu.
void add_menu(NSString* title, const Item* items, int count) {
    NSMenu* menu = [[NSMenu alloc] initWithTitle:title];

    [menu setAutoenablesItems:NO];

    // A null title is a separator; any other item presses its key through g_target.
    for (int i = 0; i < count; ++i) {
        // A separator has no key to press.
        if (items[i].title == nullptr) {
            [menu addItem:[NSMenuItem separatorItem]];
            continue;
        }

        NSString* text = [NSString stringWithFormat:@"%s\t%s", items[i].title, items[i].shown];

        NSMenuItem* item = [[NSMenuItem alloc] initWithTitle:text
                                                      action:@selector(press:)
                                               keyEquivalent:@""];
        [item setTarget:g_target];
        [item setTag:static_cast<NSInteger>(items[i].key)];
        [menu addItem:item];
    }

    NSMenuItem* top = [[NSMenuItem alloc] initWithTitle:title action:nil keyEquivalent:@""];

    [top setSubmenu:menu];
    // Before the Window menu, which the system keeps last but one.
    NSMenu* bar = [NSApp mainMenu];
    const NSInteger at = [bar numberOfItems] > 1 ? [bar numberOfItems] - 1 : [bar numberOfItems];

    [bar insertItem:top atIndex:at];
}

}  // namespace

void install_app_menus(bool developer) {
    @autoreleasepool {
        // The menus go in once, and only when SDL has made the menu bar.
        if (g_target != nil || [NSApp mainMenu] == nil) {
            return;
        }

        g_target = [[OpenRACMenuTarget alloc] init];
        const Item view[] = {
            {"Full Screen", SDLK_F11, "F11"},
            {"Frame Counter", SDLK_F2, "F2"},
        };
        add_menu(@"View", view, 2);
        const Item controls[] = {
            {"Controller Bindings", SDLK_F13, "F13"},
        };
        add_menu(@"Controls", controls, 1);
        const Item sound[] = {
            {"Volume Up", SDLK_F10, "F10"},
            {"Volume Down", SDLK_F9, "F9"},
        };
        add_menu(@"Sound", sound, 2);
        // The level select is the launcher's developer tools' (OPENRAC_DEVELOPER): offered with
        // them.
        const Item tools[] = {
            {"Debug Overlay", SDLK_F3, "F3"},
            {nullptr, 0, nullptr},
            {"Pause or Resume", SDLK_F5, "F5"},
            {"Step One Tick", SDLK_F6, "F6"},
            {"Slower", SDLK_F7, "F7"},
            {"Faster", SDLK_F8, "F8"},
            {nullptr, 0, nullptr},
            {"Screenshot", SDLK_F12, "F12"},
            {nullptr, 0, nullptr},
            {"Level Select", SDLK_F1, "F1"},
        };
        add_menu(@"Developer", tools, developer ? 10 : 8);
    }
}

namespace launcher_session {

void yield_activation_to(int pid) {
    @autoreleasepool {
        NSRunningApplication* launcher =
            [NSRunningApplication runningApplicationWithProcessIdentifier:pid];

        // The launcher is gone already: nobody to yield to.
        if (launcher == nil) {
            return;
        }

        // macOS 14 asks the active app to yield before another may activate; before 14 the
        // launcher takes the focus by itself.
        if (@available(macOS 14.0, *)) {
            [NSApp yieldActivationToApplication:launcher];
        }
    }
}

}  // namespace launcher_session

}  // namespace openrac::platform
