//! The window and its title bar (core/src/title_bar.rs decides which bar).
//!
//! The launcher's bar is the page's header with the window buttons in it
//! (src/components/WindowControls.svelte). macOS keeps its own buttons, moved into the header, so
//! they look and move exactly as the system's. Windows and Linux lose the system's frame and the
//! page draws the buttons; this file does what they ask: minimize, maximize, close, drag, the
//! window menu and Windows 11's snap layouts.
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::OnceLock;

use openrac_launcher_core::actions::Platform;
use openrac_launcher_core::title_bar::{self, ButtonLayout, TitleBar, TitleBarView};
use tauri::{State, WebviewWindow};

use crate::AppState;

/// Whether the window has the launcher's bar now.
static CUSTOM: AtomicBool = AtomicBool::new(false);
/// The buttons GNOME's setting asks for, read once on the main thread (Linux).
static LAYOUT: OnceLock<ButtonLayout> = OnceLock::new();

/// Where macOS' own buttons sit in the 56 px header (Header.svelte, `--nav-top`): 20 px from the
/// left as in a window with a toolbar, and centred in it. AppKit takes y as the height of the strip
/// above the buttons' own box, and the dots sit 2 px below that box's middle, so 26 puts them at 28.
#[cfg(target_os = "macos")]
const TRAFFIC_LIGHTS: (f64, f64) = (20.0, 26.0);

/// The desktop Linux names in `XDG_CURRENT_DESKTOP`.
fn desktop() -> String {
    std::env::var("XDG_CURRENT_DESKTOP").unwrap_or_default()
}

/// Opens the main window from tauri.conf.json (where it is not created by itself), with the bar
/// the settings ask for. macOS can only set its bar up here, so a change there needs a restart.
pub fn open_main_window(app: &tauri::App, choice: TitleBar) -> tauri::Result<()> {
    let Some(config) = app.config().app.windows.iter().find(|w| w.label == "main").cloned() else {
        return Ok(());
    };
    let builder = tauri::WebviewWindowBuilder::from_config(app.handle(), &config)?;
    let custom = title_bar::custom(choice, Platform::current(), &desktop());
    CUSTOM.store(custom, Ordering::Relaxed);
    #[cfg(target_os = "macos")]
    let builder = if custom {
        builder
            .title_bar_style(tauri::TitleBarStyle::Overlay)
            .hidden_title(true)
            .traffic_light_position(tauri::LogicalPosition::new(TRAFFIC_LIGHTS.0, TRAFFIC_LIGHTS.1))
    } else {
        builder
    };
    #[cfg(any(windows, target_os = "linux"))]
    let builder = builder.decorations(!custom);
    let window = builder.build()?;
    #[cfg(target_os = "macos")]
    if custom {
        watch_full_screen(&window);
    }
    #[cfg(target_os = "linux")]
    {
        let _ = LAYOUT.set(gnome_layout());
        window.on_menu_event(|window, event| window_menu_pick(window, event.id().as_ref()));
    }
    #[cfg(not(target_os = "linux"))]
    let _ = window;
    Ok(())
}

/// What the page hears about full screen on macOS (titleBar.svelte.ts): `done` is false as the
/// window starts to go in or out, true once it is there.
#[cfg(target_os = "macos")]
#[derive(Clone, serde::Serialize)]
struct FullScreen {
    fullscreen: bool,
    done: bool,
}

