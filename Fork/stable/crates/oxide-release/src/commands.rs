use oxide_core::feed::LocalFeed;
use oxide_core::keys::{self, SigningKey};
use oxide_core::layout::Layout;
use oxide_core::manifest::{self, Manifest, PACKAGE_FILE_NAME, PackageInfo, SCHEMA};
use oxide_core::package::{self, PackSpec};
use oxide_core::registration;
use oxide_core::state::Status;
use oxide_core::win::{self, Shortcut};
use oxide_core::{Context, Error, Result, fail, files, install, time};
use serde_json::json;
use std::collections::HashSet;
use std::fs;
use std::path::{Path, PathBuf};

/// Options as `--name value`, and switches as `--name`.
struct Options {
    values: Vec<(String, String)>,
    switches: HashSet<String>,
}

const SWITCHES: [&str; 6] = [
    "--dirty",
    "--no-shortcuts",
    "--no-launch",
    "--revoke",
    "--store-locally",
    "--clear",
];

impl Options {
    fn parse(arguments: &[String]) -> Result<Self> {
        let mut options = Self {
            values: Vec::new(),
            switches: HashSet::new(),
        };
        let mut iterator = arguments.iter();
        while let Some(argument) = iterator.next() {
            if SWITCHES.contains(&argument.as_str()) {
                options.switches.insert(argument.clone());
            } else if argument.starts_with("--") {
                let Some(value) = iterator.next() else {
                    fail!("{argument} needs a value");
                };
                options.values.push((argument.clone(), value.clone()));
            } else {
                fail!("unexpected argument {argument:?}");
            }
        }
        Ok(options)
    }

    fn value(&self, name: &str) -> Option<&str> {
        self.values
            .iter()
            .rev()
            .find(|(key, _)| key == name)
            .map(|(_, value)| value.as_str())
    }

    fn all(&self, name: &str) -> Vec<&str> {
        self.values
            .iter()
            .filter(|(key, _)| key == name)
            .map(|(_, value)| value.as_str())
            .collect()
    }

    fn required(&self, name: &str) -> Result<&str> {
        self.value(name)
            .ok_or_else(|| Error::new(format!("{name} is required")))
    }

    fn path(&self, name: &str) -> Result<PathBuf> {
        self.required(name).map(PathBuf::from)
    }

    fn switch(&self, name: &str) -> bool {
        self.switches.contains(name)
    }

    fn layout(&self) -> Result<Layout> {
        match self.value("--root") {
            Some(root) => Ok(Layout::new(root)),
            None => Layout::default_root()
                .map(Layout::new)
                .ok_or_else(|| Error::new("LOCALAPPDATA is not set")),
        }
    }

    /// The layout of a command that writes to the root, which has to be where the rest of Windows finds it.
    fn layout_to_write(&self) -> Result<Layout> {
        let layout = self.layout()?;
        layout.ensure_in_place()?;
        Ok(layout)
    }

    fn key_folder(&self) -> Result<PathBuf> {
        if let Some(folder) = self.value("--key-dir") {
            return Ok(PathBuf::from(folder));
        }
        let profile = std::env::var_os("USERPROFILE").ok_or_else(|| Error::new("USERPROFILE is not set"))?;
        Ok(PathBuf::from(profile).join(".oxide").join("update-signing"))
    }
}

pub fn run(arguments: &[String]) -> Result<()> {
    let Some((command, rest)) = arguments.split_first() else {
        fail!("no command; see the top of Fork/stable/crates/oxide-release/src/main.rs");
    };
    let options = Options::parse(rest)?;
    match command.as_str() {
        "keygen" => keygen(&options),
        "public-key" => public_key(&options),
        "pack" => pack(&options),
        "publish-local" => publish_local(&options),
        "install" => install_release(&options),
        "verify" => verify(&options),
        "status" => status(&options),
        "roll-back" => roll_back(&options),
        "unregister" => {
            // Until the installed Oxide starts again, which registers it anew.
            let removed = registration::unregister_installed()?;
            println!("{}", json!({ "unregistered": removed }));
            Ok(())
        }
        "publish-r2" => crate::cloud::publish_r2(
            &options.layout()?,
            options.value("--id"),
            &options.path("--wrangler-config")?,
        ),
        "feed-token" => crate::cloud::feed_token(
            &if options.switch("--store-locally") {
                options.layout_to_write()?
            } else {
                options.layout()?
            },
            options.required("--label")?,
            options.switch("--revoke"),
            options.switch("--store-locally"),
            options.value("--feed-url"),
            options.value("--checkin-url"),
            &options.path("--wrangler-config")?,
        ),
        "checkin-url" => checkin_url(&options),
        other => fail!("unknown command {other:?}"),
    }
}

