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

fn is_blank(unit: u16) -> bool {
    unit == u16::from(b' ') || unit == u16::from(b'\t')
}

/// When the first argument of the command line is `switch`, everything after it, as one argument: how Windows starts
/// Oxide for a link or a page (oxide_core::registration). Only blanks at either end, and quotes around all of it, are
/// taken off. None without the switch; an empty argument without anything after it.
pub fn rest_after(command_line: &[u16], switch: &str) -> Option<Vec<u16>> {
    // The program comes first: in quotes, or up to the first blank, as the C runtime reads it.
    let program_end = if command_line.first() == Some(&u16::from(b'"')) {
        command_line[1..]
            .iter()
            .position(|&unit| unit == u16::from(b'"'))
            .map_or(command_line.len(), |end| end + 2)
    } else {
        command_line
            .iter()
            .position(|&unit| is_blank(unit))
            .unwrap_or(command_line.len())
    };
    let mut rest = &command_line[program_end..];
    while rest.first().is_some_and(|&unit| is_blank(unit)) {
        rest = &rest[1..];
    }
    let switch: Vec<u16> = switch.encode_utf16().collect();
    let after = rest.strip_prefix(switch.as_slice())?;
    if after.first().is_some_and(|&unit| !is_blank(unit)) {
        return None;
    }
    let mut argument = after;
    while argument.first().is_some_and(|&unit| is_blank(unit)) {
        argument = &argument[1..];
    }
    while argument.last().is_some_and(|&unit| is_blank(unit) || unit == 0) {
        argument = &argument[..argument.len() - 1];
    }
    let quote = u16::from(b'"');
    if argument.len() >= 2 && argument[0] == quote && argument[argument.len() - 1] == quote {
        argument = &argument[1..argument.len() - 1];
    }
    Some(argument.to_vec())
}

#[cfg(test)]
mod tests {
    use super::*;

    fn rest(line: &str) -> Option<String> {
        let units: Vec<u16> = line.encode_utf16().collect();
        rest_after(&units, "--single-argument").map(|argument| String::from_utf16(&argument).unwrap())
    }

    #[test]
    fn takes_everything_after_the_switch_as_one_argument() {
        assert_eq!(
            rest(r#""C:\a b\Oxide.exe" --single-argument https://example.org/?q="x" --profile-path C:\evil"#)
                .as_deref(),
            Some(r#"https://example.org/?q="x" --profile-path C:\evil"#)
        );
        assert_eq!(
            rest(r#"Oxide.exe --single-argument "C:\My pages\a.html""#).as_deref(),
            Some(r"C:\My pages\a.html")
        );
        assert_eq!(
            rest("Oxide.exe   --single-argument\thttps://a/  ").as_deref(),
            Some("https://a/")
        );
        assert_eq!(rest("Oxide.exe --single-argument").as_deref(), Some(""));
    }

    #[test]
    fn needs_the_switch_first_and_whole() {
        assert_eq!(rest("Oxide.exe https://a/ --single-argument https://b/"), None);
        assert_eq!(rest("Oxide.exe --single-argumentx https://a/"), None);
        assert_eq!(rest(r#""C:\--single-argument\Oxide.exe" https://a/"#), None);
        assert_eq!(rest("Oxide.exe"), None);
    }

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
