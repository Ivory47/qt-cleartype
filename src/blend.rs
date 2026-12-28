//! The ClearType blend maths, where it is tested (the glyph node and backend are C++): how much
//! of the text colour each subpixel gets, given its coverage. Windows doesn't blend the raw
//! coverage: it first raises the contrast (less for light text, which looks heavier on dark
//! already), then corrects it for the display's gamma by the text colour, so light text on
//! dark has the stroke weight dark text on light has. The maths and the gamma table are from
//! Windows Terminal's `dwrite_helpers.hlsl` / `dwrite_helpers.cpp` (microsoft/terminal, MIT
//! licence, (c) Microsoft Corporation), which mirror DirectWrite's own.
//!
//! [`text_blend`] gives the values for one text colour; `shaders/cleartype.frag` applies them per
//! pixel, in the same steps as [`corrected`] (keep the two in step). The blend that follows
//! (background to text colour by the corrected coverage) stays Qt's.
//!
//! Left out: DirectWrite's extra contrast for a few "thin" fonts (Courier New and other
//! typewriter faces).

#[cxx_qt::bridge]
mod ffi {
    /// DirectWrite's rendering parameters for a monitor (what the ClearType Tuner sets).
    #[namespace = "cleartype"]
    #[derive(Clone, Copy, Debug, PartialEq)]
    struct TextParams {
        gamma: f32,
        /// Enhanced contrast (ClearType).
        contrast: f32,
        /// Enhanced contrast for greyscale text.
        grey_contrast: f32,
        /// ClearType level: 1 full colour, 0 greyscale (also for a "flat" monitor).
        level: f32,
        /// The monitor's subpixels go blue, green, red.
        bgr: bool,
    }

    /// The values the text shader needs for one text colour on one monitor.
    #[namespace = "cleartype"]
    struct TextBlend {
        /// Enhanced contrast for this colour (DirectWrite's `k`).
        contrast: f32,
        /// Per channel: the gamma correction is `a + a(1 - a)(slope * a + offset)`.
        slope: [f32; 3],
        offset: [f32; 3],
        /// Greyscale's contrast and gamma correction (one value for all channels: by the
        /// colour's intensity), for level below 1.
        grey_contrast: f32,
        grey_slope: f32,
        grey_offset: f32,
        /// ClearType level (as `TextParams`).
        level: f32,
        /// Red and blue coverage trade places: the monitor's order isn't the glyph atlas's.
        swap: bool,
    }

    extern "Rust" {
        /// `color`: the text colour, straight (not premultiplied), 0..1 per channel.
        /// `atlas_bgr`: the glyph atlas holds blue first (Qt rasterises in the system's order).
        #[namespace = "cleartype"]
        fn text_blend(color: [f32; 3], params: &TextParams, atlas_bgr: bool) -> TextBlend;
    }
}

pub use ffi::TextParams;

use ffi::TextBlend;

/// Luminance weights DirectWrite uses to tell light text from dark.
const LIGHTNESS: [f32; 3] = [0.30, 0.59, 0.11];
/// Weights of the colour's intensity, which greyscale text is corrected by.
const INTENSITY: [f32; 3] = [0.25, 0.5, 0.25];
/// Light text (lightness from 0.5 up) gets less extra contrast, none from 0.75 up:
/// `contrast * clamp(SLOPE * lightness + 3, 0, 1)`.
const LIGHT_SLOPE: f32 = -4.0;
const LIGHT_START: f32 = 3.0;

/// DirectWrite's gamma correction coefficients for gamma 1.0, 1.1, ... 2.2 (the ClearType
/// Tuner's range), as Windows Terminal has them (it divides each by 4 and multiplies the
/// scale below by 4, which cancels).
const GAMMA_RATIOS: [[f32; 4]; 13] = [
    [0.0000, 0.0000, 0.0000, 0.0000],
    [0.0166, -0.0807, 0.2227, -0.0751],
    [0.0350, -0.1760, 0.4325, -0.1370],
    [0.0543, -0.2821, 0.6302, -0.1876],
    [0.0739, -0.3963, 0.8167, -0.2287],
    [0.0933, -0.5161, 0.9926, -0.2616],
    [0.1121, -0.6395, 1.1588, -0.2877],
    [0.1300, -0.7649, 1.3159, -0.3080],
    [0.1469, -0.8911, 1.4644, -0.3234],
    [0.1627, -1.0170, 1.6051, -0.3347],
    [0.1773, -1.1420, 1.7385, -0.3426],
    [0.1908, -1.2652, 1.8650, -0.3476],
    [0.2031, -1.3864, 1.9851, -0.3501],
];
/// The table starts at gamma 1.0 and goes in steps of 0.1.
const GAMMA_FIRST: f32 = 1.0;
const GAMMA_STEPS_PER_UNIT: f32 = 10.0;
/// Scales from DirectWrite's 8-bit fixed point: 2^16 / 255^2 for the first and third ratio,
/// 2^8 / 255 for the second and fourth.
const NORM_SQUARED: f32 = (65536.0 / (255.0 * 255.0)) as f32;
const NORM_LINEAR: f32 = (256.0 / 255.0) as f32;

