//! The installed releases: one folder per release under `stable\app\versions\`, and the records of which one runs
//! (`current.json`), which one "Roll back" returns to (`previous.json`), and which are never offered again
//! (`skipped.json`). Nothing that runs is ever overwritten: a new release gets a folder of its own beside the old one.

use crate::layout::Layout;
use crate::manifest::{self, Manifest};
use crate::package::{self, UnpackLimits};
use crate::state::{InstalledRecord, Skipped};
use crate::{Context, Result, fail, files, time};
use ed25519_dalek::VerifyingKey;
use std::fs;
use std::path::Path;

pub const RELEASE_FILE_NAME: &str = "release.json";
pub const RELEASE_SIGNATURE_FILE_NAME: &str = "release.sig";

pub fn read_current(layout: &Layout) -> Result<Option<InstalledRecord>> {
    files::read_json(&layout.current_file())
}

pub fn read_previous(layout: &Layout) -> Result<Option<InstalledRecord>> {
    files::read_json(&layout.previous_file())
}

pub fn read_skipped(layout: &Layout) -> Result<Skipped> {
    Ok(files::read_json(&layout.skipped_file())?.unwrap_or_default())
}

/// The manifest of an installed release, as it was checked when the release was installed. It is not checked again:
/// whoever can change it can change the release's programs as well.
pub fn installed_manifest(layout: &Layout, id: &str) -> Result<Manifest> {
    if !manifest::is_valid_release_id(id) {
        fail!("invalid release id {id:?}");
    }
    let path = layout.version(id).join(RELEASE_FILE_NAME);
    let Some(manifest) = files::read_json::<Manifest>(&path)? else {
        fail!("release {id} is not installed: {} is missing", path.display());
    };
    manifest.validate()?;
    if manifest.id != id {
        fail!("{} describes release {}, not {id}", path.display(), manifest.id);
    }
    Ok(manifest)
}

/// Whether the release's folder is complete: its manifest is written last, once everything else is in place.
pub fn is_installed(layout: &Layout, id: &str) -> bool {
    installed_manifest(layout, id).is_ok() && layout.browser(id).is_file()
}

/// Checks a release and installs it beside the others, unless it is installed already. The package is copied to
/// `stable\pending\` and checked against the signed manifest as it is copied, then unpacked into a folder that only
/// gets the release's name once it is complete. `progress` is told how many bytes of the package have been copied.
pub fn install_package(
    layout: &Layout,
    manifest_bytes: &[u8],
    signature: &str,
    package_path: &Path,
    trusted: &[VerifyingKey],
    progress: impl FnMut(u64),
) -> Result<Manifest> {
    let manifest = manifest::verify(manifest_bytes, signature, trusted)?;
    let id = manifest.id.clone();
    if is_installed(layout, &id) {
        return Ok(manifest);
    }

    let pending = layout.pending().join(&id);
    let _ = files::remove_dir_all_with_retries(&pending);
    fs::create_dir_all(&pending).context(format!("creating {}", pending.display()))?;
    let staged_package = pending.join(manifest::PACKAGE_FILE_NAME);
    files::copy_verified(
        package_path,
        &staged_package,
        manifest.package.size,
        &manifest.package.sha256,
        progress,
    )?;

    let versions = layout.versions();
    fs::create_dir_all(&versions).context(format!("creating {}", versions.display()))?;
    let partial = versions.join(format!(".{id}.partial-{}", files::random_suffix()));
    let result = (|| -> Result<()> {
        package::unpack(&staged_package, &partial, &UnpackLimits::default())?;
        if !partial.join("bin").join(crate::layout::BROWSER_FILE_NAME).is_file() {
            fail!(
                "the package of release {id} has no bin\\{}",
                crate::layout::BROWSER_FILE_NAME
            );
        }
        fs::write(partial.join(RELEASE_SIGNATURE_FILE_NAME), signature)?;
        fs::write(partial.join(RELEASE_FILE_NAME), manifest_bytes)?;
        let destination = layout.version(&id);
        if destination.exists() {
            // An earlier install that was cut short left the folder without its manifest.
            remove_version_folder(&destination)?;
        }
        files::rename_with_retries(&partial, &destination).context(format!("naming {}", destination.display()))
    })();
    let _ = files::remove_dir_all_with_retries(&pending);
    if let Err(error) = result {
        let _ = files::remove_dir_all_with_retries(&partial);
        return Err(error);
    }
    Ok(manifest)
}

