//! The engine's font manager (`SFT::Text::FontManager`): which fonts exist, which one each role and script uses, and how the stacks text is drawn
//! with get assembled. Everything the C++ `FontManager` offers is here; per-request styling (weight, features, variations, language) lives in
//! [`crate::ui::FontRequest`].
//!
//! The manager is process-wide and usable before the engine exists, so configure it first:
//!
//! ```no_run
//! use sturdy::fonts::{self, EmojiPolicy, FontRole};
//!
//! fonts::configure(fonts::FontSettings {
//!     emoji_policy: EmojiPolicy::PreferSystem,          // the platform's emoji instead of the bundled Noto Color Emoji
//!     ..fonts::settings()
//! });
//! fonts::set_role_families(FontRole::Emoji, ["Twemoji Mozilla"]); // or a specific family, installed or registered
//! ```
//!
//! Emoji come from the bundled Noto Color Emoji by default, so they look the same on every machine. Pick another with
//! [`FontSettings::emoji_font_family`], [`set_role_families`] for [`FontRole::Emoji`], or [`register_font_path`] and name the family.
//!
//! Settings apply to stacks built afterwards; a UI font already registered keeps the stack it was given until it is registered again.

use sturdy_sys::ui::ffi;

pub use crate::ui::FontRole;

/// A family of writing systems a font is expected to cover; the fallback chain is assembled per group.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash)]
pub enum GlyphGroup {
    Latin,
    Greek,
    Cyrillic,
    Armenian,
    Georgian,
    Hebrew,
    Arabic,
    Devanagari,
    Bengali,
    Tamil,
    Thai,
    Lao,
    Myanmar,
    Khmer,
    Ethiopic,
    /// Hiragana and katakana.
    Kana,
    Hangul,
    /// Han ideographs (which regional form is [`CjkVariant`]).
    Han,
    Symbols,
    Math,
    Emoji,
}

impl GlyphGroup {
    /// The engine's lower-case name for the group.
    pub fn name(self) -> &'static str {
        match self {
            Self::Latin => "latin",
            Self::Greek => "greek",
            Self::Cyrillic => "cyrillic",
            Self::Armenian => "armenian",
            Self::Georgian => "georgian",
            Self::Hebrew => "hebrew",
            Self::Arabic => "arabic",
            Self::Devanagari => "devanagari",
            Self::Bengali => "bengali",
            Self::Tamil => "tamil",
            Self::Thai => "thai",
            Self::Lao => "lao",
            Self::Myanmar => "myanmar",
            Self::Khmer => "khmer",
            Self::Ethiopic => "ethiopic",
            Self::Kana => "kana",
            Self::Hangul => "hangul",
            Self::Han => "han",
            Self::Symbols => "symbols",
            Self::Math => "math",
            Self::Emoji => "emoji",
        }
    }
}

/// Where the CJK glyphs come from.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub enum CjkPolicy {
    /// The bundled Maple CN first for a Simplified/unknown locale, the platform's regional font first for the others.
    #[default]
    Auto = 0,
    /// Always the bundled font first: identical output on every machine.
    PreferEmbedded = 1,
    /// The platform's fonts first; the bundled one only when none is installed.
    PreferSystem = 2,
}

/// Where the colour emoji come from.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub enum EmojiPolicy {
    /// The bundled Noto Color Emoji first, so emoji look the same everywhere; the platform's font is the fallback.
    #[default]
    PreferEmbedded = 0,
    /// The platform's emoji font first (Apple Color Emoji, Segoe UI Emoji, the installed Noto); the bundled one only when none is installed.
    PreferSystem = 1,
}

/// The regional form of Han ideographs.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum CjkVariant {
    Simplified = 0,
    Traditional = 1,
    Japanese = 2,
    Korean = 3,
}

impl CjkVariant {
    fn from_raw(raw: u8) -> Self {
        match raw {
            1 => Self::Traditional,
            2 => Self::Japanese,
            3 => Self::Korean,
            _ => Self::Simplified,
        }
    }
}

