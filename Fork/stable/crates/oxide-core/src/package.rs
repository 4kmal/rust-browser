//! A release's package: one zip with what the browser needs at run time and nothing else.
//!
//! ```text
//! bin\                 ladybird.exe, its helper processes, oxide-embed.exe, their DLLs, Qt's plugins, cacert.pem
//! share\Lagom\         the browser's resources (found at <exe folder>\..\share\Lagom)
//! share\Oxide\         the stable app's window icons
//! launcher\Oxide.exe   the launcher this release came with
//! licenses\            the licences of Ladybird and of the libraries it ships with
//! ```

use crate::{Context, Result, fail, files};
use std::collections::BTreeMap;
use std::fs::{self, File};
use std::io::{self, BufWriter, Read, Seek, Write};
use std::path::{Component, Path, PathBuf};
use zip::write::SimpleFileOptions;
use zip::{CompressionMethod, ZipArchive, ZipWriter};

/// The helper processes the browser starts, as `ladybird-<name>.exe` beside it.
pub const HELPERS: [&str; 10] = [
    "audio", "camera", "gpu", "image", "media", "net", "probe", "render", "video", "webrtc",
];

/// The program that draws pages for another program, such as EXEPERT Desktop, which looks for it by this name in the
/// release that is installed. It runs on the browser's helper processes and libraries.
pub const EMBED_HELPER: &str = "oxide-embed.exe";

/// Qt's plugin folders beside the browser.
pub const QT_PLUGIN_FOLDERS: [&str; 7] = [
    "generic",
    "imageformats",
    "networkinformation",
    "platforms",
    "position",
    "styles",
    "tls",
];

/// Libraries of the build that only tests use.
pub const LIBRARIES_LEFT_OUT: [&str; 1] = ["lagom-test.dll"];

/// What a package is made of, besides the browser's build folder.
pub struct PackSpec {
    /// The browser's build folder, such as `Build\release`, with `bin\` and `share\Lagom\`.
    pub build: PathBuf,
    pub launcher: PathBuf,
    pub ca_bundle: PathBuf,
    /// Files for `share\Oxide\`.
    pub icons: Vec<PathBuf>,
    /// `(name in licenses\, source)`.
    pub licenses: Vec<(String, PathBuf)>,
}

/// The files of a package: the name in the zip, and where it comes from.
pub type Contents = BTreeMap<String, PathBuf>;

fn file_name(path: &Path) -> String {
    path.file_name()
        .map(|name| name.to_string_lossy().into_owned())
        .unwrap_or_default()
}

fn is_debug_or_link_file(name: &str) -> bool {
    let lower = name.to_ascii_lowercase();
    [".pdb", ".ilk", ".exp", ".lib"]
        .iter()
        .any(|extension| lower.ends_with(extension))
}

fn add_tree(contents: &mut Contents, folder: &Path, prefix: &str) -> Result<()> {
    let mut entries: Vec<_> = fs::read_dir(folder)
        .context(format!("reading {}", folder.display()))?
        .collect::<io::Result<_>>()?;
    entries.sort_by_key(|entry| entry.file_name());
    for entry in entries {
        let name = entry.file_name().to_string_lossy().into_owned();
        let path = entry.path();
        if entry.file_type()?.is_dir() {
            add_tree(contents, &path, &format!("{prefix}{name}/"))?;
        } else if !is_debug_or_link_file(&name) {
            contents.insert(format!("{prefix}{name}"), path);
        }
    }
    Ok(())
}