/// Makes `id` the release that runs, and the one that ran so far the one "Roll back" returns to.
pub fn switch_to(layout: &Layout, id: &str, verified: bool) -> Result<()> {
    let current = read_current(layout)?;
    if current.as_ref().is_some_and(|current| current.id == id) {
        return Ok(());
    }
    if let Some(current) = current {
        files::write_json_atomic(&layout.previous_file(), &current)?;
    }
    let record = InstalledRecord {
        id: id.to_owned(),
        installed_at: time::now_rfc3339(),
        verified,
    };
    files::write_json_atomic(&layout.current_file(), &record)
}

/// Records that the running release started and ran properly.
pub fn mark_verified(layout: &Layout) -> Result<()> {
    if let Some(mut current) = read_current(layout)?
        && !current.verified
    {
        current.verified = true;
        files::write_json_atomic(&layout.current_file(), &current)?;
    }
    Ok(())
}

/// Goes back to the previous release, and never offers the one left again. Returns `(left, returned to)`. The release
/// left never becomes the one "Roll back" returns to, so there is no previous release afterwards.
pub fn roll_back(layout: &Layout) -> Result<(InstalledRecord, InstalledRecord)> {
    let Some(current) = read_current(layout)? else {
        fail!("no release is installed");
    };
    let Some(mut previous) = read_previous(layout)? else {
        fail!("there is no previous release to roll back to");
    };
    if !is_installed(layout, &previous.id) {
        fail!("the previous release {} is no longer installed", previous.id);
    }
    let mut skipped = read_skipped(layout)?;
    if !skipped.skipped.contains(&current.id) {
        skipped.skipped.push(current.id.clone());
    }
    files::write_json_atomic(&layout.skipped_file(), &skipped)?;
    previous.verified = true;
    files::write_json_atomic(&layout.current_file(), &previous)?;
    match fs::remove_file(layout.previous_file()) {
        Ok(()) => {}
        Err(error) if error.kind() == std::io::ErrorKind::NotFound => {}
        Err(error) => fail!("removing {}: {error}", layout.previous_file().display()),
    }
    Ok((current, previous))
}

/// Renames the folder aside first, which Windows refuses while a program in it runs, so that a folder in use is left
/// whole rather than half deleted.
fn remove_version_folder(folder: &Path) -> Result<()> {
    let name = folder
        .file_name()
        .map(|name| name.to_string_lossy().into_owned())
        .unwrap_or_default();
    let aside = folder.with_file_name(format!(".{name}.removing-{}", files::random_suffix()));
    fs::rename(folder, &aside).context(format!("{} is in use", folder.display()))?;
    files::remove_dir_all_with_retries(&aside).context(format!("removing {}", aside.display()))
}

