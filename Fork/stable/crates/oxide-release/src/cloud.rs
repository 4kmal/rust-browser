//! The cloud feed's side of the release tool: uploading releases to the R2 bucket, and the tokens of the PCs that may
//! read it. Both go through a pinned wrangler, logged in to the Cloudflare account (`npx wrangler login`); the Worker
//! that serves the bucket only ever reads.

use base64::Engine;
use base64::engine::general_purpose::URL_SAFE_NO_PAD;
use oxide_core::feed::LocalFeed;
use oxide_core::layout::Layout;
use oxide_core::manifest::{MANIFEST_FILE_NAME, PACKAGE_FILE_NAME, SIGNATURE_FILE_NAME};
use oxide_core::{Context, Error, Result, fail, files};
use serde::{Deserialize, Serialize};
use serde_json::json;
use std::fs;
use std::io::Write;
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};

const WRANGLER: &str = "wrangler@4.151.3";

/// Runs wrangler with these arguments, giving `input` on its standard input.
fn wrangler(arguments: &[&str], input: Option<&str>) -> Result<String> {
    let mut command = Command::new("cmd.exe");
    command.args(["/d", "/c", "npx", "--yes", WRANGLER]).args(arguments);
    command.stdin(if input.is_some() { Stdio::piped() } else { Stdio::null() });
    command.stdout(Stdio::piped()).stderr(Stdio::piped());
    let mut child = command.spawn().context("starting wrangler (is Node.js installed?)")?;
    if let Some(input) = input {
        child.stdin.take().expect("piped").write_all(input.as_bytes())?;
    }
    let output = child.wait_with_output()?;
    let text = format!(
        "{}{}",
        String::from_utf8_lossy(&output.stdout),
        String::from_utf8_lossy(&output.stderr)
    );
    if !output.status.success() {
        let shown: Vec<&str> = text
            .lines()
            .filter(|line| !line.trim().is_empty())
            .rev()
            .take(12)
            .collect();
        fail!(
            "wrangler {} failed:\n{}",
            arguments.first().unwrap_or(&""),
            shown.into_iter().rev().collect::<Vec<_>>().join("\n")
        );
    }
    Ok(text)
}

fn bucket_of(config: &Path) -> Result<String> {
    let text = fs::read_to_string(config).context(format!("reading {}", config.display()))?;
    text.lines()
        .find_map(|line| {
            let (key, value) = line.split_once('=')?;
            (key.trim() == "bucket_name").then(|| value.trim().trim_matches('"').to_owned())
        })
        .ok_or_else(|| Error::new(format!("{} names no bucket_name", config.display())))
}

fn content_type(key: &str) -> &'static str {
    if key.ends_with(".json") {
        "application/json"
    } else if key.ends_with(".zip") {
        "application/zip"
    } else {
        "application/octet-stream"
    }
}

fn put(config: &Path, bucket: &str, key: &str, file: &Path) -> Result<()> {
    let config = config.to_string_lossy();
    let file = file.to_string_lossy();
    let object = format!("{bucket}/{key}");
    wrangler(
        &[
            "r2",
            "object",
            "put",
            &object,
            "--file",
            &file,
            "--content-type",
            content_type(key),
            "--remote",
            "--config",
            &config,
        ],
        None,
    )?;
    Ok(())
}

fn delete(config: &Path, bucket: &str, key: &str) -> Result<()> {
    let config = config.to_string_lossy();
    let object = format!("{bucket}/{key}");
    wrangler(
        &["r2", "object", "delete", &object, "--remote", "--config", &config],
        None,
    )?;
    Ok(())
}

/// What has been uploaded, so that the bucket can be pruned as the local feed is.
#[derive(Default, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
struct Uploaded {
    #[serde(default)]
    ids: Vec<String>,
}

/// Uploads a release of the local feed, then the indexes, in the order the local feed is written: the release's files,
/// `releases.json`, and `latest.json` last. Then removes releases the local feed no longer has.
pub fn publish_r2(layout: &Layout, id: Option<&str>, config: &Path) -> Result<()> {
    let feed = LocalFeed::new(layout.feed());
    let id = match id {
        Some(id) => id.to_owned(),
        None => feed
            .latest_id()?
            .ok_or_else(|| Error::new("nothing is published in the local feed"))?,
    };
    feed.read_release(&id)?;
    let bucket = bucket_of(config)?;
    let folder = feed.release_folder(&id);
    for name in [PACKAGE_FILE_NAME, MANIFEST_FILE_NAME, SIGNATURE_FILE_NAME] {
        put(config, &bucket, &format!("releases/{id}/{name}"), &folder.join(name))?;
    }
    put(config, &bucket, "releases.json", &feed.index_file())?;
    if feed.latest_id()?.as_deref() == Some(id.as_str()) {
        put(config, &bucket, "latest.json", &feed.latest_file())?;
    }

    let record_path = feed.folder().join("r2-published.json");
    let mut record: Uploaded = files::read_json(&record_path)?.unwrap_or_default();
    if !record.ids.contains(&id) {
        record.ids.push(id.clone());
    }
    let kept: Vec<String> = feed.index()?.releases.into_iter().map(|entry| entry.id).collect();
    let mut removed = Vec::new();
    for old in record.ids.clone() {
        if kept.contains(&old) {
            continue;
        }
        for name in [PACKAGE_FILE_NAME, MANIFEST_FILE_NAME, SIGNATURE_FILE_NAME] {
            delete(config, &bucket, &format!("releases/{old}/{name}"))?;
        }
        record.ids.retain(|candidate| candidate != &old);
        removed.push(old);
    }
    files::write_json_atomic(&record_path, &record)?;
    println!("{}", json!({ "id": id, "bucket": bucket, "removed": removed }));
    Ok(())
}

