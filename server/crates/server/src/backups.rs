//! A backup a day, kept next to the database, and backups from the command line.

use std::path::{Path, PathBuf};
use std::time::Duration;

use anyhow::Context;
use time::OffsetDateTime;

use crate::private;
use crate::store::{Backup, Store};

/// How often it is looked whether today's backup is there.
const CHECK_INTERVAL: Duration = Duration::from_secs(60 * 60);
const PREFIX: &str = "openspeak-auto-";

/// Where and how many daily backups are kept.
pub struct Daily {
    pub folder: PathBuf,
    /// The newest ones; at least 1.
    pub keep: usize,
}

impl Daily {
    /// Makes a backup now if today has none, and then every day until the program ends.
    pub async fn run(self, store: Store) {
        // Those of versions that left them the rights of the folder.
        if cfg!(windows) {
            private::protect_all(&self.folder, PREFIX);
        }
        let mut every = tokio::time::interval(CHECK_INTERVAL);
        loop {
            every.tick().await;
            match self.make(&store, OffsetDateTime::now_utc()).await {
                Ok(Some(path)) => tracing::info!("daily backup in {}", path.display()),
                Ok(None) => {}
                Err(e) => tracing::warn!("no daily backup: {e:#}"),
            }
        }
    }

    /// The file it made, or none if there is already one of the same day.
    pub async fn make(
        &self,
        store: &Store,
        now: OffsetDateTime,
    ) -> anyhow::Result<Option<PathBuf>> {
        let date = now.date();
        let name =
            format!("{PREFIX}{:04}-{:02}-{:02}.json", date.year(), date.month() as u8, date.day());
        let path = self.folder.join(name);
        if path.exists() {
            return Ok(None);
        }
        let backup = store.backup().await?;
        create_private_folder(&self.folder)
            .with_context(|| format!("cannot create {}", self.folder.display()))?;
        write(&path, &backup)?;
        self.remove_old()?;
        Ok(Some(path))
    }

    fn remove_old(&self) -> anyhow::Result<()> {
        let mut names: Vec<_> = std::fs::read_dir(&self.folder)?
            .filter_map(|file| file.ok()?.file_name().into_string().ok())
            .filter(|name| is_daily(name))
            .collect();
        names.sort_unstable();
        let old = names.len().saturating_sub(self.keep.max(1));
        for name in &names[..old] {
            let path = self.folder.join(name);
            std::fs::remove_file(&path)
                .with_context(|| format!("cannot remove {}", path.display()))?;
        }
        Ok(())
    }
}

/// Only files this server made itself are ever removed.
fn is_daily(name: &str) -> bool {
    let date = name.strip_prefix(PREFIX).and_then(|n| n.strip_suffix(".json"));
    date.is_some_and(|date| {
        date.len() == 10
            && date.bytes().enumerate().all(|(i, b)| match i {
                4 | 7 => b == b'-',
                _ => b.is_ascii_digit(),
            })
    })
}

fn create_private_folder(folder: &Path) -> std::io::Result<()> {
    let mut builder = std::fs::DirBuilder::new();
    builder.recursive(true);
    #[cfg(unix)]
    std::os::unix::fs::DirBuilderExt::mode(&mut builder, 0o700);
    builder.create(folder)
}

/// Writes a backup so that `path` always holds a whole one, also if the disk is full.
pub fn write(path: &Path, backup: &Backup) -> anyhow::Result<()> {
    let text = serde_json::to_vec(backup)?;
    let mut unfinished = path.as_os_str().to_owned();
    unfinished.push(".tmp");
    let unfinished = PathBuf::from(unfinished);
    private::write(&unfinished, &text)
        .and_then(|()| std::fs::rename(&unfinished, path))
        .inspect_err(|_| drop(std::fs::remove_file(&unfinished)))
        .with_context(|| format!("cannot write {}", path.display()))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[tokio::test]
    async fn one_a_day_and_only_the_newest_stay() {
        let mut random = [0; 8];
        getrandom::fill(&mut random).unwrap();
        let folder = std::env::temp_dir()
            .join(format!("openspeak_backups_{:016x}", u64::from_ne_bytes(random)));
        std::fs::create_dir_all(&folder).unwrap();
        let url = format!("sqlite://{}/test.db", folder.to_string_lossy().replace('\\', "/"));
        let store = Store::open(&url, &["Lobby".to_owned()], None).await.unwrap();
        let daily = Daily { folder: folder.join("backups"), keep: 3 };

        let start = OffsetDateTime::from_unix_timestamp(1_798_600_000).unwrap();
        let first = daily.make(&store, start).await.unwrap().unwrap();
        assert!(first.ends_with("openspeak-auto-2026-12-30.json"), "{}", first.display());
        assert!(daily.make(&store, start).await.unwrap().is_none());
        // Whatever else is there is not touched.
        for other in ["openspeak-auto-2020.json", "openspeak-backup-1.json"] {
            std::fs::write(daily.folder.join(other), "mine").unwrap();
        }
        for day in 1..5 {
            let made = daily.make(&store, start + Duration::from_secs(day * 24 * 3600)).await;
            assert!(made.unwrap().is_some());
        }
        let mut names: Vec<_> = std::fs::read_dir(&daily.folder)
            .unwrap()
            .map(|f| f.unwrap().file_name().into_string().unwrap())
            .collect();
        names.sort_unstable();
        assert_eq!(
            names,
            [
                "openspeak-auto-2020.json",
                "openspeak-auto-2027-01-01.json",
                "openspeak-auto-2027-01-02.json",
                "openspeak-auto-2027-01-03.json",
                "openspeak-backup-1.json",
            ]
        );
        let newest = std::fs::read(daily.folder.join("openspeak-auto-2027-01-03.json")).unwrap();
        let backup: Backup = serde_json::from_slice(&newest).unwrap();
        assert_eq!(backup.channels[0].name, "Lobby");
        #[cfg(unix)]
        {
            use std::os::unix::fs::PermissionsExt;
            let file = daily.folder.join("openspeak-auto-2027-01-03.json");
            let mode = std::fs::metadata(file).unwrap().permissions().mode();
            assert_eq!(mode & 0o777, 0o600, "{mode:o}");
        }
        drop(store);
        let _ = std::fs::remove_dir_all(folder);
    }
}
