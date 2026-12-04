//! Lowercase hexadecimal, the form hashes and commits take in manifests.

pub fn encode(bytes: &[u8]) -> String {
    const DIGITS: &[u8; 16] = b"0123456789abcdef";
    let mut text = String::with_capacity(bytes.len() * 2);
    for byte in bytes {
        text.push(DIGITS[usize::from(byte >> 4)] as char);
        text.push(DIGITS[usize::from(byte & 0xf)] as char);
    }
    text
}

/// Whether the text is only lowercase hexadecimal digits, and as long as given.
pub fn is_lowercase_hex(text: &str, length: std::ops::RangeInclusive<usize>) -> bool {
    length.contains(&text.len())
        && text
            .bytes()
            .all(|byte| byte.is_ascii_digit() || (b'a'..=b'f').contains(&byte))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn encodes_lowercase() {
        assert_eq!(encode(&[0x00, 0x7f, 0xab, 0xff]), "007fabff");
    }

    #[test]
    fn checks_digits_and_length() {
        assert!(is_lowercase_hex("0123abcd", 8..=8));
        assert!(!is_lowercase_hex("0123ABCD", 8..=8));
        assert!(!is_lowercase_hex("0123abc", 8..=8));
        assert!(!is_lowercase_hex("0123abcg", 8..=8));
    }
}