fn tokens_file() -> Result<PathBuf> {
    let profile = std::env::var_os("USERPROFILE").ok_or_else(|| Error::new("USERPROFILE is not set"))?;
    Ok(PathBuf::from(profile)
        .join(".oxide")
        .join("publish")
        .join("feed-tokens.txt"))
}

/// Issues a token for a PC (or revokes one), and gives the Worker the new list of token hashes. The list of hashes is
/// kept in `%USERPROFILE%\.oxide\publish\feed-tokens.txt`, as the Worker's secrets cannot be read back. A token itself
/// is never stored on this side: it is printed once, or, with `store_locally`, put straight into this PC's install
/// (`stable\cloud-feed.json`, encrypted with DPAPI) with the feed's address, before the Worker learns of it.
///
/// The operations dashboard (Fork/ops) checks installs' check-ins against the same list, so when its configuration
/// exists (`%USERPROFILE%\.oxide\publish\ops-wrangler.toml`) its Worker gets the list too.
pub fn feed_token(
    layout: &Layout,
    label: &str,
    revoke: bool,
    store_locally: bool,
    feed_url: Option<&str>,
    checkin_url: Option<&str>,
    config: &Path,
) -> Result<()> {
    if label.is_empty()
        || label.len() > 64
        || !label
            .bytes()
            .all(|byte| byte.is_ascii_alphanumeric() || b"._-".contains(&byte))
    {
        fail!("a label has letters, digits, dots, dashes and underscores only");
    }
    if store_locally && feed_url.is_none() {
        fail!("--store-locally needs --feed-url, the Worker's address");
    }
    let path = tokens_file()?;
    let text = files::read_if_exists(&path)?
        .map(|bytes| String::from_utf8_lossy(&bytes).into_owned())
        .unwrap_or_default();
    let mut entries: Vec<(String, String)> = text
        .split([',', '\n'])
        .filter_map(|entry| {
            entry
                .trim()
                .split_once('=')
                .map(|(label, hash)| (label.to_owned(), hash.to_owned()))
        })
        .filter(|(existing, _)| existing != label)
        .collect();

    let mut token = None;
    if !revoke {
        let mut bytes = [0u8; 32];
        getrandom::fill(&mut bytes).map_err(|error| Error::new(format!("no random numbers: {error}")))?;
        let new_token = URL_SAFE_NO_PAD.encode(bytes);
        entries.push((label.to_owned(), files::sha256_bytes(new_token.as_bytes())));
        token = Some(new_token);
    }
    // Kept before the Worker learns of it, so that a token the Worker accepts is never lost.
    match (&token, store_locally) {
        (Some(token), true) => oxide_core::cloud::save(layout, feed_url.expect("checked above"), token, checkin_url)?,
        (None, true) => oxide_core::cloud::remove(layout)?,
        _ => {}
    }
    let list = entries
        .iter()
        .map(|(label, hash)| format!("{label}={hash}"))
        .collect::<Vec<_>>()
        .join(",");
    let config_text = config.to_string_lossy();
    wrangler(&["secret", "put", "FEED_TOKENS", "--config", &config_text], Some(&list))?;
    files::write_atomic(&path, format!("{}\n", list.replace(',', "\n")).as_bytes())?;
    let ops_config = path.with_file_name("ops-wrangler.toml");
    if ops_config.exists() {
        let ops_text = ops_config.to_string_lossy();
        wrangler(&["secret", "put", "FEED_TOKENS", "--config", &ops_text], Some(&list))?;
    }

    let stored = oxide_core::cloud::settings_file(layout).display().to_string();
    match (token, store_locally) {
        (Some(_), true) => println!("{}", json!({ "label": label, "stored": stored, "pcs": entries.len() })),
        (Some(token), false) => println!("{}", json!({ "label": label, "token": token, "pcs": entries.len() })),
        (None, _) => println!("{}", json!({ "label": label, "revoked": true, "pcs": entries.len() })),
    }
    Ok(())
}
