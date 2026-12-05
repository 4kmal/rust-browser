/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

//! One period of a periodic wave as tables of samples, which an oscillator reads instead of adding up the partials of
//! the wave for every sample that it makes.
//!
//! A wave with an edge in it has partials without end, and those above half the sample rate have to be left out, or
//! they come back as tones that are not in the wave. How many partials fit under that limit depends on the fundamental,
//! so there are several tables, each with fewer partials than the one before it, three to an octave. An oscillator
//! reads the two that suit its frequency and blends them. Chromium and WebKit do the same.

// NB: The functions of ak::math give the same tables, and so the same samples, on every platform.
use ak::math;
use std::collections::HashMap;
use std::sync::{Arc, Mutex, OnceLock};

use super::fft::{FFT, FFTDirection};
use super::node_message::OscillatorType;

const TABLES_PER_OCTAVE: usize = 3;
const PI: f64 = std::f64::consts::PI;

/// The tables of one wave for one size of table.
pub struct WaveTables {
    /// One period each, of `table_size` samples. The first has the most partials.
    tables: Vec<Box<[f32]>>,
    /// A power of two.
    table_size: usize,
}

/// The two tables that an oscillator of one frequency reads, and how much of the second.
#[derive(Clone, Copy, Default, PartialEq, Debug)]
pub struct TableChoice {
    pub first: usize,
    pub second: usize,
    pub share_of_second: f32,
}

/// The size of table for a sample rate: at a higher rate more partials fit under half of it.
pub fn table_size_for_sample_rate(sample_rate: f64) -> usize {
    if sample_rate <= 24000. {
        2048
    } else if sample_rate <= 88200. {
        4096
    } else {
        16384
    }
}

/// LADYBIRD_AUDIO_OSCILLATOR=additive has oscillators add up the partials of their wave for every sample, as before.
pub fn oscillators_add_up_partials() -> bool {
    static ADDS_UP: OnceLock<bool> = OnceLock::new();
    *ADDS_UP.get_or_init(|| {
        std::env::var("LADYBIRD_AUDIO_OSCILLATOR").is_ok_and(|value| value.eq_ignore_ascii_case("additive"))
    })
}

impl WaveTables {
    /// The tables of the wave with the cosine terms `real` and the sine terms `imag`, of which the first of each, the
    /// constant part, is left out, as is every term past half the size of a table.
    ///
    /// https://webaudio.github.io/web-audio-api/#waveform-generation
    pub fn new(real: &[f32], imag: &[f32], normalize: bool, table_size: usize) -> Self {
        assert!(table_size.is_power_of_two() && table_size >= 4);
        let most_partials = table_size / 2;
        let partials_given = real.len().min(imag.len()).saturating_sub(1).min(most_partials - 1);
        let number_of_tables = TABLES_PER_OCTAVE * table_size.ilog2() as usize;
        let fft = FFT::new(table_size);
        let half_size = (table_size / 2) as f32;

        let mut tables = Vec::with_capacity(number_of_tables);
        let mut re = vec![0_f32; table_size];
        let mut im = vec![0_f32; table_size];
        for table_index in 0..number_of_tables {
            let partials = partials_in_table(table_index, most_partials).min(partials_given);
            re.fill(0.);
            im.fill(0.);
            // NB: The inverse transform of these bins is the sum of real[k] * cos(k * t) + imag[k] * sin(k * t).
            for partial in 1..=partials {
                re[partial] = real[partial] * half_size;
                im[partial] = -imag[partial] * half_size;
                re[table_size - partial] = real[partial] * half_size;
                im[table_size - partial] = imag[partial] * half_size;
            }
            fft.transform(&mut re, &mut im, FFTDirection::Inverse);
            tables.push(re.clone().into_boxed_slice());
        }

        // https://webaudio.github.io/web-audio-api/#waveform-normalization
        // If the internal slot [[normalize]] of this PeriodicWave is true (the default), the waveform defined in the
        // previous section is normalized so that the maximum value is 1.
        if normalize {
            let peak = tables[0].iter().fold(0_f32, |peak, sample| peak.max(sample.abs()));
            if peak > 0. {
                let scale = 1. / peak;
                for table in &mut tables {
                    for sample in table.iter_mut() {
                        *sample *= scale;
                    }
                }
            }
        }

        Self { tables, table_size }
    }