/// Sets (`--set URL`) or clears (`--clear`) where this install checks in at the operations dashboard (Fork/ops).
fn checkin_url(options: &Options) -> Result<()> {
    let layout = options.layout()?;
    let url = match (options.value("--set"), options.switch("--clear")) {
        (Some(url), false) => Some(url),
        (None, true) => None,
        _ => fail!("checkin-url needs either --set URL or --clear"),
    };
    oxide_core::cloud::set_checkin_url(&layout, url)?;
    println!(
        "{}",
        json!({ "checkinUrl": url, "settings": oxide_core::cloud::settings_file(&layout).display().to_string() })
    );
    Ok(())
}

const KEY_FILE_NAME: &str = "ed25519.key.dpapi";

fn load_signing_key(folder: &Path) -> Result<SigningKey> {
    let path = folder.join(KEY_FILE_NAME);
    let protected = fs::read(&path).context(format!(
        "reading the signing key {} (make one with oxide-release keygen, or restore it from its backup)",
        path.display()
    ))?;
    keys::signing_key_from_seed(&win::unprotect(&protected)?)
}

fn keygen(options: &Options) -> Result<()> {
    let folder = options.key_folder()?;
    let path = folder.join(KEY_FILE_NAME);
    if path.exists() {
        fail!("{} exists; a key is never replaced by this command", path.display());
    }
    fs::create_dir_all(&folder).context(format!("creating {}", folder.display()))?;
    let key = keys::generate_signing_key();
    fs::write(&path, win::protect(&key.to_bytes())?).context(format!("writing {}", path.display()))?;
    let public = keys::encode_public_key(&key.verifying_key());
    fs::write(folder.join("ed25519.pub"), format!("{public}\n"))?;
    if let Some(trusted) = options.value("--trusted") {
        let mut text = fs::read_to_string(trusted).context(format!("reading {trusted}"))?;
        if !text.ends_with('\n') {
            text.push('\n');
        }
        text.push_str(&format!(
            "{public}  the publishing PC's key, made {}\n",
            time::now_rfc3339()
        ));
        files::write_atomic(Path::new(trusted), text.as_bytes())?;
    }
    println!(
        "{}",
        json!({ "keyFile": path.display().to_string(), "publicKey": public })
    );
    Ok(())
}

fn public_key(options: &Options) -> Result<()> {
    let key = load_signing_key(&options.key_folder()?)?;
    println!("{}", keys::encode_public_key(&key.verifying_key()));
    Ok(())
}

fn pack(options: &Options) -> Result<()> {
    let mut licenses = Vec::new();
    for entry in options.all("--license") {
        let Some((name, path)) = entry.split_once('=') else {
            fail!("--license takes NAME=FILE, not {entry:?}");
        };
        licenses.push((name.to_owned(), PathBuf::from(path)));
    }
    // vcpkg keeps each library's licence as share\<library>\copyright.
    if let Some(folder) = options.value("--licenses-from") {
        let mut entries: Vec<_> = fs::read_dir(folder)
            .context(format!("reading {folder}"))?
            .flatten()
            .collect();
        entries.sort_by_key(|entry| entry.file_name());
        for entry in entries {
            let copyright = entry.path().join("copyright");
            if copyright.is_file() {
                licenses.push((format!("{}.txt", entry.file_name().to_string_lossy()), copyright));
            }
        }
    }
    let spec = PackSpec {
        build: options.path("--build")?,
        launcher: options.path("--launcher")?,
        ca_bundle: options.path("--ca-bundle")?,
        icons: options.all("--icon").into_iter().map(PathBuf::from).collect(),
        licenses,
    };
    let output = options.path("--out")?;
    let contents = package::collect(&spec)?;
    let summary = package::write(&contents, &output)?;
    println!(
        "{}",
        json!({
            "package": output.display().to_string(),
            "files": summary.files,
            "unpackedSize": summary.unpacked_size,
            "size": summary.size,
            "sha256": summary.sha256,
        })
    );
    Ok(())
}