/// The font manager's configuration (`SFT::Text::FontSettings`).
#[derive(Debug, Clone, PartialEq)]
pub struct FontSettings {
    /// Replaces the bundled Maple Mono as [`FontRole::Ui`] when that family is installed or registered. Empty = keep Maple.
    pub default_ui_font_family: String,
    /// The same for [`FontRole::World`]. Empty = follow the UI font.
    pub default_world_font_family: String,
    /// The colour emoji family to use instead of the bundled Noto Color Emoji (any installed or registered family). Empty = the bundled one.
    pub emoji_font_family: String,
    /// Scanned in addition to the system's and the application's own `Fonts` directories.
    pub extra_search_directories: Vec<String>,
    /// False limits the catalog to the bundled fonts, the application's `Fonts` directories and `extra_search_directories`.
    pub use_system_fonts: bool,
    pub cjk_policy: CjkPolicy,
    pub emoji_policy: EmojiPolicy,
    /// The regional Han form to prefer; `None` reads the user's locale.
    pub cjk_variant: Option<CjkVariant>,
}

impl Default for FontSettings {
    fn default() -> Self {
        Self {
            default_ui_font_family: String::new(),
            default_world_font_family: String::new(),
            emoji_font_family: String::new(),
            extra_search_directories: Vec::new(),
            use_system_fonts: true,
            cjk_policy: CjkPolicy::Auto,
            emoji_policy: EmojiPolicy::PreferEmbedded,
            cjk_variant: None,
        }
    }
}

/// One font face the manager knows.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct FontFace {
    pub family: String,
    pub subfamily: String,
    /// The legacy family name, when it differs from `family`.
    pub legacy_family: String,
    pub post_script_name: String,
    /// `None` for a bundled or in-memory font.
    pub file_path: Option<String>,
    pub face_index: u32,
    /// CSS weight, 100..=900.
    pub weight: u16,
    /// Percent of normal width.
    pub width: u16,
    /// For a variable font with a `wght` axis, the weights it can be set to; `(0, 0)` otherwise.
    pub weight_range: (u16, u16),
    pub bold: bool,
    pub italic: bool,
    pub monospace: bool,
    /// Has colour glyphs: an emoji font.
    pub color: bool,
    pub variable: bool,
    /// Compiled into the engine (Maple Mono, Noto Color Emoji) or registered from memory.
    pub bundled: bool,
    /// How many code points the face has glyphs for.
    pub codepoints: u32,
}

impl FontFace {
    fn from_ffi(face: ffi::FontFaceDesc) -> Option<Self> {
        face.found.then(|| Self {
            family: face.family,
            subfamily: face.subfamily,
            legacy_family: face.legacy_family,
            post_script_name: face.post_script_name,
            file_path: (!face.file_path.is_empty()).then_some(face.file_path),
            face_index: face.face_index,
            weight: face.weight,
            width: face.width,
            weight_range: (face.weight_min, face.weight_max),
            bold: face.bold,
            italic: face.italic,
            monospace: face.monospace,
            color: face.color,
            variable: face.variable,
            bundled: face.bundled,
            codepoints: face.codepoints,
        })
    }
}

/// The current settings.
pub fn settings() -> FontSettings {
    let raw = ffi::font_manager_settings();
    FontSettings {
        default_ui_font_family: raw.default_ui_font_family,
        default_world_font_family: raw.default_world_font_family,
        emoji_font_family: raw.emoji_font_family,
        extra_search_directories: raw.extra_search_directories,
        use_system_fonts: raw.use_system_fonts,
        cjk_policy: match raw.cjk_policy {
            1 => CjkPolicy::PreferEmbedded,
            2 => CjkPolicy::PreferSystem,
            _ => CjkPolicy::Auto,
        },
        emoji_policy: if raw.emoji_policy == 1 { EmojiPolicy::PreferSystem } else { EmojiPolicy::PreferEmbedded },
        cjk_variant: (raw.cjk_variant >= 0).then(|| CjkVariant::from_raw(raw.cjk_variant as u8)),
    }
}

/// Replaces the settings. Stacks built afterwards follow them.
pub fn configure(settings: FontSettings) {
    ffi::font_manager_configure(&ffi::FontManagerSettings {
        default_ui_font_family: settings.default_ui_font_family,
        default_world_font_family: settings.default_world_font_family,
        emoji_font_family: settings.emoji_font_family,
        extra_search_directories: settings.extra_search_directories,
        use_system_fonts: settings.use_system_fonts,
        cjk_policy: settings.cjk_policy as u8,
        emoji_policy: settings.emoji_policy as u8,
        cjk_variant: settings.cjk_variant.map_or(-1, |variant| variant as i8),
    });
}