/// Removes every installed release but those in `keep`, skipping any that is still in use, and whatever installs and
/// removals were cut short. Returns the ids removed.
pub fn prune_versions(layout: &Layout, keep: &[String]) -> Vec<String> {
    let mut removed = Vec::new();
    let Ok(entries) = fs::read_dir(layout.versions()) else {
        return removed;
    };
    for entry in entries.flatten() {
        let name = entry.file_name().to_string_lossy().into_owned();
        let path = entry.path();
        if manifest::is_valid_release_id(&name) {
            if !keep.contains(&name) && remove_version_folder(&path).is_ok() {
                removed.push(name);
            }
        } else if name.starts_with('.') && (name.contains(".partial-") || name.contains(".removing-")) {
            let old_enough = name.contains(".removing-")
                || entry
                    .metadata()
                    .and_then(|metadata| metadata.modified())
                    .is_ok_and(|modified| modified.elapsed().is_ok_and(|age| age.as_secs() > 3600));
            if old_enough {
                let _ = files::remove_dir_all_with_retries(&path);
            }
        }
    }
    if let Ok(entries) = fs::read_dir(layout.pending()) {
        for entry in entries.flatten() {
            let name = entry.file_name().to_string_lossy().into_owned();
            if !keep.contains(&name) {
                let _ = files::remove_dir_all_with_retries(&entry.path());
            }
        }
    }
    removed
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::feed::LocalFeed;
    use crate::feed::tests::{publish_sample, scratch};
    use crate::keys::generate_signing_key;
    use std::io::Write;
    use zip::write::SimpleFileOptions;

    fn sample_package(path: &Path) {
        let mut zip = zip::ZipWriter::new(fs::File::create(path).unwrap());
        zip.start_file("bin/ladybird.exe", SimpleFileOptions::default())
            .unwrap();
        zip.write_all(b"browser").unwrap();
        zip.start_file("launcher/Oxide.exe", SimpleFileOptions::default())
            .unwrap();
        zip.write_all(b"launcher").unwrap();
        zip.finish().unwrap();
    }

    #[test]
    fn installs_switches_and_rolls_back() {
        let folder = scratch("install");
        let layout = Layout::new(folder.join("root"));
        let feed = LocalFeed::new(layout.feed());
        let key = generate_signing_key();
        let trusted = [key.verifying_key()];
        let package = folder.join("package.zip");
        sample_package(&package);

        let a = publish_sample(&feed, &key, &package, 0, &[]);
        let b = publish_sample(&feed, &key, &package, 1, &[]);
        for release in [&a, &b] {
            let (bytes, signature) = feed.read_release(&release.id).unwrap();
            let mut copied = 0;
            let installed = install_package(
                &layout,
                &bytes,
                &signature,
                &feed.package(&release.id),
                &trusted,
                |done| copied = done,
            )
            .unwrap();
            assert_eq!(&installed, release);
            assert_eq!(copied, release.package.size);
            assert!(is_installed(&layout, &release.id));
            assert_eq!(fs::read(layout.browser(&release.id)).unwrap(), b"browser");
        }
        assert!(
            !layout.pending().join(&a.id).exists(),
            "the staged package goes once it is unpacked"
        );

        switch_to(&layout, &a.id, true).unwrap();
        assert!(read_previous(&layout).unwrap().is_none());
        switch_to(&layout, &b.id, false).unwrap();
        assert_eq!(read_current(&layout).unwrap().unwrap().id, b.id);
        assert!(!read_current(&layout).unwrap().unwrap().verified);
        assert_eq!(read_previous(&layout).unwrap().unwrap().id, a.id);
        mark_verified(&layout).unwrap();
        assert!(read_current(&layout).unwrap().unwrap().verified);

        let (left, returned) = roll_back(&layout).unwrap();
        assert_eq!((left.id.as_str(), returned.id.as_str()), (b.id.as_str(), a.id.as_str()));
        assert_eq!(read_current(&layout).unwrap().unwrap().id, a.id);
        assert!(read_previous(&layout).unwrap().is_none());
        assert_eq!(read_skipped(&layout).unwrap().skipped, vec![b.id.clone()]);
        assert!(roll_back(&layout).is_err(), "there is nothing left to roll back to");

        let removed = prune_versions(&layout, &[a.id.clone()]);
        assert_eq!(removed, vec![b.id.clone()]);
        assert!(is_installed(&layout, &a.id));
        assert!(!layout.version(&b.id).exists());
        fs::remove_dir_all(folder).unwrap();
    }

    #[test]
    fn refuses_tampered_packages_and_signatures() {
        let folder = scratch("install-tampered");
        let layout = Layout::new(folder.join("root"));
        let feed = LocalFeed::new(layout.feed());
        let key = generate_signing_key();
        let package = folder.join("package.zip");
        sample_package(&package);
        let a = publish_sample(&feed, &key, &package, 0, &[]);
        let (bytes, signature) = feed.read_release(&a.id).unwrap();

        let stranger = generate_signing_key();
        assert!(
            install_package(
                &layout,
                &bytes,
                &signature,
                &feed.package(&a.id),
                &[stranger.verifying_key()],
                |_| {}
            )
            .is_err()
        );

        let mut tampered = fs::read(feed.package(&a.id)).unwrap();
        let last = tampered.len() - 1;
        tampered[last] ^= 1;
        let tampered_path = folder.join("tampered.zip");
        fs::write(&tampered_path, tampered).unwrap();
        assert!(
            install_package(
                &layout,
                &bytes,
                &signature,
                &tampered_path,
                &[key.verifying_key()],
                |_| {}
            )
            .is_err()
        );
        assert!(!layout.version(&a.id).exists());
        assert!(!is_installed(&layout, &a.id));
        fs::remove_dir_all(folder).unwrap();
    }

    #[test]
    fn leaves_a_release_in_use_whole() {
        let folder = scratch("install-in-use");
        let layout = Layout::new(folder.join("root"));
        let feed = LocalFeed::new(layout.feed());
        let key = generate_signing_key();
        let package = folder.join("package.zip");
        sample_package(&package);
        let a = publish_sample(&feed, &key, &package, 0, &[]);
        let (bytes, signature) = feed.read_release(&a.id).unwrap();
        install_package(
            &layout,
            &bytes,
            &signature,
            &feed.package(&a.id),
            &[key.verifying_key()],
            |_| {},
        )
        .unwrap();

        // An open file without FILE_SHARE_DELETE stands in for a program that runs from the folder.
        #[cfg(windows)]
        {
            use std::os::windows::fs::OpenOptionsExt;
            let open = fs::OpenOptions::new()
                .read(true)
                .share_mode(1)
                .open(layout.browser(&a.id))
                .unwrap();
            assert!(prune_versions(&layout, &[]).is_empty());
            assert!(is_installed(&layout, &a.id), "a release in use stays whole");
            drop(open);
        }
        assert_eq!(prune_versions(&layout, &[]), vec![a.id.clone()]);
        fs::remove_dir_all(folder).unwrap();
    }
}
