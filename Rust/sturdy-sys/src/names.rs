//! Raw `cxx` bindings for the window package's small pure helpers: names of window features, errors, effect kinds and input schemes, and the keyboard's key and
//! modifier helpers. Safe wrappers live in `sturdy::names` (and on `sturdy::Key`).

#[cxx::bridge(namespace = "sturdy_rs::names")]
pub mod ffi {
    unsafe extern "C++" {
        include!("sturdy_rs/names.hpp");

        fn window_feature_name(feature: u32) -> String;
        fn window_error_code_name(code: u32) -> String;
        fn window_effect_kind_name(kind: u32) -> String;
        fn input_scheme_name(scheme: u32) -> String;
        /// The engine's key code for an ASCII character (letters are case-insensitive).
        fn keyboard_key_from_ascii(ascii: i32) -> i32;
        fn keyboard_is_modifier_key(key: i32) -> bool;
        /// The `KeyModifiers` bit a key stands for (0 for a key that is not a modifier).
        fn keyboard_modifier_for_key(key: i32) -> u32;
        fn keyboard_has_modifier(modifiers: u32, flag: u32) -> bool;
    }
}