/// Uses `family` for colour emoji instead of the bundled Noto Color Emoji. The family must be installed or registered
/// ([`register_font_path`], [`register_font_bytes`]); when it is not found the [`EmojiPolicy`] decides.
pub fn set_emoji_family(family: impl Into<String>) {
    configure(FontSettings { emoji_font_family: family.into(), ..settings() });
}

/// Chooses between the bundled Noto Color Emoji and the platform's emoji font.
pub fn set_emoji_policy(policy: EmojiPolicy) {
    configure(FontSettings { emoji_policy: policy, ..settings() });
}

/// Overrides the families tried for `role` ahead of its defaults, in order. An empty list restores the defaults.
pub fn set_role_families<I, S>(role: FontRole, families: I)
where
    I: IntoIterator<Item = S>,
    S: Into<String>,
{
    let families: Vec<String> = families.into_iter().map(Into::into).collect();
    // Every `FontRole` has a name the engine knows, so this cannot report an unknown role.
    let _ = ffi::font_manager_set_role_families(role_name(role), &families);
}

/// Overrides the families tried to cover `group` (`["Noto Sans Thai"]` for [`GlyphGroup::Thai`]), in order. An empty list restores the defaults.
pub fn set_group_families<I, S>(group: GlyphGroup, families: I)
where
    I: IntoIterator<Item = S>,
    S: Into<String>,
{
    let families: Vec<String> = families.into_iter().map(Into::into).collect();
    let _ = ffi::font_manager_set_group_families(group.name(), &families);
}

/// Adds a font file, or every font in a directory, to the catalog; returns how many faces were added.
pub fn register_font_path(path: impl AsRef<std::path::Path>) -> usize {
    ffi::font_manager_register_font_path(&path.as_ref().to_string_lossy())
}

/// Adds a font held in memory (copied, and kept for the life of the process); returns how many faces were added.
pub fn register_font_bytes(bytes: &[u8]) -> usize {
    ffi::font_manager_register_font_bytes(bytes)
}

/// Adds a font that lives for the whole program (an `include_bytes!` font), read in place without copying.
pub fn register_font_static(bytes: &'static [u8]) -> usize {
    ffi::font_manager_register_font_static(bytes.as_ptr() as u64, bytes.len() as u64)
}

/// Starts scanning the system's fonts on a background thread so the first text draw does not wait for it.
pub fn prewarm() {
    ffi::font_manager_prewarm();
}

/// Every face available: the bundled fonts, the registered ones and (unless disabled) the system's.
pub fn faces() -> Vec<FontFace> {
    ffi::font_manager_faces().into_iter().filter_map(FontFace::from_ffi).collect()
}

/// Every family name, sorted and unique.
pub fn families() -> Vec<String> {
    crate::ui::system_font_families()
}

/// The directories scanned for fonts on this machine.
pub fn search_directories() -> Vec<String> {
    ffi::font_manager_search_directories()
}

/// The face `role` resolves to for the given style (what [`crate::ui::FontRequest::new`] with that role would use as its primary, or for
/// [`FontRole::Emoji`] what draws emoji), or `None` when the role has no font on this machine.
pub fn resolve_role(role: FontRole, weight: u16, italic: bool) -> Option<FontFace> {
    let mut error = String::new();
    FontFace::from_ffi(ffi::font_manager_resolve_role(role_name(role), weight, italic, &mut error))
}

/// The face that draws `group`, or `None` when no installed font covers it.
pub fn resolve_group(group: GlyphGroup, weight: u16, italic: bool) -> Option<FontFace> {
    let mut error = String::new();
    FontFace::from_ffi(ffi::font_manager_resolve_group(group.name(), weight, italic, &mut error))
}

/// The face a family name (or generic name such as `monospace`) names, nearest in style; `None` when nothing matches.
pub fn find_face(family: &str, weight: u16, italic: bool) -> Option<FontFace> {
    FontFace::from_ffi(ffi::font_manager_find_face(family, weight, italic))
}

/// The regional form of Han ideographs in effect.
pub fn cjk_variant() -> CjkVariant {
    CjkVariant::from_raw(ffi::font_manager_cjk_variant())
}

fn role_name(role: FontRole) -> &'static str {
    role.name()
}