/// Tells the page about full screen as soon as macOS starts the move, not when it ends: Tauri only
/// says so with a resize, and only once the move is over, so the logo sat under the buttons for a
/// moment as the window came back.
#[cfg(target_os = "macos")]
fn watch_full_screen(window: &WebviewWindow) {
    use std::ptr::NonNull;

    use block2::RcBlock;
    use objc2::runtime::AnyObject;
    use objc2_app_kit::{
        NSWindowDidEnterFullScreenNotification, NSWindowDidExitFullScreenNotification,
        NSWindowWillEnterFullScreenNotification, NSWindowWillExitFullScreenNotification,
    };
    use objc2_foundation::{NSNotification, NSNotificationCenter};
    use tauri::Emitter;

    let Ok(ns_window) = window.ns_window() else {
        return;
    };
    // SAFETY: the pointer is the window's live NSWindow, which outlives these observers (they
    // are kept for the app's whole life, as the window is).
    let ns_window = unsafe { &*ns_window.cast::<AnyObject>() };
    let center = NSNotificationCenter::defaultCenter();
    // SAFETY: AppKit's constant notification names.
    let names = unsafe {
        [
            (NSWindowWillEnterFullScreenNotification, true, false),
            (NSWindowDidEnterFullScreenNotification, true, true),
            (NSWindowWillExitFullScreenNotification, false, false),
            (NSWindowDidExitFullScreenNotification, false, true),
        ]
    };
    for (name, fullscreen, done) in names {
        let window = window.clone();
        let block = RcBlock::new(move |_: NonNull<NSNotification>| {
            let _ = window.emit("full-screen", FullScreen { fullscreen, done });
        });
        // SAFETY: the object is this NSWindow, no queue means AppKit's own (main) thread, and the
        // block only sends an event.
        let observer =
            unsafe { center.addObserverForName_object_queue_usingBlock(Some(name), Some(ns_window), None, &block) };
        // Kept for good: the window lives as long as the app.
        std::mem::forget(observer);
    }
}

/// GNOME's button layout (GtkSettings `gtk-decoration-layout`, which follows
/// `org.gnome.desktop.wm.preferences button-layout`).
#[cfg(target_os = "linux")]
fn gnome_layout() -> ButtonLayout {
    use gtk::prelude::ObjectExt;
    let layout = gtk::Settings::default()
        .and_then(|s| s.property::<Option<String>>("gtk-decoration-layout"))
        .unwrap_or_default();
    title_bar::parse_layout(&layout)
}

fn layout() -> ButtonLayout {
    match Platform::current() {
        Platform::Macos => ButtonLayout::macos(),
        Platform::Linux => LAYOUT.get().cloned().unwrap_or_else(ButtonLayout::gnome),
        _ => ButtonLayout::windows(),
    }
}

fn windows_11() -> bool {
    #[cfg(windows)]
    {
        windows_registry::LOCAL_MACHINE
            .open(r"SOFTWARE\Microsoft\Windows NT\CurrentVersion")
            .and_then(|key| key.get_string("CurrentBuildNumber"))
            .is_ok_and(|build| title_bar::windows_11(&build))
    }
    #[cfg(not(windows))]
    false
}

fn view(choice: TitleBar) -> TitleBarView {
    let custom = CUSTOM.load(Ordering::Relaxed);
    let wanted = title_bar::custom(choice, Platform::current(), &desktop());
    TitleBarView {
        custom,
        platform: Platform::current(),
        layout: layout(),
        windows11: windows_11(),
        restart: wanted != custom,
    }
}

/// What the page draws for the bar.
#[tauri::command]
pub fn title_bar_view(state: State<'_, AppState>) -> TitleBarView {
    view(state.config.lock().unwrap().title_bar)
}

/// Puts the saved setting's bar on the window: at once on Windows and Linux; macOS says it
/// needs a restart (`restart`).
#[tauri::command]
pub fn title_bar_apply(window: WebviewWindow, state: State<'_, AppState>) -> TitleBarView {
    let choice = state.config.lock().unwrap().title_bar;
    // Android's window has no decorations to set (no set_decorations there).
    #[cfg(any(windows, target_os = "linux"))]
    {
        let custom = title_bar::custom(choice, Platform::current(), &desktop());
        if window.set_decorations(!custom).is_ok() {
            CUSTOM.store(custom, Ordering::Relaxed);
        }
    }
    #[cfg(not(any(windows, target_os = "linux")))]
    let _ = &window;
    view(choice)
}

