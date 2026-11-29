//! The engine version, as the linked archives report it.
//!
//! `sturdy_foundation_version` is generated into every engine library (see `cmake/SturdyPackage.cmake`), and the engine's version lives in one
//! place, `Foundation/src/Foundation/Version.hpp`. This crate's own version is the same number, so [`engine_version`] and [`VERSION`] agree unless
//! the crate was built against a different engine checkout than it was versioned for, which [`assert_matches_engine`] exists to catch.

use std::ffi::{c_char, CStr};

unsafe extern "C" {
    fn sturdy_foundation_version() -> *const c_char;
    fn sturdy_git_hash() -> *const c_char;
    fn sturdy_git_commit() -> *const c_char;
    fn sturdy_git_dirty() -> i32;
}

/// The version of this crate (`0.0.1-alpha`), which tracks the engine it wraps.
pub const VERSION: &str = env!("CARGO_PKG_VERSION");

/// The version of the engine build linked into this program, read from the archives themselves.
pub fn engine_version() -> &'static str {
    // SAFETY: the function returns a pointer to a static, NUL-terminated string and takes no arguments.
    let text = unsafe { CStr::from_ptr(sturdy_foundation_version()) };
    text.to_str().unwrap_or("unknown")
}

/// The hash of the tree git would record if the sources the linked engine was built from were committed: the same for the same contents, committed or
/// not (40 hex characters; `fp-...` when built outside a repository). With [`engine_version`] it says exactly which sources are behind this program.
pub fn git_hash() -> &'static str {
    // SAFETY: a static NUL-terminated string.
    unsafe { CStr::from_ptr(sturdy_git_hash()) }.to_str().unwrap_or("unknown")
}

/// The commit those sources were built on top of; empty when they were not in a repository.
pub fn git_commit() -> &'static str {
    // SAFETY: a static NUL-terminated string.
    unsafe { CStr::from_ptr(sturdy_git_commit()) }.to_str().unwrap_or("")
}

/// Whether the build included changes that were not committed.
pub fn git_dirty() -> bool {
    // SAFETY: takes no arguments and returns an integer.
    unsafe { sturdy_git_dirty() != 0 }
}

/// Panics if the engine linked into this program is not the version this crate was released for.
pub fn assert_matches_engine() {
    assert_eq!(
        engine_version(),
        VERSION,
        "sturdy-sys {VERSION} was linked against an engine that reports {}",
        engine_version()
    );
}

#[cfg(test)]
mod tests {
    #[test]
    fn the_linked_engine_reports_the_source_hash_it_was_built_from() {
        let hash = super::git_hash();
        assert!(hash.starts_with("fp-") || (hash.len() == 40 && hash.bytes().all(|b| b.is_ascii_hexdigit())), "unexpected source hash {hash:?}");
    }

    #[test]
    fn the_linked_engine_is_the_version_this_crate_was_released_for() {
        super::assert_matches_engine();
    }
}
