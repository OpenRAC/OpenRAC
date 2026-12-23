//! On desktops without a usable kernel keyring, keep the unlock secret in a small launcher process.
//! A private socket names the process. Neither it nor the command line stores any secret.
use super::Secret;
use std::fs;
use std::io::{self, Read, Write};
use std::os::fd::{AsRawFd, FromRawFd};
use std::os::unix::fs::{DirBuilderExt, FileTypeExt, MetadataExt};
use std::os::unix::net::{UnixListener, UnixStream};
use std::path::PathBuf;
use std::time::Duration;
use zeroize::Zeroizing;

const ARG: &str = "--player-unlock-session";

fn socket(id: &str) -> io::Result<PathBuf> {
    let uid = unsafe { libc::geteuid() };
    let dir = std::env::temp_dir().join(format!("orac-{uid}"));
    if !dir.exists() {
        fs::DirBuilder::new().mode(0o700).create(&dir)?;
    }
    let meta = dir.symlink_metadata()?;
    if !meta.is_dir() || meta.uid() != uid || meta.mode() & 0o077 != 0 {
        return Err(io::ErrorKind::PermissionDenied.into());
    }
    Ok(dir.join(&id[..24]))
}

fn peer(stream: &UnixStream) -> io::Result<()> {
    let timeout = Some(Duration::from_secs(3));
    stream.set_read_timeout(timeout)?;
    stream.set_write_timeout(timeout)?;
    let fd = stream.as_raw_fd();
    // Compare the connecting process to the running binary, not an executable name supplied by the caller.
    #[cfg(target_os = "macos")]
    let executable = unsafe {
        use std::os::unix::ffi::OsStrExt;
        let (mut uid, mut gid, mut pid) = (0, 0, 0i32);
        let mut len = std::mem::size_of_val(&pid) as libc::socklen_t;
        if libc::getpeereid(fd, &mut uid, &mut gid) != 0
            || uid != libc::geteuid()
            || libc::getsockopt(fd, libc::SOL_LOCAL, libc::LOCAL_PEERPID, (&mut pid as *mut i32).cast(), &mut len) != 0
        {
            return Err(io::ErrorKind::PermissionDenied.into());
        }
        let mut path = [0u8; 4096];
        let size = libc::proc_pidpath(pid, path.as_mut_ptr().cast(), 4096);
        if size <= 0 {
            return Err(io::Error::last_os_error());
        }
        PathBuf::from(std::ffi::OsStr::from_bytes(&path[..size as usize]))
    };
    #[cfg(target_os = "linux")]
    let executable = unsafe {
        let mut cred = std::mem::zeroed::<libc::ucred>();
        let mut len = std::mem::size_of_val(&cred) as libc::socklen_t;
        if libc::getsockopt(fd, libc::SOL_SOCKET, libc::SO_PEERCRED, (&mut cred as *mut libc::ucred).cast(), &mut len)
            != 0
            || cred.uid != libc::geteuid()
        {
            return Err(io::ErrorKind::PermissionDenied.into());
        }
        PathBuf::from(format!("/proc/{}/exe", cred.pid))
    };
    let target = executable.metadata()?;
    let this = std::env::current_exe()?.metadata()?;
    if target.dev() != this.dev() || target.ino() != this.ino() {
        return Err(io::ErrorKind::PermissionDenied.into());
    }
    Ok(())
}

pub(super) fn load(id: &str) -> Option<Secret> {
    let mut stream = UnixStream::connect(socket(id).ok()?).ok()?;
    peer(&stream).ok()?;
    stream.write_all(b"r").ok()?;
    let mut key = Zeroizing::new([0; 32]);
    stream.read_exact(&mut key[..]).ok()?;
    Some(key)
}

pub(super) fn remove(id: &str) {
    let Ok(path) = socket(id) else { return };
    if let Ok(mut stream) = UnixStream::connect(&path) {
        if peer(&stream).is_ok() && stream.write_all(b"x").is_ok() {
            let _ = stream.read_exact(&mut [0]);
        }
    }
}

