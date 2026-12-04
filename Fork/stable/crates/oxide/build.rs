//! Gives Oxide.exe its icon and version information, compiled from a resource script with the Windows SDK's rc.exe
//! or LLVM's llvm-rc. Without either, the program builds without them and says so.

use std::env;
use std::fs;
use std::path::{Path, PathBuf};
use std::process::Command;

fn resource_compiler() -> Option<PathBuf> {
    if let Some(path) = env::var_os("RC_COMPILER") {
        return Some(PathBuf::from(path));
    }
    if let Ok(output) = Command::new("where").arg("rc.exe").output()
        && output.status.success()
        && let Some(line) = String::from_utf8_lossy(&output.stdout).lines().next()
    {
        return Some(PathBuf::from(line.trim()));
    }
    let kits = Path::new(r"C:\Program Files (x86)\Windows Kits\10\bin");
    if let Ok(entries) = fs::read_dir(kits) {
        let mut versions: Vec<PathBuf> = entries
            .flatten()
            .map(|entry| entry.path().join("x64").join("rc.exe"))
            .filter(|path| path.is_file())
            .collect();
        versions.sort();
        if let Some(newest) = versions.pop() {
            return Some(newest);
        }
    }
    let llvm = Path::new(r"C:\Program Files\LLVM\bin\llvm-rc.exe");
    llvm.is_file().then(|| llvm.to_path_buf())
}

fn main() {
    let manifest_dir = PathBuf::from(env::var("CARGO_MANIFEST_DIR").unwrap());
    let stable = manifest_dir.join("..").join("..");
    let icon = stable.join("assets").join("oxide.ico");
    let version_file = stable.join("VERSION");
    println!("cargo:rerun-if-changed={}", icon.display());
    println!("cargo:rerun-if-changed={}", version_file.display());
    println!("cargo:rerun-if-env-changed=RC_COMPILER");

    if env::var("CARGO_CFG_TARGET_OS").as_deref() != Ok("windows") {
        return;
    }
    let version = fs::read_to_string(&version_file).unwrap_or_else(|_| "0.0.0".into());
    let version = version.trim();
    let mut numbers: Vec<u16> = version.split('.').map(|part| part.parse().unwrap_or(0)).collect();
    numbers.resize(4, 0);
    let numeric = numbers.iter().map(u16::to_string).collect::<Vec<_>>().join(",");

    let out_dir = PathBuf::from(env::var("OUT_DIR").unwrap());
    let icon_line = if icon.is_file() {
        let path = icon.canonicalize().unwrap().display().to_string();
        let path = path.strip_prefix(r"\\?\").unwrap_or(&path).replace('\\', "\\\\");
        format!("1 ICON \"{path}\"\n")
    } else {
        println!("cargo:warning=Oxide.exe has no icon: {} is missing", icon.display());
        String::new()
    };
    let script = format!(
        r#"{icon_line}
1 VERSIONINFO
FILEVERSION {numeric}
PRODUCTVERSION {numeric}
FILEOS 0x40004
FILETYPE 0x1
BEGIN
  BLOCK "StringFileInfo"
  BEGIN
    BLOCK "040904B0"
    BEGIN
      VALUE "FileDescription", "Oxide"
      VALUE "FileVersion", "{version}"
      VALUE "InternalName", "Oxide"
      VALUE "LegalCopyright", "BSD-2-Clause. Built on the Ladybird browser."
      VALUE "OriginalFilename", "Oxide.exe"
      VALUE "ProductName", "Oxide"
      VALUE "ProductVersion", "{version}"
    END
  END
  BLOCK "VarFileInfo"
  BEGIN
    VALUE "Translation", 0x409, 1200
  END
END
"#
    );
    let script_path = out_dir.join("oxide.rc");
    let resource_path = out_dir.join("oxide.res");
    fs::write(&script_path, script).unwrap();

    let Some(compiler) = resource_compiler() else {
        println!("cargo:warning=Oxide.exe has no icon or version information: neither rc.exe nor llvm-rc was found");
        return;
    };
    let status = Command::new(&compiler)
        .arg("/nologo")
        .arg("/fo")
        .arg(&resource_path)
        .arg(&script_path)
        .status()
        .unwrap_or_else(|error| panic!("running {}: {error}", compiler.display()));
    assert!(
        status.success(),
        "{} failed on {}",
        compiler.display(),
        script_path.display()
    );
    println!("cargo:rustc-link-arg-bin=Oxide={}", resource_path.display());
}