/// The four gamma ratios DirectWrite uses for `gamma` (rounded to the table's 0.1 steps and
/// held to 1.0..2.2, as DirectWrite does).
fn gamma_ratios(gamma: f32) -> [f32; 4] {
    let last = GAMMA_RATIOS.len() - 1;
    let step = ((gamma - GAMMA_FIRST) * GAMMA_STEPS_PER_UNIT).round();
    // clamped in floating point first, so NaN and huge values land at an end
    let index = step.clamp(0.0, last as f32) as usize;
    let r = GAMMA_RATIOS[index];
    [
        r[0] * NORM_SQUARED,
        r[1] * NORM_LINEAR,
        r[2] * NORM_SQUARED,
        r[3] * NORM_LINEAR,
    ]
}

/// The enhanced contrast for text of this colour: all of it for dark text, none for light.
fn contrast_for(color: [f32; 3], enhanced_contrast: f32) -> f32 {
    let lightness: f32 = color.iter().zip(LIGHTNESS).map(|(c, w)| c * w).sum();
    enhanced_contrast * (LIGHT_SLOPE * lightness + LIGHT_START).clamp(0.0, 1.0)
}

/// What the text shader needs for text of `color` (see the bridge).
pub fn text_blend(color: [f32; 3], params: &TextParams, atlas_bgr: bool) -> TextBlend {
    let g = gamma_ratios(params.gamma);
    let intensity: f32 = color.iter().zip(INTENSITY).map(|(c, w)| c * w).sum();
    TextBlend {
        contrast: contrast_for(color, params.contrast),
        slope: color.map(|c| g[0] * c + g[1]),
        offset: color.map(|c| g[2] * c + g[3]),
        grey_contrast: contrast_for(color, params.grey_contrast),
        grey_slope: g[0] * intensity + g[1],
        grey_offset: g[2] * intensity + g[3],
        level: params.level.clamp(0.0, 1.0),
        swap: params.bgr != atlas_bgr,
    }
}

/// DirectWrite's correction of one coverage: contrast `k`, then the gamma correction.
#[cfg(test)]
fn correct(a: f32, k: f32, slope: f32, offset: f32) -> f32 {
    let a = a * (k + 1.0) / (a * k + 1.0);
    a + a * (1.0 - a) * (slope * a + offset)
}