fn serve(mut pipe: UnixStream) -> io::Result<()> {
    let mut ticket = [0; 32];
    let mut key = Zeroizing::new([0; 32]);
    pipe.read_exact(&mut ticket)?;
    pipe.read_exact(&mut key[..])?;
    let path = socket(&hex::encode(ticket))?;
    if path.symlink_metadata().is_ok_and(|m| m.file_type().is_socket())
        && UnixStream::connect(&path).is_err_and(|e| e.kind() == io::ErrorKind::ConnectionRefused)
    {
        fs::remove_file(&path)?;
    }
    let listener = UnixListener::bind(&path)?;
    pipe.write_all(b"y")?;
    drop(pipe);
    for connection in listener.incoming() {
        let mut stream = connection?;
        if peer(&stream).is_err() {
            continue;
        }
        let mut op = [0];
        if stream.read_exact(&mut op).is_err() {
            continue;
        }
        match op[0] {
            b'r' => {
                let _ = stream.write_all(&key[..]);
            }
            b'x' => {
                drop(key);
                fs::remove_file(&path)?;
                return stream.write_all(b"y");
            }
            _ => {}
        }
    }
    Ok(())
}

pub(super) fn store(id: &str, key: &Secret) -> io::Result<()> {
    remove(id);
    let (mut parent, child) = UnixStream::pair()?;
    parent.set_read_timeout(Some(Duration::from_secs(5)))?;
    #[cfg(test)]
    std::thread::spawn(move || serve(child));
    #[cfg(not(test))]
    {
        let mut helper = launch(child)?;
        std::thread::spawn(move || {
            let _ = helper.wait();
        });
    }
    parent.write_all(&hex::decode(id).map_err(|_| io::ErrorKind::InvalidInput)?)?;
    parent.write_all(&key[..])?;
    parent.read_exact(&mut [0])
}

fn launch(child: UnixStream) -> io::Result<std::process::Child> {
    use std::os::fd::OwnedFd;
    use std::process::{Command, Stdio};
    let mut command = Command::new(std::env::current_exe()?);
    #[cfg(not(test))]
    command.arg(ARG);
    #[cfg(test)]
    command.args(["--exact", "player::boot::session::session_child"]).env("OPENRAC_TEST_CACHE", "1");
    command.stdin(Stdio::from(OwnedFd::from(child))).stdout(Stdio::null()).stderr(Stdio::null()).spawn()
}

/// Handle the private cache launch before Tauri registers a second window.
pub fn session_process() -> bool {
    if std::env::args_os().skip(1).ne([std::ffi::OsString::from(ARG)]) {
        return false;
    }
    run();
    true
}

fn run() {
    // Take ownership of a duplicate, leaving stdin to the runtime. Only accept a socketpair.
    let fd = unsafe { libc::dup(libc::STDIN_FILENO) };
    if fd >= 0 {
        let pipe = unsafe { UnixStream::from_raw_fd(fd) };
        if pipe.peer_addr().is_ok() {
            let _ = serve(pipe);
        }
    }
}

#[test]
fn session_child() {
    if std::env::var_os("OPENRAC_TEST_CACHE").is_some() {
        run();
    }
}

#[test]
fn another_launcher_process_can_resume_and_close_the_memory_cache() {
    let (mut parent, child) = UnixStream::pair().unwrap();
    parent.set_read_timeout(Some(Duration::from_secs(5))).unwrap();
    let mut helper = launch(child).unwrap();
    let ticket = crate::player::random::<32>().unwrap();
    let id = hex::encode(ticket);
    let secret = crate::player::random::<32>().unwrap();
    parent.write_all(&ticket).unwrap();
    parent.write_all(&secret).unwrap();
    parent.read_exact(&mut [0]).unwrap();
    let opened = load(&id);
    remove(&id);
    for _ in 0..100 {
        if helper.try_wait().unwrap().is_some() {
            break;
        }
        std::thread::sleep(Duration::from_millis(10));
    }
    if helper.try_wait().unwrap().is_none() {
        helper.kill().unwrap();
        helper.wait().unwrap();
        let _ = fs::remove_file(socket(&id).unwrap());
        panic!("The memory cache did not close.");
    }
    assert!(opened.is_some_and(|key| *key == secret));
    assert!(load(&id).is_none());
}
