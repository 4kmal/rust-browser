//! UTC times as manifests write them, without a calendar library.

use std::time::{Duration, SystemTime, UNIX_EPOCH};

/// The UTC date and time of a moment: year, month, day, hour, minute, second.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Utc {
    pub year: i64,
    pub month: u32,
    pub day: u32,
    pub hour: u32,
    pub minute: u32,
    pub second: u32,
}

impl Utc {
    pub fn from_system_time(time: SystemTime) -> Self {
        let seconds = match time.duration_since(UNIX_EPOCH) {
            Ok(duration) => duration.as_secs() as i64,
            Err(error) => -(error.duration().as_secs() as i64),
        };
        Self::from_unix_seconds(seconds)
    }

    pub fn from_unix_seconds(seconds: i64) -> Self {
        let days = seconds.div_euclid(86_400);
        let second_of_day = seconds.rem_euclid(86_400) as u32;
        let (year, month, day) = civil_from_days(days);
        Self {
            year,
            month,
            day,
            hour: second_of_day / 3600,
            minute: second_of_day % 3600 / 60,
            second: second_of_day % 60,
        }
    }

    /// `2026-12-04T09:30:05Z`
    pub fn rfc3339(&self) -> String {
        format!(
            "{:04}-{:02}-{:02}T{:02}:{:02}:{:02}Z",
            self.year, self.month, self.day, self.hour, self.minute, self.second
        )
    }

    /// `20261204-093005`, the first part of a release id.
    pub fn compact(&self) -> String {
        format!(
            "{:04}{:02}{:02}-{:02}{:02}{:02}",
            self.year, self.month, self.day, self.hour, self.minute, self.second
        )
    }
}

pub fn now() -> Utc {
    Utc::from_system_time(SystemTime::now())
}

pub fn now_rfc3339() -> String {
    now().rfc3339()
}

/// Whether the text has exactly the form `YYYY-MM-DDTHH:MM:SSZ`, with a valid month, day and time of day.
pub fn is_rfc3339_utc(text: &str) -> bool {
    let bytes = text.as_bytes();
    if bytes.len() != 20 {
        return false;
    }
    let digits_at = |positions: &[usize]| positions.iter().all(|&position| bytes[position].is_ascii_digit());
    if !digits_at(&[0, 1, 2, 3, 5, 6, 8, 9, 11, 12, 14, 15, 17, 18])
        || bytes[4] != b'-'
        || bytes[7] != b'-'
        || bytes[10] != b'T'
        || bytes[13] != b':'
        || bytes[16] != b':'
        || bytes[19] != b'Z'
    {
        return false;
    }
    let number = |range: std::ops::Range<usize>| text[range].parse::<u32>().unwrap_or(u32::MAX);
    (1..=12).contains(&number(5..7))
        && (1..=31).contains(&number(8..10))
        && number(11..13) < 24
        && number(14..16) < 60
        && number(17..19) < 61
}

pub fn seconds(count: u64) -> Duration {
    Duration::from_secs(count)
}

// Howard Hinnant's days_from_civil, inverted: the proleptic Gregorian date of a day counted from 1970-01-01.
fn civil_from_days(days: i64) -> (i64, u32, u32) {
    let z = days + 719_468;
    let era = z.div_euclid(146_097);
    let day_of_era = z.rem_euclid(146_097);
    let year_of_era = (day_of_era - day_of_era / 1460 + day_of_era / 36_524 - day_of_era / 146_096) / 365;
    let day_of_year = day_of_era - (365 * year_of_era + year_of_era / 4 - year_of_era / 100);
    let month_index = (5 * day_of_year + 2) / 153;
    let day = (day_of_year - (153 * month_index + 2) / 5 + 1) as u32;
    let month = if month_index < 10 {
        month_index + 3
    } else {
        month_index - 9
    } as u32;
    let year = year_of_era + era * 400 + i64::from(month <= 2);
    (year, month, day)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn formats_known_moments() {
        assert_eq!(Utc::from_unix_seconds(0).rfc3339(), "1970-01-01T00:00:00Z");
        // 2000-02-29 was a leap day; 2026-12-04 09:30:05 is a plain one.
        assert_eq!(Utc::from_unix_seconds(951_782_400).rfc3339(), "2000-02-29T00:00:00Z");
        assert_eq!(Utc::from_unix_seconds(1_796_376_605).rfc3339(), "2026-12-04T09:30:05Z");
        assert_eq!(Utc::from_unix_seconds(1_796_376_605).compact(), "20261204-093005");
        assert_eq!(Utc::from_unix_seconds(-1).rfc3339(), "1969-12-31T23:59:59Z");
    }

    #[test]
    fn recognises_the_manifest_form_only() {
        assert!(is_rfc3339_utc("2026-12-04T09:30:05Z"));
        assert!(!is_rfc3339_utc("2026-12-04 09:30:05Z"));
        assert!(!is_rfc3339_utc("2026-13-04T09:30:05Z"));
        assert!(!is_rfc3339_utc("2026-12-04T24:30:05Z"));
        assert!(!is_rfc3339_utc("2026-12-04T09:30:05+00:00"));
    }
}
