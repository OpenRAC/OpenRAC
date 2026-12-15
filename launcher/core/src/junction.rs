//! Directory junctions on Windows: a folder that leads to another folder on a local drive. Unlike
//! a symbolic link, a junction needs no administrator and no Developer Mode. Made the way `mklink
//! /J` makes one (a mount point reparse point), without a shell that would read `%` or `&` in a
//! folder's name.

use std::io;
use std::os::windows::ffi::OsStrExt;
use std::path::Path;

use windows_sys::Win32::Foundation::{CloseHandle, GENERIC_WRITE, INVALID_HANDLE_VALUE};
use windows_sys::Win32::Storage::FileSystem::{
    CreateFileW, FILE_FLAG_BACKUP_SEMANTICS, FILE_FLAG_OPEN_REPARSE_POINT, FILE_SHARE_DELETE, FILE_SHARE_READ,
    FILE_SHARE_WRITE, OPEN_EXISTING,
};
use windows_sys::Win32::System::Ioctl::FSCTL_SET_REPARSE_POINT;
use windows_sys::Win32::System::IO::DeviceIoControl;

/// The reparse tag of a junction (a mount point).
const IO_REPARSE_TAG_MOUNT_POINT: u32 = 0xA000_0003;

/// The bytes before a mount point's names: the tag, the data length and a reserved word, then
/// four name offsets and lengths.
const HEADER: usize = 8;
const NAMES_HEADER: usize = 8;

/// Makes `link`, a new empty folder, a junction to `target` (a full path on a local drive). A
/// failure leaves no folder behind.
pub fn create(link: &Path, target: &Path) -> io::Result<()> {
    if !target.is_absolute() {
        return Err(io::Error::new(io::ErrorKind::InvalidInput, "a junction needs a full path"));
    }
    std::fs::create_dir(link)?;
    let made = set(link, target);
    if made.is_err() {
        let _ = std::fs::remove_dir(link);
    }
    made
}

/// The mount point data for `target`: its name as the system reads it (`\??\C:\...`), then as
/// shown, each ending in a nul.
fn reparse_data(target: &Path) -> io::Result<Vec<u8>> {
    let print: Vec<u16> = target.as_os_str().encode_wide().collect();
    let substitute: Vec<u16> = r"\??\".encode_utf16().chain(print.iter().copied()).collect();
    let names: Vec<u16> = substitute.iter().chain(&[0]).chain(&print).chain(&[0]).copied().collect();
    let data_len = NAMES_HEADER + names.len() * 2;
    let too_long = || io::Error::new(io::ErrorKind::InvalidInput, "the folder's path is too long for a junction");
    let data_len_u16 = u16::try_from(data_len).map_err(|_| too_long())?;
    let half = |n: usize| u16::try_from(n * 2).map_err(|_| too_long());

    let mut out = Vec::with_capacity(HEADER + data_len);
    out.extend_from_slice(&IO_REPARSE_TAG_MOUNT_POINT.to_le_bytes());
    out.extend_from_slice(&data_len_u16.to_le_bytes());
    out.extend_from_slice(&0u16.to_le_bytes());
    out.extend_from_slice(&0u16.to_le_bytes()); // substitute name offset
    out.extend_from_slice(&half(substitute.len())?.to_le_bytes());
    out.extend_from_slice(&half(substitute.len() + 1)?.to_le_bytes()); // print name offset
    out.extend_from_slice(&half(print.len())?.to_le_bytes());
    for unit in names {
        out.extend_from_slice(&unit.to_le_bytes());
    }
    Ok(out)
}

fn set(link: &Path, target: &Path) -> io::Result<()> {
    let data = reparse_data(target)?;
    let wide: Vec<u16> = link.as_os_str().encode_wide().chain(Some(0)).collect();
    // SAFETY: a nul-ended path; the handle is closed below whatever DeviceIoControl answers.
    let handle = unsafe {
        CreateFileW(
            wide.as_ptr(),
            GENERIC_WRITE,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
            std::ptr::null(),
            OPEN_EXISTING,
            FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS,
            std::ptr::null_mut(),
        )
    };
    if handle == INVALID_HANDLE_VALUE {
        return Err(io::Error::last_os_error());
    }
    let mut returned = 0u32;
    // SAFETY: an open handle and a buffer of the length given; nothing is read back.
    let ok = unsafe {
        DeviceIoControl(
            handle,
            FSCTL_SET_REPARSE_POINT,
            data.as_ptr().cast(),
            data.len() as u32,
            std::ptr::null_mut(),
            0,
            &mut returned,
            std::ptr::null_mut(),
        )
    };
    let error = (ok == 0).then(io::Error::last_os_error);
    // SAFETY: the handle CreateFileW opened, closed once.
    unsafe { CloseHandle(handle) };
    error.map_or(Ok(()), Err)
}