/// Lists what goes into the package, by allow-list: a file the build gains does not ship until it is named here.
pub fn collect(spec: &PackSpec) -> Result<Contents> {
    let bin = spec.build.join("bin");
    let mut contents = Contents::new();
    let mut require = |name: String, path: PathBuf| -> Result<()> {
        if !path.is_file() {
            fail!("{} is missing", path.display());
        }
        contents.insert(name, path);
        Ok(())
    };

    require("bin/ladybird.exe".into(), bin.join("ladybird.exe"))?;
    for helper in HELPERS {
        let name = format!("ladybird-{helper}.exe");
        require(format!("bin/{name}"), bin.join(&name))?;
    }
    require(format!("bin/{EMBED_HELPER}"), bin.join(EMBED_HELPER))?;
    require("bin/cacert.pem".into(), spec.ca_bundle.clone())?;
    require("launcher/Oxide.exe".into(), spec.launcher.clone())?;
    for icon in &spec.icons {
        require(format!("share/Oxide/{}", file_name(icon)), icon.clone())?;
    }
    for (name, source) in &spec.licenses {
        require(format!("licenses/{name}"), source.clone())?;
    }

    for entry in fs::read_dir(&bin).context(format!("reading {}", bin.display()))? {
        let entry = entry?;
        let name = entry.file_name().to_string_lossy().into_owned();
        if entry.file_type()?.is_file()
            && name.to_ascii_lowercase().ends_with(".dll")
            && !LIBRARIES_LEFT_OUT
                .iter()
                .any(|left_out| left_out.eq_ignore_ascii_case(&name))
        {
            contents.insert(format!("bin/{name}"), entry.path());
        }
    }
    for folder in QT_PLUGIN_FOLDERS {
        let path = bin.join(folder);
        if !path.is_dir() {
            fail!("{} is missing", path.display());
        }
        add_tree(&mut contents, &path, &format!("bin/{folder}/"))?;
    }
    let resources = spec.build.join("share").join("Lagom");
    if !resources.join("themes").join("Default.ini").is_file() {
        fail!("{} does not hold the browser's resources", resources.display());
    }
    add_tree(&mut contents, &resources, "share/Lagom/")?;
    Ok(contents)
}

pub struct PackSummary {
    pub files: usize,
    pub unpacked_size: u64,
    pub size: u64,
    pub sha256: String,
}

/// Writes the zip, in name order and with fixed timestamps, so that the same files make the same package.
pub fn write(contents: &Contents, output: &Path) -> Result<PackSummary> {
    let temporary = files::temporary_sibling(output);
    let result = (|| -> Result<u64> {
        let mut zip = ZipWriter::new(BufWriter::new(File::create(&temporary)?));
        let options = SimpleFileOptions::default()
            .compression_method(CompressionMethod::Deflated)
            .unix_permissions(0o644);
        let mut unpacked_size = 0u64;
        for (name, source) in contents {
            zip.start_file(name.as_str(), options)?;
            let mut input = File::open(source).context(format!("opening {}", source.display()))?;
            unpacked_size += io::copy(&mut input, &mut zip).context(format!("packing {}", source.display()))?;
        }
        zip.finish()?.flush()?;
        Ok(unpacked_size)
    })();
    let unpacked_size = match result {
        Ok(size) => size,
        Err(error) => {
            let _ = fs::remove_file(&temporary);
            return Err(error);
        }
    };
    files::rename_with_retries(&temporary, output).context(format!("writing {}", output.display()))?;
    let (size, sha256) = files::sha256_file(output)?;
    Ok(PackSummary {
        files: contents.len(),
        unpacked_size,
        size,
        sha256,
    })
}

/// Limits that a package must stay within, whatever its signed manifest says.
pub struct UnpackLimits {
    pub maximum_files: usize,
    pub maximum_unpacked_size: u64,
}

impl Default for UnpackLimits {
    fn default() -> Self {
        Self {
            maximum_files: 20_000,
            maximum_unpacked_size: 4 << 30,
        }
    }
}

const RESERVED_NAMES: [&str; 22] = [
    "con", "prn", "aux", "nul", "com1", "com2", "com3", "com4", "com5", "com6", "com7", "com8", "com9", "lpt1", "lpt2",
    "lpt3", "lpt4", "lpt5", "lpt6", "lpt7", "lpt8", "lpt9",
];

/// The relative path a zip entry name stands for, or `None` for a name that could reach outside the folder it is
/// unpacked into, or that Windows would read as something other than a plain file name.
pub fn safe_relative_path(name: &str) -> Option<PathBuf> {
    if name.is_empty() || name.len() > 400 || name.starts_with('/') || name.contains(['\\', ':', '\0']) {
        return None;
    }
    let mut path = PathBuf::new();
    for part in name.trim_end_matches('/').split('/') {
        let stem = part.split('.').next().unwrap_or_default().to_ascii_lowercase();
        if part.is_empty()
            || part == "."
            || part == ".."
            || part.ends_with(['.', ' '])
            || part
                .chars()
                .any(|character| character.is_control() || "<>\"|?*".contains(character))
            || RESERVED_NAMES.contains(&stem.as_str())
        {
            return None;
        }
        path.push(part);
    }
    path.components()
        .all(|component| matches!(component, Component::Normal(_)))
        .then_some(path)
}