    /// The tables of a square, a sawtooth or a triangle wave, which every oscillator of that type and that size of
    /// table shares. A sine has no need of tables, and a custom wave has those of its PeriodicWave.
    ///
    /// https://webaudio.github.io/web-audio-api/#oscillator-coefficients
    pub fn of_type(r#type: OscillatorType, table_size: usize) -> Option<Arc<Self>> {
        static TABLES: OnceLock<Mutex<HashMap<(u8, usize), Arc<WaveTables>>>> = OnceLock::new();
        if !matches!(
            r#type,
            OscillatorType::Square | OscillatorType::Sawtooth | OscillatorType::Triangle
        ) {
            return None;
        }
        let mut tables = TABLES.get_or_init(Default::default).lock().ok()?;
        let tables_of_type = tables.entry((r#type as u8, table_size)).or_insert_with(|| {
            let most_partials = table_size / 2;
            let mut imag = vec![0_f32; most_partials];
            for (partial, coefficient) in imag.iter_mut().enumerate().skip(1) {
                let n = partial as f64;
                *coefficient = match r#type {
                    // b[n] = 2/(nπ) * (1 - (-1)^n)
                    OscillatorType::Square if partial % 2 == 1 => 4. / (n * PI),
                    OscillatorType::Square => 0.,
                    // b[n] = (-1)^(n+1) * 2/(nπ)
                    OscillatorType::Sawtooth if partial % 2 == 1 => 2. / (n * PI),
                    OscillatorType::Sawtooth => -2. / (n * PI),
                    // b[n] = 8 * sin(nπ/2) / (πn)²
                    OscillatorType::Triangle if partial % 4 == 1 => 8. / (PI * PI * n * n),
                    OscillatorType::Triangle if partial % 4 == 3 => -8. / (PI * PI * n * n),
                    _ => 0.,
                } as f32;
            }
            // NB: The types that an oscillator has by name are normalized like any other PeriodicWave.
            Arc::new(Self::new(&vec![0.; most_partials], &imag, true, table_size))
        });
        Some(tables_of_type.clone())
    }

    pub fn table_size(&self) -> usize {
        self.table_size
    }

    pub fn number_of_tables(&self) -> usize {
        self.tables.len()
    }

    pub fn table(&self, index: usize) -> &[f32] {
        &self.tables[index]
    }

    pub fn size_in_bytes(&self) -> usize {
        self.tables.len() * self.table_size * size_of::<f32>()
    }

    /// The tables for a fundamental of `frequency`, none of whose partials lie above half the sample rate.
    pub fn choose(&self, frequency: f64, sample_rate: f64) -> TableChoice {
        let most_partials = (self.table_size / 2) as f64;
        // The frequency up to which the first table has no partial above half the sample rate.
        let lowest_fundamental = sample_rate / 2. / most_partials;
        let ratio = frequency.abs() / lowest_fundamental;
        // NB: A third of an octave of room is left, as what is blended in is the table of a third of an octave on.
        let position = if ratio > 0. {
            1. + TABLES_PER_OCTAVE as f64 * math::log2(ratio)
        } else {
            0.
        };
        let last = self.tables.len() - 1;
        let position = position.clamp(0., last as f64);
        let first = position as usize;
        TableChoice {
            first,
            second: (first + 1).min(last),
            share_of_second: (position - first as f64) as f32,
        }
    }

    /// The wave at `phase`, an angle from 0 up to 2π, read between the samples on either side of it.
    #[inline]
    pub fn sample(&self, choice: TableChoice, phase: f64) -> f32 {
        let mask = self.table_size - 1;
        let position = phase * (self.table_size as f64 / (2. * PI));
        let whole = position as usize;
        let part = (position - whole as f64) as f32;
        let before = whole & mask;
        let after = (whole + 1) & mask;
        let first = &self.tables[choice.first];
        let second = &self.tables[choice.second];
        let from_first = first[before] + (first[after] - first[before]) * part;
        let from_second = second[before] + (second[after] - second[before]) * part;
        from_first + (from_second - from_first) * choice.share_of_second
    }
}