fn read_notes(path: Option<&str>) -> Result<Vec<String>> {
    let Some(path) = path else {
        return Ok(Vec::new());
    };
    let text = fs::read_to_string(path).context(format!("reading {path}"))?;
    let text = text.strip_prefix('\u{feff}').unwrap_or(&text);
    Ok(text
        .lines()
        .map(|line| {
            line.trim()
                .chars()
                .filter(|character| !character.is_control())
                .take(manifest::MAXIMUM_NOTE_LENGTH)
                .collect::<String>()
        })
        .filter(|line| !line.is_empty())
        .take(manifest::MAXIMUM_NOTES)
        .collect())
}

fn publish_local(options: &Options) -> Result<()> {
    let package = options.path("--package")?;
    let commit = options.required("--commit")?.to_ascii_lowercase();
    let branch = options.required("--branch")?.to_owned();
    let product_version = match options.value("--version-file") {
        Some(path) => fs::read_to_string(path)
            .context(format!("reading {path}"))?
            .trim()
            .trim_start_matches('\u{feff}')
            .to_owned(),
        None => "0.1.0".to_owned(),
    };
    let key = load_signing_key(&options.key_folder()?)?;
    let layout = options.layout_to_write()?;

    let (size, sha256) = files::sha256_file(&package)?;
    let published = time::now();
    let manifest = Manifest {
        schema: SCHEMA,
        id: manifest::release_id(&published, &commit),
        product_version,
        commit,
        branch,
        dirty: options.switch("--dirty"),
        published_at: published.rfc3339(),
        notes: read_notes(options.value("--notes-file"))?,
        package: PackageInfo {
            name: PACKAGE_FILE_NAME.into(),
            size,
            sha256,
        },
    };
    let bytes = manifest.to_bytes()?;
    let signature = manifest::sign(&bytes, &key);
    // The launcher in the package trusts the same keys as this tool, both built from this tree: a release they would
    // refuse is never published.
    manifest::verify(&bytes, &signature, &keys::trusted_keys()?).context(
        "the release's signature is not one the launcher accepts (is the key in Fork/stable/keys/trusted.pub?)",
    )?;

    let mut keep: Vec<String> = Vec::new();
    for record in [install::read_current(&layout)?, install::read_previous(&layout)?]
        .into_iter()
        .flatten()
    {
        keep.push(record.id);
    }
    if let Some(status) = files::read_json::<Status>(&layout.status_file()).ok().flatten()
        && let Some(ready) = status.ready
    {
        keep.push(ready.id);
    }
    let feed = LocalFeed::new(layout.feed());
    feed.publish(&manifest, &bytes, &signature, &package, &keep)?;
    println!(
        "{}",
        json!({ "id": manifest.id, "commit": manifest.commit, "branch": manifest.branch, "dirty": manifest.dirty, "feed": feed.folder().display().to_string() })
    );
    Ok(())
}

fn refuse_while_running(layout: &Layout) -> Result<()> {
    if win::mutex_exists(&layout.mutex_name()) {
        fail!("Oxide is running from {}; close it first", layout.root().display());
    }
    Ok(())
}