/// Unpacks into `destination`, which must not exist yet. Refuses the whole package at the first entry that is not a
/// plain file or folder with a safe name, or once it would hold too many files or bytes.
pub fn unpack(package: &Path, destination: &Path, limits: &UnpackLimits) -> Result<u64> {
    let file = File::open(package).context(format!("opening {}", package.display()))?;
    unpack_from(file, destination, limits).context(format!("unpacking {}", package.display()))
}

pub fn unpack_from(reader: impl Read + Seek, destination: &Path, limits: &UnpackLimits) -> Result<u64> {
    let mut archive = ZipArchive::new(reader)?;
    if archive.len() > limits.maximum_files {
        fail!(
            "the package has {} entries, more than the {} allowed",
            archive.len(),
            limits.maximum_files
        );
    }
    fs::create_dir(destination).context(format!("creating {}", destination.display()))?;
    let mut unpacked_size = 0u64;
    for index in 0..archive.len() {
        let mut entry = archive.by_index(index)?;
        let name = entry.name()?.into_owned();
        let Some(relative) = safe_relative_path(&name) else {
            fail!("the package has an entry with an unsafe name: {name:?}");
        };
        if entry.enclosed_name().is_none() || entry.is_symlink() {
            fail!("the package has an entry that is not a plain file or folder: {name:?}");
        }
        let target = destination.join(&relative);
        if entry.is_dir() {
            fs::create_dir_all(&target)?;
            continue;
        }
        if let Some(parent) = target.parent() {
            fs::create_dir_all(parent)?;
        }
        let mut output = File::create_new(&target).context(format!("creating {}", target.display()))?;
        let allowance = limits.maximum_unpacked_size.saturating_sub(unpacked_size);
        let copied = io::copy(&mut (&mut entry).take(allowance + 1), &mut output)?;
        unpacked_size += copied;
        if copied > allowance {
            fail!(
                "the package unpacks to more than the {} bytes allowed",
                limits.maximum_unpacked_size
            );
        }
    }
    Ok(unpacked_size)
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::io::Cursor;

    fn scratch(name: &str) -> PathBuf {
        let path = std::env::temp_dir().join(format!("oxide-core-test-{name}-{}", files::random_suffix()));
        fs::create_dir_all(&path).unwrap();
        path
    }

    fn zip_with(entries: &[(&str, &[u8])]) -> Vec<u8> {
        let mut zip = ZipWriter::new(Cursor::new(Vec::new()));
        for (name, bytes) in entries {
            zip.start_file(*name, SimpleFileOptions::default()).unwrap();
            zip.write_all(bytes).unwrap();
        }
        zip.finish().unwrap().into_inner()
    }

    #[test]
    fn names_that_escape_or_confuse_windows_are_refused() {
        assert_eq!(
            safe_relative_path("bin/ladybird.exe"),
            Some(PathBuf::from("bin").join("ladybird.exe"))
        );
        assert_eq!(
            safe_relative_path("share/Lagom/"),
            Some(PathBuf::from("share").join("Lagom"))
        );
        for name in [
            "",
            "../evil.exe",
            "bin/../../evil.exe",
            "/abs.exe",
            "C:/abs.exe",
            "bin\\evil.exe",
            "bin//x",
            "./x",
            "bin/CON",
            "bin/nul.txt",
            "bin/trailing.",
            "bin/trailing ",
            "bin/a:b",
            "bin/x?y",
        ] {
            assert_eq!(safe_relative_path(name), None, "{name:?} must be refused");
        }
    }

    #[test]
    fn unpacks_plain_packages() {
        let folder = scratch("unpack");
        let bytes = zip_with(&[("bin/ladybird.exe", b"exe"), ("share/Lagom/themes/Default.ini", b"[x]")]);
        let destination = folder.join("out");
        let size = unpack_from(Cursor::new(bytes), &destination, &UnpackLimits::default()).unwrap();
        assert_eq!(size, 6);
        assert_eq!(fs::read(destination.join("bin").join("ladybird.exe")).unwrap(), b"exe");
        fs::remove_dir_all(folder).unwrap();
    }

    #[test]
    fn refuses_traversal_and_oversized_packages() {
        let folder = scratch("refuse");
        let bytes = zip_with(&[("bin/ok.dll", b"ok"), ("../escaped.dll", b"bad")]);
        assert!(unpack_from(Cursor::new(bytes), &folder.join("a"), &UnpackLimits::default()).is_err());
        assert!(!folder.join("escaped.dll").exists());

        let bytes = zip_with(&[("big.bin", &[7u8; 100])]);
        let limits = UnpackLimits {
            maximum_files: 10,
            maximum_unpacked_size: 99,
        };
        assert!(unpack_from(Cursor::new(bytes.clone()), &folder.join("b"), &limits).is_err());
        let limits = UnpackLimits {
            maximum_files: 10,
            maximum_unpacked_size: 100,
        };
        assert!(unpack_from(Cursor::new(bytes), &folder.join("c"), &limits).is_ok());

        let bytes = zip_with(&[("a", b"1"), ("b", b"2")]);
        let limits = UnpackLimits {
            maximum_files: 1,
            maximum_unpacked_size: 100,
        };
        assert!(unpack_from(Cursor::new(bytes), &folder.join("d"), &limits).is_err());
        fs::remove_dir_all(folder).unwrap();
    }

    #[test]
    fn packs_by_allow_list() {
        let folder = scratch("pack");
        let build = folder.join("build");
        let bin = build.join("bin");
        fs::create_dir_all(&bin).unwrap();
        for name in [
            "ladybird.exe",
            EMBED_HELPER,
            "Qt6Core.dll",
            "lagom-test.dll",
            "ladybird.pdb",
            "test-web.exe",
            "TestCompositor.exe",
        ] {
            fs::write(bin.join(name), name).unwrap();
        }
        for helper in HELPERS {
            fs::write(bin.join(format!("ladybird-{helper}.exe")), helper).unwrap();
        }
        for plugin in QT_PLUGIN_FOLDERS {
            fs::create_dir_all(bin.join(plugin)).unwrap();
            fs::write(bin.join(plugin).join("plugin.dll"), plugin).unwrap();
            fs::write(bin.join(plugin).join("plugin.pdb"), plugin).unwrap();
        }
        let themes = build.join("share").join("Lagom").join("themes");
        fs::create_dir_all(&themes).unwrap();
        fs::write(themes.join("Default.ini"), "[x]").unwrap();
        let launcher = folder.join("Oxide.exe");
        let ca_bundle = folder.join("cacert.pem");
        let icon = folder.join("oxide.png");
        let license = folder.join("LICENSE");
        for path in [&launcher, &ca_bundle, &icon, &license] {
            fs::write(path, "x").unwrap();
        }
        let spec = PackSpec {
            build,
            launcher,
            ca_bundle,
            icons: vec![icon],
            licenses: vec![("Ladybird.txt".into(), license)],
        };
        let contents = collect(&spec).unwrap();
        let names: Vec<&str> = contents.keys().map(String::as_str).collect();
        assert!(names.contains(&"bin/ladybird.exe"));
        assert!(names.contains(&"bin/oxide-embed.exe"));
        assert!(names.contains(&"bin/Qt6Core.dll"));
        assert!(names.contains(&"bin/platforms/plugin.dll"));
        assert!(names.contains(&"bin/cacert.pem"));
        assert!(names.contains(&"launcher/Oxide.exe"));
        assert!(names.contains(&"share/Lagom/themes/Default.ini"));
        assert!(names.contains(&"share/Oxide/oxide.png"));
        assert!(names.contains(&"licenses/Ladybird.txt"));
        for left_out in [
            "bin/lagom-test.dll",
            "bin/ladybird.pdb",
            "bin/test-web.exe",
            "bin/TestCompositor.exe",
            "bin/platforms/plugin.pdb",
        ] {
            assert!(!names.contains(&left_out), "{left_out} must be left out");
        }

        let package = folder.join("oxide.zip");
        let summary = write(&contents, &package).unwrap();
        assert_eq!(summary.files, contents.len());
        let again = write(&contents, &folder.join("again.zip")).unwrap();
        assert_eq!(
            summary.sha256, again.sha256,
            "the same files must make the same package"
        );
        unpack(&package, &folder.join("unpacked"), &UnpackLimits::default()).unwrap();
        assert!(
            folder
                .join("unpacked")
                .join("bin")
                .join("platforms")
                .join("plugin.dll")
                .is_file()
        );
        fs::remove_dir_all(folder).unwrap();
    }
}
