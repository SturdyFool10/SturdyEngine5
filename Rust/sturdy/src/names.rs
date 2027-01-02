//! The window package's small pure helpers: the names of the numbers the window and input calls use, and the keyboard's key and modifier helpers.
//! Unknown numbers get a placeholder name rather than an error.
//!
//! ```
//! use sturdy::names::{key_code_from_ascii, modifier_bit_for_key, is_modifier_key};
//! assert_eq!(key_code_from_ascii('A'), key_code_from_ascii('a'));
//! assert!(!is_modifier_key(key_code_from_ascii('a')));
//! assert_eq!(modifier_bit_for_key(key_code_from_ascii('a')), 0);
//! ```

use sturdy_sys::names::ffi;

/// The name of a window feature by its number.
pub fn window_feature_name(feature: u32) -> String {
    ffi::window_feature_name(feature)
}

/// The name of a window error code by its number.
pub fn window_error_code_name(code: u32) -> String {
    ffi::window_error_code_name(code)
}

/// The name of a window effect kind by its number.
pub fn window_effect_kind_name(kind: u32) -> String {
    ffi::window_effect_kind_name(kind)
}

/// The name of an input scheme (keyboard and mouse, a controller kind, touch, ...) by its number.
pub fn input_scheme_name(scheme: u32) -> String {
    ffi::input_scheme_name(scheme)
}

/// The engine's key code for an ASCII character; letters are case-insensitive. The engine's "unknown" key code when there is none.
pub fn key_code_from_ascii(ascii: char) -> i32 {
    ffi::keyboard_key_from_ascii(ascii as i32)
}

/// Whether a key code is Shift, Control, Alt or a system (Super / Command) key.
pub fn is_modifier_key(key_code: i32) -> bool {
    ffi::keyboard_is_modifier_key(key_code)
}

/// The modifier bit a key stands for (0 for a key that is not a modifier), in the engine's `KeyModifiers` numbering.
pub fn modifier_bit_for_key(key_code: i32) -> u32 {
    ffi::keyboard_modifier_for_key(key_code)
}

/// Whether the modifier bits include `flag`.
pub fn has_modifier(modifiers: u32, flag: u32) -> bool {
    ffi::keyboard_has_modifier(modifiers, flag)
}

impl crate::keys::Key {
    /// Whether this key is Shift, Control, Alt or a system key.
    pub fn is_modifier(self) -> bool {
        is_modifier_key(self.code())
    }

    /// The modifier bit this key stands for (0 when it is not a modifier).
    pub fn modifier_bit(self) -> u32 {
        modifier_bit_for_key(self.code())
    }
}