fn install_release(options: &Options) -> Result<()> {
    let layout = options.layout_to_write()?;
    refuse_while_running(&layout)?;
    let feed = LocalFeed::new(layout.feed());
    let id = match options.value("--id") {
        Some(id) => id.to_owned(),
        None => feed
            .latest_id()?
            .ok_or_else(|| Error::new(format!("nothing is published in {}", feed.folder().display())))?,
    };
    let (bytes, signature) = feed.read_release(&id)?;
    let manifest = install::install_package(
        &layout,
        &bytes,
        &signature,
        &feed.package(&id),
        &keys::trusted_keys()?,
        |_| {},
    )?;

    let bundled = layout.launcher_in_version(&id);
    if !bundled.is_file() {
        fail!("release {id} has no launcher");
    }
    let launcher = layout.launcher();
    let (size, sha256) = files::sha256_file(&bundled)?;
    let incoming = launcher.with_file_name("Oxide.new.exe");
    files::copy_verified(&bundled, &incoming, size, &sha256, |_| {})?;
    files::rename_with_retries(&incoming, &launcher).context(format!("putting {} in place", launcher.display()))?;
    install::switch_to(&layout, &id, false)?;

    let mut shortcuts = Vec::new();
    if !options.switch("--no-shortcuts") {
        let app_user_model_id = layout.app_user_model_id();
        let start_menu = win::programs_folder()?;
        let entries = [
            (
                start_menu.join("Oxide.lnk"),
                "",
                "Oxide, the stable build of the browser",
            ),
            (
                start_menu.join("Oxide (previous build).lnk"),
                "--previous-build",
                "Oxide, back on the build before the current one",
            ),
            (
                win::desktop_folder()?.join("Oxide.lnk"),
                "",
                "Oxide, the stable build of the browser",
            ),
        ];
        for (path, arguments, description) in entries {
            win::create_shortcut(&Shortcut {
                path: &path,
                target: &launcher,
                arguments,
                working_directory: &layout.stable(),
                description,
                app_user_model_id: &app_user_model_id,
            })?;
            shortcuts.push(path.display().to_string());
        }
    }
    // As the launcher does each time it starts; only the install at the default root is registered.
    let registered = !options.switch("--no-shortcuts") && registration::register_installed(&layout)?;
    let mut launched = None;
    if !options.switch("--no-launch") {
        launched = Some(win::start_detached(&launcher, &[], &layout.stable()).context("starting Oxide")?);
    }
    println!(
        "{}",
        json!({
            "id": manifest.id,
            "commit": manifest.commit,
            "launcher": launcher.display().to_string(),
            "shortcuts": shortcuts,
            "registeredAsBrowser": registered,
            "launchedPid": launched,
        })
    );
    Ok(())
}

fn verify(options: &Options) -> Result<()> {
    let layout = options.layout()?;
    let feed = LocalFeed::new(layout.feed());
    let id = match options.value("--id") {
        Some(id) => id.to_owned(),
        None => feed.latest_id()?.ok_or_else(|| Error::new("nothing is published"))?,
    };
    let (bytes, signature) = feed.read_release(&id)?;
    let manifest = manifest::verify(&bytes, &signature, &keys::trusted_keys()?)?;
    let (size, sha256) = files::sha256_file(&feed.package(&id))?;
    if size != manifest.package.size || sha256 != manifest.package.sha256 {
        fail!("release {id}'s package does not match its manifest");
    }
    println!(
        "{}",
        json!({ "id": id, "verified": true, "size": size, "sha256": sha256, "notes": manifest.notes })
    );
    Ok(())
}

fn status(options: &Options) -> Result<()> {
    let layout = options.layout()?;
    let value = json!({
        "root": layout.root().display().to_string(),
        "running": win::mutex_exists(&layout.mutex_name()),
        "current": install::read_current(&layout)?,
        "previous": install::read_previous(&layout)?,
        "skipped": install::read_skipped(&layout)?.skipped,
        "latestInFeed": LocalFeed::new(layout.feed()).latest_id().ok().flatten(),
        "status": files::read_json::<serde_json::Value>(&layout.status_file()).ok().flatten(),
    });
    println!("{}", serde_json::to_string_pretty(&value)?);
    Ok(())
}

fn roll_back(options: &Options) -> Result<()> {
    let layout = options.layout()?;
    refuse_while_running(&layout)?;
    let (left, returned) = install::roll_back(&layout)?;
    println!("{}", json!({ "left": left.id, "current": returned.id }));
    Ok(())
}
