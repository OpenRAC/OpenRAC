// No console window behind the launcher in release builds on Windows.
#![cfg_attr(not(debug_assertions), windows_subsystem = "windows")]

fn main() {
    #[cfg(any(target_os = "macos", target_os = "linux"))]
    if openrac_launcher_core::player::session_process() {
        return;
    }
    openrac_launcher_lib::run()
}