/// A press on the launcher's bar: `minimize`, `maximize` (or restore), `close`, `drag`,
/// `doubleClick`, `menu` (the window menu at `x`, `y`, in the page's points) or `snap` (Windows
/// 11's snap layouts).
#[cfg(desktop)]
#[tauri::command]
pub fn window_control(window: WebviewWindow, action: &str, x: Option<f64>, y: Option<f64>) -> Result<(), String> {
    let done = match action {
        "minimize" => window.minimize(),
        "maximize" => toggle_maximize(&window),
        "close" => window.close(),
        "drag" => window.start_dragging(),
        "doubleClick" => double_click(&window),
        "menu" => window_menu(&window, x.unwrap_or(0.0), y.unwrap_or(0.0)),
        "snap" => {
            snap_layouts(&window);
            Ok(())
        }
        other => return Err(format!("unknown window action {other}")),
    };
    done.map_err(|e| e.to_string())
}

/// Android: the launcher fills the screen and draws no bar of its own, so its window has nothing to
/// minimize, maximize or drag (Tauri has none of these on mobile).
#[cfg(mobile)]
#[tauri::command]
pub fn window_control(window: WebviewWindow, action: &str, x: Option<f64>, y: Option<f64>) -> Result<(), String> {
    let _ = (window, x, y);
    Err(format!("no window action {action} on this system"))
}

#[cfg(desktop)]
fn toggle_maximize(window: &WebviewWindow) -> tauri::Result<()> {
    if window.is_maximized()? {
        window.unmaximize()
    } else {
        window.maximize()
    }
}

/// A double click on the bar: what macOS' setting says (Desktop & Dock), elsewhere maximize or
/// restore, as Windows and GNOME do.
#[cfg(desktop)]
fn double_click(window: &WebviewWindow) -> tauri::Result<()> {
    #[cfg(target_os = "macos")]
    {
        use openrac_launcher_core::title_bar::DoubleClick;
        let setting = std::process::Command::new("defaults")
            .args(["read", "-g", "AppleActionOnDoubleClick"])
            .output()
            .map(|out| String::from_utf8_lossy(&out.stdout).into_owned())
            .unwrap_or_default();
        match title_bar::macos_double_click(&setting) {
            DoubleClick::Zoom => toggle_maximize(window),
            DoubleClick::Minimize => window.minimize(),
            DoubleClick::Nothing => Ok(()),
        }
    }
    #[cfg(not(target_os = "macos"))]
    toggle_maximize(window)
}

/// The window menu: Windows' own system menu (as a right click on a title bar or Alt+Space
/// opens it), GNOME's items on Linux. macOS has none.
#[cfg_attr(target_os = "macos", allow(unused_variables))]
#[cfg(desktop)]
fn window_menu(window: &WebviewWindow, x: f64, y: f64) -> tauri::Result<()> {
    #[cfg(windows)]
    {
        let origin = window.inner_position()?;
        let scale = window.scale_factor()?;
        let hwnd = window.hwnd()?.0;
        win32::system_menu(hwnd, origin.x + (x * scale) as i32, origin.y + (y * scale) as i32);
    }
    #[cfg(target_os = "linux")]
    {
        use tauri::menu::{CheckMenuItem, Menu, MenuItem, PredefinedMenuItem};
        let maximized = window.is_maximized()?;
        let menu = Menu::with_items(
            window,
            &[
                &MenuItem::with_id(window, "title-bar-hide", "Hide", true, None::<&str>)?,
                &MenuItem::with_id(
                    window,
                    "title-bar-maximize",
                    if maximized { "Restore" } else { "Maximize" },
                    window.is_resizable()?,
                    None::<&str>,
                )?,
                &PredefinedMenuItem::separator(window)?,
                &CheckMenuItem::with_id(
                    window,
                    "title-bar-on-top",
                    "Always on Top",
                    true,
                    window.is_always_on_top()?,
                    None::<&str>,
                )?,
                &PredefinedMenuItem::separator(window)?,
                &MenuItem::with_id(window, "title-bar-close", "Close", true, None::<&str>)?,
            ],
        )?;
        window.popup_menu_at(&menu, tauri::LogicalPosition::new(x, y))?;
    }
    Ok(())
}

