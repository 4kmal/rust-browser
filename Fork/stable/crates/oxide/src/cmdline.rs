//! Command lines as Windows programs built with the Microsoft C runtime split them back into arguments.

use std::ffi::OsStr;
use std::os::windows::ffi::OsStrExt;
use std::path::Path;

fn push_quoted(line: &mut Vec<u16>, argument: &OsStr) {
    let units: Vec<u16> = argument.encode_wide().collect();
    let needs_quotes = units.is_empty()
        || units.iter().any(|&unit| {
            unit == u16::from(b' ') || unit == u16::from(b'\t') || unit == u16::from(b'"') || unit == u16::from(b'\n')
        });
    if !needs_quotes {
        line.extend_from_slice(&units);
        return;
    }
    line.push(u16::from(b'"'));
    let mut backslashes = 0;
    for &unit in &units {
        if unit == u16::from(b'\\') {
            backslashes += 1;
            continue;
        }
        if unit == u16::from(b'"') {
            // Each backslash before a quote is doubled, and the quote itself escaped.
            line.extend(std::iter::repeat_n(u16::from(b'\\'), backslashes * 2 + 1));
        } else {
            line.extend(std::iter::repeat_n(u16::from(b'\\'), backslashes));
        }
        backslashes = 0;
        line.push(unit);
    }
    // Backslashes before the closing quote are doubled, so that it stays a closing quote.
    line.extend(std::iter::repeat_n(u16::from(b'\\'), backslashes * 2));
    line.push(u16::from(b'"'));
}

/// The command line for the program and its arguments, ending in a null.
pub fn build(program: &Path, arguments: &[impl AsRef<OsStr>]) -> Vec<u16> {
    let mut line = Vec::new();
    push_quoted(&mut line, program.as_os_str());
    for argument in arguments {
        line.push(u16::from(b' '));
        push_quoted(&mut line, argument.as_ref());
    }
    line.push(0);
    line
}

#[cfg(test)]
mod tests {
    use super::*;

    fn text(program: &str, arguments: &[&str]) -> String {
        let line = build(Path::new(program), arguments);
        String::from_utf16(&line[..line.len() - 1]).unwrap()
    }

    #[test]
    fn quotes_only_what_needs_it() {
        assert_eq!(
            text(r"C:\a b\ladybird.exe", &["--profile-path", r"C:\Users\x\Oxide\profile"]),
            r#""C:\a b\ladybird.exe" --profile-path C:\Users\x\Oxide\profile"#
        );
        assert_eq!(
            text("x.exe", &["", "a b", r#"say "hi""#, r"ends\", r"ends with space\ "]),
            r#"x.exe "" "a b" "say \"hi\"" ends\ "ends with space\ ""#
        );
        assert_eq!(text("x.exe", &[r"trailing\ slash\"]), r#"x.exe "trailing\ slash\\""#);
    }
}