/// The shader's steps for one pixel's three coverages (`cleartype.frag`): the monitor's
/// channel order; ClearType's correction per channel and greyscale's of the three's average,
/// mixed by the ClearType level; held to 0..1.
#[cfg(test)]
fn corrected(coverage: [f32; 3], b: &TextBlend) -> [f32; 3] {
    let c = if b.swap {
        [coverage[2], coverage[1], coverage[0]]
    } else {
        coverage
    };
    let avg = c.iter().sum::<f32>() / 3.0;
    let grey = correct(avg, b.grey_contrast, b.grey_slope, b.grey_offset);
    std::array::from_fn(|i| {
        let colour = correct(c[i], b.contrast, b.slope[i], b.offset[i]);
        (grey + (colour - grey) * b.level).clamp(0.0, 1.0)
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    const WHITE: [f32; 3] = [1.0, 1.0, 1.0];
    const BLACK: [f32; 3] = [0.0, 0.0, 0.0];
    /// Windows' defaults (ClearType Tuner untouched).
    const GAMMA: f32 = 1.8;
    const CONTRAST: f32 = 0.5;
    const STEPS: [f32; 5] = [0.0, 0.25, 0.5, 0.75, 1.0];
    const WINDOWS: TextParams = TextParams {
        gamma: GAMMA,
        contrast: CONTRAST,
        grey_contrast: 1.0,
        level: 1.0,
        bgr: false,
    };

    fn params(gamma: f32, contrast: f32) -> TextParams {
        TextParams {
            gamma,
            contrast,
            grey_contrast: contrast,
            ..WINDOWS
        }
    }

    fn close(a: f32, b: f32) -> bool {
        (a - b).abs() < 1e-5
    }

    #[test]
    fn gamma_18_gives_the_ratios_windows_terminal_documents() {
        let want = [0.148_054_42, -0.894_594_55, 1.475_908, -0.324_668_26];
        let got = gamma_ratios(GAMMA);
        assert!(got.iter().zip(want).all(|(g, w)| close(*g, w)), "{got:?}");
    }

    #[test]
    fn gamma_is_rounded_and_held_to_the_table() {
        assert_eq!(gamma_ratios(1.84), gamma_ratios(1.8));
        assert_eq!(gamma_ratios(0.2), gamma_ratios(1.0));
        assert_eq!(gamma_ratios(9.0), gamma_ratios(2.2));
        assert_eq!(gamma_ratios(f32::NAN), gamma_ratios(1.0));
    }

    #[test]
    fn gamma_one_without_contrast_changes_nothing() {
        for color in [WHITE, BLACK, [0.2, 0.6, 0.9]] {
            let b = text_blend(color, &params(1.0, 0.0), false);
            for a in STEPS {
                let c = corrected([a, a, a], &b);
                assert!(c.iter().all(|x| close(*x, a)), "{color:?} {a}: {c:?}");
            }
        }
    }

    #[test]
    fn no_coverage_and_full_coverage_stay() {
        for color in [WHITE, BLACK, [0.2, 0.6, 0.9]] {
            let b = text_blend(color, &WINDOWS, false);
            assert_eq!(corrected([0.0; 3], &b), [0.0; 3]);
            assert!(corrected([1.0; 3], &b).iter().all(|x| close(*x, 1.0)));
        }
    }

    #[test]
    fn light_text_gets_no_extra_contrast_dark_text_all_of_it() {
        assert_eq!(text_blend(WHITE, &WINDOWS, false).contrast, 0.0);
        assert!(close(text_blend(BLACK, &WINDOWS, false).contrast, CONTRAST));
        // halfway: lightness 0.625 gets half
        let mid = text_blend([0.625; 3], &WINDOWS, false).contrast;
        assert!(close(mid, CONTRAST / 2.0), "{mid}");
    }

    #[test]
    fn light_text_is_drawn_heavier_than_its_coverage() {
        // what the user saw on the OLED: near-white names came out thin without this
        let b = text_blend(WHITE, &WINDOWS, false);
        let c = corrected([0.5; 3], &b);
        assert!(c[0] > 0.6, "{c:?}");
    }

    #[test]
    fn the_correction_keeps_coverage_in_order() {
        for color in [WHITE, BLACK, [0.79, 0.81, 0.84], [0.15, 0.13, 0.11]] {
            let b = text_blend(color, &WINDOWS, false);
            let mut last = -1.0;
            for i in 0..=255 {
                let a = corrected([i as f32 / 255.0; 3], &b)[0];
                assert!(
                    (0.0..=1.0).contains(&a) && a >= last,
                    "{color:?} at {i}: {a}"
                );
                last = a;
            }
        }
    }

    #[test]
    fn level_zero_is_grey_and_level_one_keeps_the_colours() {
        let flat = TextParams {
            level: 0.0,
            ..params(1.0, 0.0)
        };
        let c = corrected([0.9, 0.5, 0.1], &text_blend(WHITE, &flat, false));
        assert!(c.iter().all(|x| close(*x, 0.5)), "{c:?}");
        let full = corrected(
            [0.9, 0.5, 0.1],
            &text_blend(WHITE, &params(1.0, 0.0), false),
        );
        assert!(close(full[0], 0.9) && close(full[2], 0.1), "{full:?}");
    }

    #[test]
    fn a_bgr_monitor_swaps_red_and_blue_unless_the_atlas_is_bgr_too() {
        let bgr = TextParams {
            bgr: true,
            ..params(1.0, 0.0)
        };
        let swapped = corrected([0.9, 0.5, 0.1], &text_blend(WHITE, &bgr, false));
        assert!(
            close(swapped[0], 0.1) && close(swapped[2], 0.9),
            "{swapped:?}"
        );
        assert!(!text_blend(WHITE, &bgr, true).swap);
        assert!(text_blend(WHITE, &WINDOWS, true).swap);
    }
}