/// An item picked in the Linux window menu.
#[cfg(target_os = "linux")]
fn window_menu_pick(window: &tauri::Window, id: &str) {
    let _ = match id {
        "title-bar-hide" => window.minimize(),
        "title-bar-maximize" => {
            if window.is_maximized().unwrap_or(false) {
                window.unmaximize()
            } else {
                window.maximize()
            }
        }
        "title-bar-on-top" => window.set_always_on_top(!window.is_always_on_top().unwrap_or(false)),
        "title-bar-close" => window.close(),
        _ => Ok(()),
    };
}

/// Windows 11 shows its snap layouts over a maximize button held under the pointer. The page's
/// button is not the system's, so the flyout is asked for as its shortcut does (Win+Z), only while
/// this window is in front.
#[cfg_attr(not(windows), allow(unused_variables))]
#[cfg(desktop)]
fn snap_layouts(window: &WebviewWindow) {
    #[cfg(windows)]
    if windows_11() {
        if let Ok(hwnd) = window.hwnd() {
            win32::snap_layouts(hwnd.0);
        }
    }
}

#[cfg(windows)]
mod win32 {
    use std::ffi::c_void;
    use std::mem::size_of;

    use windows_sys::Win32::UI::Input::KeyboardAndMouse::{
        SendInput, INPUT, INPUT_0, INPUT_KEYBOARD, KEYBDINPUT, KEYEVENTF_KEYUP, VK_LWIN, VK_Z,
    };
    use windows_sys::Win32::UI::WindowsAndMessaging::{
        EnableMenuItem, GetForegroundWindow, GetSystemMenu, IsZoomed, PostMessageW, TrackPopupMenu, MF_BYCOMMAND,
        MF_ENABLED, MF_GRAYED, SC_CLOSE, SC_MAXIMIZE, SC_MINIMIZE, SC_MOVE, SC_RESTORE, SC_SIZE, TPM_RETURNCMD,
        TPM_RIGHTBUTTON, WM_SYSCOMMAND,
    };

    /// The window's own system menu at a screen point, its items enabled as Windows does for a
    /// window with a frame; the item picked is sent to the window as the frame would send it.
    pub fn system_menu(hwnd: *mut c_void, x: i32, y: i32) {
        // SAFETY: `hwnd` is the launcher's live window, and these calls only read or show its menu.
        unsafe {
            let menu = GetSystemMenu(hwnd, 0);
            if menu.is_null() {
                return;
            }
            let zoomed = IsZoomed(hwnd) != 0;
            for (item, on) in [
                (SC_RESTORE, zoomed),
                (SC_MOVE, !zoomed),
                (SC_SIZE, !zoomed),
                (SC_MINIMIZE, true),
                (SC_MAXIMIZE, !zoomed),
                (SC_CLOSE, true),
            ] {
                EnableMenuItem(menu, item, MF_BYCOMMAND | if on { MF_ENABLED } else { MF_GRAYED });
            }
            let picked = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, x, y, 0, hwnd, std::ptr::null());
            if picked != 0 {
                PostMessageW(hwnd, WM_SYSCOMMAND, picked as usize, 0);
            }
        }
    }

    /// Win+Z, which opens the snap layouts of the window in front.
    pub fn snap_layouts(hwnd: *mut c_void) {
        let key = |vk: u16, up: bool| INPUT {
            r#type: INPUT_KEYBOARD,
            Anonymous: INPUT_0 {
                ki: KEYBDINPUT {
                    wVk: vk,
                    wScan: 0,
                    dwFlags: if up { KEYEVENTF_KEYUP } else { 0 },
                    time: 0,
                    dwExtraInfo: 0,
                },
            },
        };
        let keys = [key(VK_LWIN, false), key(VK_Z, false), key(VK_Z, true), key(VK_LWIN, true)];
        // SAFETY: plain calls with a local array of fully set inputs.
        unsafe {
            if GetForegroundWindow() != hwnd {
                return;
            }
            SendInput(keys.len() as u32, keys.as_ptr(), size_of::<INPUT>() as i32);
        }
    }
}
