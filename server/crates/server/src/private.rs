//! Files that only the user the server runs as can read: they hold password hashes and the key of
//! the certificate. On Windows also SYSTEM and administrators, who can read everything anyway.

use std::fs::{File, OpenOptions};
use std::io::{Result, Write};
use std::path::Path;

/// Writes such a file, over one that may be there.
pub fn write(path: &Path, bytes: &[u8]) -> Result<()> {
    create(OpenOptions::new().write(true).create(true).truncate(true), path)?.write_all(bytes)
}

/// Opens a file with `options`, which create it, for nobody else before anything is in it.
pub fn create(options: &mut OpenOptions, path: &Path) -> Result<File> {
    #[cfg(unix)]
    std::os::unix::fs::OpenOptionsExt::mode(options, 0o600);
    let file = options.open(path)?;
    #[cfg(windows)]
    protect(path);
    Ok(file)
}

/// Takes the rights to a file that is there from everybody else.
#[cfg(unix)]
pub fn protect(path: &Path) {
    use std::os::unix::fs::PermissionsExt;
    let Ok(metadata) = std::fs::metadata(path) else { return };
    if metadata.permissions().mode() & 0o077 != 0 {
        let private = std::fs::Permissions::from_mode(0o600);
        if let Err(e) = std::fs::set_permissions(path, private) {
            tracing::warn!("cannot make {} private: {e}", path.display());
        }
    }
}

/// Takes away the rights a file has from its folder, so that others on this machine cannot read
/// it. Rights somebody gave to this very file stay. The path may have a `*` in its name.
#[cfg(windows)]
pub fn protect(path: &Path) {
    if let Err(e) = windows::protect(path) {
        tracing::warn!(
            "cannot make {} private, others on this machine may be able to read it: {e}",
            path.display()
        );
    }
}

/// Does that for all files in `folder` whose names begin with `start`.
pub fn protect_all(folder: &Path, start: &str) {
    let Ok(files) = std::fs::read_dir(folder) else { return };
    let found: Vec<_> = files
        .flatten()
        .filter(|file| file.file_name().to_string_lossy().starts_with(start))
        .map(|file| file.path())
        .collect();
    // One call for all of them, as each starts a program.
    if cfg!(windows) && !found.is_empty() {
        return protect(&folder.join(format!("{start}*")));
    }
    for file in found {
        protect(&file);
    }
}

#[cfg(windows)]
mod windows {
    use std::io::{Error, Result};
    use std::os::windows::process::CommandExt;
    use std::path::{Path, PathBuf};
    use std::process::{Command, Stdio};
    use std::sync::OnceLock;

    use sysinfo::{ProcessRefreshKind, ProcessesToUpdate, RefreshKind, System, UpdateKind};

    /// The same on every Windows, while their names depend on its language.
    const SYSTEM: &str = "S-1-5-18";
    const ADMINISTRATORS: &str = "S-1-5-32-544";
    /// No console window, if the server has none itself.
    const CREATE_NO_WINDOW: u32 = 0x0800_0000;

    /// With the tool of Windows for it: the functions of Windows would need unsafe code. It changes
    /// nothing if any part of this fails, so the server never locks itself out.
    pub fn protect(path: &Path) -> Result<()> {
        let user = own_user().ok_or_else(|| Error::other("cannot tell which user this is"))?;
        let root = std::env::var_os("SystemRoot").unwrap_or_else(|| "C:\\Windows".into());
        // Never one of the same name that is somewhere else.
        let icacls = PathBuf::from(root).join("System32").join("icacls.exe");
        let output = Command::new(icacls)
            // It takes a path that begins with a slash for an option.
            .arg(std::path::absolute(path)?)
            .args(["/inheritance:r", "/grant:r"])
            .args([SYSTEM, ADMINISTRATORS, user].map(|sid| format!("*{sid}:F")))
            .creation_flags(CREATE_NO_WINDOW)
            .stdin(Stdio::null())
            .output()?;
        match output.status.success() {
            true => Ok(()),
            false => Err(Error::other(format!("icacls ended with {}", output.status))),
        }
    }

    fn own_user() -> Option<&'static str> {
        static USER: OnceLock<Option<String>> = OnceLock::new();
        USER.get_or_init(|| {
            let pid = sysinfo::get_current_pid().ok()?;
            let mut system = System::new_with_specifics(RefreshKind::nothing()).ok()?;
            system.refresh_processes_specifics(
                ProcessesToUpdate::Some(&[pid]),
                false,
                ProcessRefreshKind::nothing().with_user(UpdateKind::Always),
            );
            Some(system.process(pid)?.user_id()?.to_string())
        })
        .as_deref()
    }
}

#[cfg(all(test, windows))]
mod tests {
    use std::process::Command;

    use super::*;

    fn icacls(path: &Path, change: &[&str]) -> String {
        let output = Command::new("icacls").arg(path).args(change).output().unwrap();
        assert!(output.status.success(), "{output:?}");
        String::from_utf8_lossy(&output.stdout).into_owned()
    }

    #[test]
    fn files_do_not_get_the_rights_of_their_folder() {
        const EVERYONE: &str = "*S-1-1-0";
        let mut random = [0; 8];
        getrandom::fill(&mut random).unwrap();
        let name = format!("openspeak private {:016x}", u64::from_ne_bytes(random));
        let folder = std::env::temp_dir().join(name);
        std::fs::create_dir_all(&folder).unwrap();
        icacls(&folder, &["/grant", &format!("{EVERYONE}:(OI)(CI)(R)")]);
        // As SQLite does it.
        let usual = [folder.join("some.db-wal"), folder.join("some.db-shm")];
        for path in &usual {
            std::fs::write(path, "secret").unwrap();
            assert!(icacls(path, &[]).contains(":(I)(R)"), "others can read it");
        }
        let other = folder.join("other.txt");
        std::fs::write(&other, "for all").unwrap();

        let private = folder.join("private");
        write(&private, b"secret").unwrap();
        protect_all(&folder, "some.db-");
        protect_all(&folder, "missing-");
        for path in usual.iter().chain([&private]) {
            let rights = icacls(path, &[]);
            assert!(!rights.contains("(I)") && !rights.contains("(R)"), "{rights}");
            // It still can be read and written here.
            assert_eq!(std::fs::read(path).unwrap(), b"secret");
            write(path, b"changed").unwrap();
        }
        assert!(icacls(&other, &[]).contains(":(I)(R)"));

        // What somebody allows for this very file stays, such as for a program that copies it.
        icacls(&private, &["/grant", &format!("{EVERYONE}:(R)")]);
        protect(&private);
        assert!(icacls(&private, &[]).contains(":(R)"));
        std::fs::remove_dir_all(&folder).unwrap();
    }
}