/// How many partials the table of an index has: each table has those of the one before it less a third of an octave,
/// and none has fewer than the fundamental, which never lies above half the sample rate.
fn partials_in_table(table_index: usize, most_partials: usize) -> usize {
    let kept = math::pow(2_f64, -(table_index as f64) / TABLES_PER_OCTAVE as f64);
    ((kept * most_partials as f64) as usize).max(1)
}

#[cfg(test)]
mod tests {
    use super::*;

    const SAMPLE_RATE: f64 = 48000.;
    const TYPES: [OscillatorType; 3] = [
        OscillatorType::Square,
        OscillatorType::Sawtooth,
        OscillatorType::Triangle,
    ];

    fn coefficient(r#type: OscillatorType, partial: usize) -> f64 {
        let n = partial as f64;
        match r#type {
            OscillatorType::Square if partial % 2 == 1 => 4. / (n * PI),
            OscillatorType::Sawtooth if partial % 2 == 1 => 2. / (n * PI),
            OscillatorType::Sawtooth => -2. / (n * PI),
            OscillatorType::Triangle if partial % 4 == 1 => 8. / (PI * PI * n * n),
            OscillatorType::Triangle if partial % 4 == 3 => -8. / (PI * PI * n * n),
            _ => 0.,
        }
    }

    /// The wave as an oscillator made it before there were tables: the sum of its partials.
    fn sum_of_partials(r#type: OscillatorType, partials: usize, phase: f64) -> f64 {
        (1..=partials)
            .map(|partial| coefficient(r#type, partial) * (partial as f64 * phase).sin())
            .sum()
    }

    fn peak_of_sum(r#type: OscillatorType, partials: usize, table_size: usize) -> f64 {
        (0..table_size)
            .map(|index| sum_of_partials(r#type, partials, 2. * PI * index as f64 / table_size as f64).abs())
            .fold(0., f64::max)
    }

    #[test]
    fn a_table_holds_the_sum_of_the_partials_that_fit() {
        for r#type in TYPES {
            let tables = WaveTables::of_type(r#type, 4096).unwrap();
            let peak = peak_of_sum(r#type, partials_in_table(0, 2048).min(2047), 4096);
            for table_index in [0, 9, 20, 30, tables.number_of_tables() - 1] {
                let partials = partials_in_table(table_index, 2048).min(2047);
                let table = tables.table(table_index);
                for index in (0..4096).step_by(37) {
                    let expected = sum_of_partials(r#type, partials, 2. * PI * index as f64 / 4096.) / peak;
                    let difference = (f64::from(table[index]) - expected).abs();
                    assert!(
                        difference < 2e-4,
                        "table {table_index}, sample {index}: {} and {expected}",
                        table[index]
                    );
                }
            }
        }
    }

    #[test]
    fn a_wave_named_by_its_type_peaks_at_one() {
        for r#type in TYPES {
            let tables = WaveTables::of_type(r#type, 4096).unwrap();
            let peak = tables
                .table(0)
                .iter()
                .fold(0_f32, |peak, sample| peak.max(sample.abs()));
            assert!((peak - 1.).abs() < 1e-6, "{peak}");
        }
        assert!(WaveTables::of_type(OscillatorType::Sine, 4096).is_none());
        assert!(WaveTables::of_type(OscillatorType::Custom, 4096).is_none());
    }

    #[test]
    fn no_partial_of_the_tables_chosen_lies_above_half_the_sample_rate() {
        let tables = WaveTables::of_type(OscillatorType::Sawtooth, 4096).unwrap();
        for frequency in [
            0., 0.5, 1.9, 11.7, 11.8, 46., 440., 1234.5, 5000., 12000., 19999., 23999., 24000.,
        ] {
            let choice = tables.choose(frequency, SAMPLE_RATE);
            assert!(choice.first <= choice.second && choice.second < tables.number_of_tables());
            assert!((0. ..=1.).contains(&choice.share_of_second));
            for table_index in [choice.first, choice.second] {
                let partials = partials_in_table(table_index, 2048);
                assert!(
                    partials == 1 || partials as f64 * frequency <= SAMPLE_RATE / 2.,
                    "{frequency} Hz reads table {table_index}, which has {partials} partials"
                );
            }
        }
        // A negative frequency runs the same wave backwards.
        assert_eq!(tables.choose(-440., SAMPLE_RATE), tables.choose(440., SAMPLE_RATE));
    }

    #[test]
    fn the_tables_lose_no_more_of_the_wave_than_they_must() {
        // Of the partials under half the sample rate, the tables chosen keep at least those of the octave below.
        let tables = WaveTables::of_type(OscillatorType::Square, 4096).unwrap();
        for frequency in [20., 46., 110., 440., 1760., 7040.] {
            let choice = tables.choose(frequency, SAMPLE_RATE);
            let fitting = (SAMPLE_RATE / 2. / frequency) as usize;
            let kept = partials_in_table(choice.second, 2048);
            assert!(
                kept * 2 >= fitting.min(2047),
                "{frequency} Hz keeps {kept} of {fitting} partials"
            );
        }
    }

    #[test]
    fn a_sample_between_two_of_a_table_lies_between_them() {
        let tables = WaveTables::of_type(OscillatorType::Triangle, 4096).unwrap();
        let choice = tables.choose(440., SAMPLE_RATE);
        let step = 2. * PI / 4096.;
        for index in [0_usize, 1, 1023, 2048, 4095] {
            let at = tables.sample(choice, index as f64 * step);
            let next = tables.sample(choice, ((index + 1) % 4096) as f64 * step);
            let between = tables.sample(choice, (index as f64 + 0.5) * step);
            assert!((between - (at + next) / 2.).abs() < 1e-6);
        }
        // The triangle of 440 Hz, which has every partial that matters, is the straight line that its name says.
        for (phase, expected) in [(0., 0.), (PI / 2., 1.), (PI, 0.), (3. * PI / 2., -1.), (PI / 4., 0.5)] {
            assert!((tables.sample(choice, phase) - expected).abs() < 0.02, "{phase}");
        }
    }

    #[test]
    fn a_wave_of_a_page_is_normalized_only_if_it_asks() {
        let real = [0., 0.5, 0., 0.25];
        let imag = [0., 0., 1.5, 0.];
        let as_given = WaveTables::new(&real, &imag, false, 2048);
        let normalized = WaveTables::new(&real, &imag, true, 2048);
        let wave = |phase: f64| 0.5 * phase.cos() + 1.5 * (2. * phase).sin() + 0.25 * (3. * phase).cos();
        let peak = (0..2048)
            .map(|index| wave(2. * PI * index as f64 / 2048.).abs())
            .fold(0., f64::max);
        for index in (0..2048).step_by(101) {
            let expected = wave(2. * PI * index as f64 / 2048.);
            assert!((f64::from(as_given.table(0)[index]) - expected).abs() < 1e-5);
            assert!((f64::from(normalized.table(0)[index]) - expected / peak).abs() < 1e-5);
            // Every table has all three partials but the last ones, which have only the fundamental.
            assert!((f64::from(as_given.table(20)[index]) - expected).abs() < 1e-5);
        }
        let last = as_given.table(as_given.number_of_tables() - 1);
        assert!((f64::from(last[0]) - 0.5).abs() < 1e-5);
    }

    #[test]
    fn a_wave_with_no_terms_is_silent() {
        let tables = WaveTables::new(&[0., 0.], &[0., 0.], true, 2048);
        assert!(tables.table(0).iter().all(|&sample| sample == 0.));
        assert_eq!(tables.sample(tables.choose(100., SAMPLE_RATE), 1.), 0.);
    }
}
