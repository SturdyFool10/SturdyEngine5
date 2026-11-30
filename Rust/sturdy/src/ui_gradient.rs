//! The gradient maker: every shape, any number of color stops, a position and a transition (color space, easing, midpoint) per stop.
//!
//! ```ignore
//! use sturdy::ui_effects::{ColorSpace, EffectOptions, HueMethod, Interpolation};
//! use sturdy::ui_gradient::{Easing, Gradient};
//!
//! // A rainbow sweeping clockwise around the element's center, mixed in OKLCH.
//! let effect = Gradient::conic(glam::vec2(0.5, 0.5), 0.0)
//!     .interpolation(Interpolation { space: ColorSpace::Oklch, hue: HueMethod::Longer })
//!     .stop(glam::vec4(1.0, 0.0, 0.0, 1.0), 0.0)
//!     .stop(glam::vec4(0.0, 0.0, 1.0, 1.0), 1.0)
//!     .build(EffectOptions::default())?;
//! ```
//!
//! Written without being built (see `plans/seclay-ui.md`). Positions in the geometry are 0..1 across the element.

use sturdy_sys::ui::ffi;

use crate::ui_effects::{ColorSpace, EffectOptions, Interpolation, UiEffect};

/// What a gradient is shaped like. Values match `UI::Effects::GradientShape`.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
#[repr(u32)]
enum Shape {
    Linear = 0,
    LinearReflected = 1,
    Radial = 2,
    Elliptical = 3,
    Conic = 4,
    Diamond = 5,
    Square = 6,
    SpiralCw = 7,
    SpiralCcw = 8,
    Bilinear = 9,
    Barycentric = 10,
    Freeform = 11,
    Mesh = 12,
    Shaped = 13,
}

/// What happens past the first and last stop.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
#[repr(u32)]
pub enum Spread {
    /// Hold the end colors.
    #[default]
    Pad = 0,
    /// Start over (a sawtooth).
    Repeat = 1,
    /// Run back and forth (a triangle wave).
    Reflect = 2,
}

/// How progress between two stops is shaped before the colors are mixed.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
#[repr(u32)]
pub enum Easing {
    #[default]
    Linear = 0,
    Smoothstep = 1,
    Sine = 2,
    Cubic = 3,
    /// CSS `cubic-bezier(x1, y1, x2, y2)`; set the points with [`Transition::bezier`].
    CubicBezier = 4,
    /// The first color until the middle of the stretch, then the second.
    Step = 5,
    CubicIn = 6,
    CubicOut = 7,
}

/// Procedural noise that perturbs a gradient.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
#[repr(u32)]
pub enum NoiseKind {
    Value = 1,
    Perlin = 2,
    Simplex = 3,
}

/// Noise settings. By default the noise shifts the position along the ramp; with `warp` it bends the coordinates instead.
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct Noise {
    pub kind: NoiseKind,
    /// Cells across the element.
    pub scale: f32,
    /// How far it pushes, in ramp units (or element fractions when warping).
    pub amplitude: f32,
    pub octaves: u32,
    pub seed: u32,
    pub warp: bool,
}

impl Noise {
    pub fn new(kind: NoiseKind) -> Self {
        Self { kind, scale: 4.0, amplitude: 0.1, octaves: 1, seed: 0, warp: false }
    }
}

/// How the gradient travels from a stop to the next one. Anything left `None` / default follows the gradient.
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct Transition {
    /// Mix this stretch in another color space / hue method.
    pub interpolation: Option<Interpolation>,
    pub easing: Easing,
    /// Control points `(x1, y1, x2, y2)` of [`Easing::CubicBezier`].
    pub bezier: [f32; 4],
    /// Where the halfway color of the stretch sits, 0..1 (0.5 = the plain middle).
    pub midpoint: f32,
}

impl Default for Transition {
    fn default() -> Self {
        Self { interpolation: None, easing: Easing::Linear, bezier: [0.25, 0.1, 0.25, 1.0], midpoint: 0.5 }
    }
}

/// One color stop.
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct Stop {
    /// Straight alpha, components in `space`.
    pub color: glam::Vec4,
    /// Where it sits along the ramp, 0..1.
    pub position: f32,
    pub space: ColorSpace,
    /// How the gradient goes from this stop to the next.
    pub transition: Transition,
}

impl Stop {
    /// An sRGB stop, like a hex color.
    pub fn new(color: glam::Vec4, position: f32) -> Self {
        Self { color, position, space: ColorSpace::Srgb, transition: Transition::default() }
    }

    /// A stop written in another color space (`ColorSpace::Oklch`, `DisplayP3`, ...).
    pub fn in_space(color: glam::Vec4, position: f32, space: ColorSpace) -> Self {
        Self { color, position, space, transition: Transition::default() }
    }

    fn to_ffi(self) -> ffi::UiGradientStop {
        let interpolation = self.transition.interpolation.unwrap_or_default();
        ffi::UiGradientStop {
            color: self.color.into(),
            position: self.position,
            space: self.space as u32,
            has_interpolation: self.transition.interpolation.is_some(),
            interpolation_space: interpolation.space as u32,
            interpolation_hue: interpolation.hue as u32,
            easing: self.transition.easing as u32,
            bezier: self.transition.bezier,
            midpoint: self.transition.midpoint,
        }
    }
}

/// A node of a point-based gradient: a bilinear corner, a triangle vertex, a freeform point or a mesh intersection.
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct Node {
    /// Straight alpha, components in `space`.
    pub color: glam::Vec4,
    pub space: ColorSpace,
    /// 0..1 across the element (ignored by bilinear corners).
    pub position: glam::Vec2,
    /// Mesh only: the tangent of the patch edges leaving this node along the columns / rows; `None` lets the engine pick a smooth one.
    pub tangent_u: Option<glam::Vec2>,
    pub tangent_v: Option<glam::Vec2>,
}

impl Node {
    pub fn new(color: glam::Vec4, position: glam::Vec2) -> Self {
        Self { color, space: ColorSpace::Srgb, position, tangent_u: None, tangent_v: None }
    }

    fn to_ffi(self) -> ffi::UiGradientNode {
        ffi::UiGradientNode {
            color: self.color.into(),
            space: self.space as u32,
            position: self.position.into(),
            has_tangent_u: self.tangent_u.is_some(),
            tangent_u: self.tangent_u.unwrap_or_default().into(),
            has_tangent_v: self.tangent_v.is_some(),
            tangent_v: self.tangent_v.unwrap_or_default().into(),
        }
    }
}

/// The gradient maker. Start from a shape constructor, add stops (or nodes), then [`Gradient::build`] it into a [`UiEffect`] to set as
/// an element's effect.
#[derive(Debug, Clone)]
pub struct Gradient {
    shape: Shape,
    spread: Spread,
    interpolation: Interpolation,
    angle: f32,
    center: glam::Vec2,
    radius: f32,
    radii: glam::Vec2,
    rotation: f32,
    two_point: Option<(glam::Vec2, glam::Vec2)>,
    power: f32,
    epsilon: f32,
    mesh: (u32, u32),
    reach_px: f32,
    max_size_px: u32,
    alpha_only: bool,
    dither: f32,
    noise: Option<Noise>,
    stops: Vec<Stop>,
    nodes: Vec<Node>,
}

impl Gradient {
    fn base(shape: Shape) -> Self {
        Self {
            shape,
            spread: Spread::Pad,
            interpolation: Interpolation::default(),
            angle: 0.0,
            center: glam::vec2(0.5, 0.5),
            radius: 0.5,
            radii: glam::vec2(0.5, 0.5),
            rotation: 0.0,
            two_point: None,
            power: 2.0,
            epsilon: 1.0e-4,
            mesh: (0, 0),
            reach_px: 0.0,
            max_size_px: 1024,
            alpha_only: false,
            dither: 0.0,
            noise: None,
            stops: Vec::new(),
            nodes: Vec::new(),
        }
    }

    /// Straight along `angle_radians` (0 runs left to right and grows clockwise).
    pub fn linear(angle_radians: f32) -> Self {
        Self { angle: angle_radians, ..Self::base(Shape::Linear) }
    }

    /// From `start` to `end`, both 0..1 across the element.
    pub fn linear_between(start: glam::Vec2, end: glam::Vec2) -> Self {
        Self { two_point: Some((start, end)), ..Self::base(Shape::Linear) }
    }

    /// Like [`Gradient::linear`], mirrored about the middle (a symmetric ramp).
    pub fn linear_reflected(angle_radians: f32) -> Self {
        Self { angle: angle_radians, ..Self::base(Shape::LinearReflected) }
    }

    pub fn linear_reflected_between(start: glam::Vec2, end: glam::Vec2) -> Self {
        Self { two_point: Some((start, end)), ..Self::base(Shape::LinearReflected) }
    }

    /// Circles around `center` (0..1 across the element); `radius` is a fraction of the longer side.
    pub fn radial(center: glam::Vec2, radius: f32) -> Self {
        Self { center, radius, ..Self::base(Shape::Radial) }
    }

    /// Ellipses around `center`; `radii` are fractions of the width and height, turned by `rotation_radians`.
    pub fn elliptical(center: glam::Vec2, radii: glam::Vec2, rotation_radians: f32) -> Self {
        Self { center, radii, rotation: rotation_radians, ..Self::base(Shape::Elliptical) }
    }

    /// Sweeps around `center` starting at `start_radians`.
    pub fn conic(center: glam::Vec2, start_radians: f32) -> Self {
        Self { center, angle: start_radians, ..Self::base(Shape::Conic) }
    }

    /// Nested diamonds (Manhattan distance).
    pub fn diamond(center: glam::Vec2, radii: glam::Vec2, rotation_radians: f32) -> Self {
        Self { center, radii, rotation: rotation_radians, ..Self::base(Shape::Diamond) }
    }

    /// Nested rectangles (Chebyshev distance).
    pub fn square(center: glam::Vec2, radii: glam::Vec2, rotation_radians: f32) -> Self {
        Self { center, radii, rotation: rotation_radians, ..Self::base(Shape::Square) }
    }

    /// A spiral out of `center`, `radius` (a fraction of the longer side) per turn, starting at `start_radians`. Repeats by default.
    pub fn spiral(center: glam::Vec2, radius: f32, clockwise: bool, start_radians: f32) -> Self {
        Self {
            center,
            radius,
            rotation: start_radians,
            spread: Spread::Repeat,
            ..Self::base(if clockwise { Shape::SpiralCw } else { Shape::SpiralCcw })
        }
    }

    /// Four corner colors blended bilinearly: top left, top right, bottom left, bottom right.
    pub fn bilinear(corners: [Node; 4]) -> Self {
        Self { nodes: corners.to_vec(), ..Self::base(Shape::Bilinear) }
    }

    /// Three colored points; inside their triangle the colors blend by barycentric weights.
    pub fn barycentric(points: [Node; 3]) -> Self {
        Self { nodes: points.to_vec(), ..Self::base(Shape::Barycentric) }
    }

    /// Any number of colored points blended by inverse distance to `power` (2 is a good start).
    pub fn freeform(points: Vec<Node>, power: f32) -> Self {
        Self { nodes: points, power, ..Self::base(Shape::Freeform) }
    }

    /// A `rows` x `columns` grid of nodes (row-major) joined by smooth bicubic patches.
    pub fn mesh(rows: u32, columns: u32, nodes: Vec<Node>) -> Self {
        Self { nodes, mesh: (rows, columns), ..Self::base(Shape::Mesh) }
    }

    /// The distance inward from the element's own edge: `reach_px` pixels reach the last stop (0 = half the shorter side).
    /// `max_size_px` is the largest the element will be (it sets how many flood passes are made).
    pub fn shaped(reach_px: f32, max_size_px: u32) -> Self {
        Self { reach_px, max_size_px, ..Self::base(Shape::Shaped) }
    }

    /// Adds an sRGB stop.
    #[must_use]
    pub fn stop(mut self, color: glam::Vec4, position: f32) -> Self {
        self.stops.push(Stop::new(color, position));
        self
    }

    /// Adds a fully specified stop.
    #[must_use]
    pub fn stop_with(mut self, stop: Stop) -> Self {
        self.stops.push(stop);
        self
    }

    /// Adds sRGB colors spread evenly from 0 to 1.
    #[must_use]
    pub fn evenly(mut self, colors: &[glam::Vec4]) -> Self {
        let last = colors.len().saturating_sub(1).max(1) as f32;
        self.stops.extend(colors.iter().enumerate().map(|(i, c)| Stop::new(*c, i as f32 / last)));
        self
    }

    /// A hue wheel: `steps` stops (at least 2) around OKLCH at the given lightness and chroma, mixed in OKLCH the long way.
    #[must_use]
    pub fn rainbow(mut self, lightness: f32, chroma: f32, steps: u32) -> Self {
        let steps = steps.max(2);
        for i in 0..steps {
            let t = i as f32 / (steps - 1) as f32;
            self.stops.push(Stop::in_space(glam::vec4(lightness, chroma, 360.0 * t, 1.0), t, ColorSpace::Oklch));
        }
        self.interpolation = Interpolation { space: ColorSpace::Oklch, hue: crate::ui_effects::HueMethod::Increasing };
        self
    }

    /// Moves stop `index` (in the order added) to `position`.
    #[must_use]
    pub fn move_stop(mut self, index: usize, position: f32) -> Self {
        if let Some(stop) = self.stops.get_mut(index) {
            stop.position = position;
        }
        self
    }

    /// Removes stop `index`.
    #[must_use]
    pub fn remove_stop(mut self, index: usize) -> Self {
        if index < self.stops.len() {
            self.stops.remove(index);
        }
        self
    }

    /// Sets how the gradient goes from stop `index` to the next.
    #[must_use]
    pub fn transition(mut self, index: usize, transition: Transition) -> Self {
        if let Some(stop) = self.stops.get_mut(index) {
            stop.transition = transition;
        }
        self
    }

    /// Sets every transition at once.
    #[must_use]
    pub fn all_transitions(mut self, transition: Transition) -> Self {
        for stop in &mut self.stops {
            stop.transition = transition;
        }
        self
    }

    /// Gives every stretch the same easing.
    #[must_use]
    pub fn easing(mut self, easing: Easing) -> Self {
        for stop in &mut self.stops {
            stop.transition.easing = easing;
        }
        self
    }

    /// The space (and hue method) stretches are mixed in unless their transition says otherwise. Oklab by default.
    #[must_use]
    pub fn interpolation(mut self, interpolation: Interpolation) -> Self {
        self.interpolation = interpolation;
        self
    }

    #[must_use]
    pub fn spread(mut self, spread: Spread) -> Self {
        self.spread = spread;
        self
    }

    #[must_use]
    pub fn noise(mut self, noise: Noise) -> Self {
        self.noise = Some(noise);
        self
    }

    /// Adds `amount` (about 1/255) of per-pixel noise to hide banding.
    #[must_use]
    pub fn dither(mut self, amount: f32) -> Self {
        self.dither = amount;
        self
    }

    /// Only the stops' alpha is used; the element keeps its own color (a fade or an alpha mask).
    #[must_use]
    pub fn alpha_only(mut self) -> Self {
        self.alpha_only = true;
        self
    }

    /// Freeform: the weight floor that keeps a point exactly on a node finite.
    #[must_use]
    pub fn epsilon(mut self, epsilon: f32) -> Self {
        self.epsilon = epsilon;
        self
    }

    fn to_ffi(&self) -> ffi::UiGradientSpec {
        let (two_point, start, end) = match self.two_point {
            Some((start, end)) => (true, start, end),
            None => (false, glam::vec2(0.0, 0.5), glam::vec2(1.0, 0.5)),
        };
        let noise = self.noise.unwrap_or(Noise::new(NoiseKind::Value));
        ffi::UiGradientSpec {
            shape: self.shape as u32,
            spread: self.spread as u32,
            interpolation_space: self.interpolation.space as u32,
            interpolation_hue: self.interpolation.hue as u32,
            angle: self.angle,
            center: self.center.into(),
            radius: self.radius,
            radii: self.radii.into(),
            rotation: self.rotation,
            two_point,
            start: start.into(),
            end: end.into(),
            power: self.power,
            epsilon: self.epsilon,
            mesh_rows: self.mesh.0,
            mesh_columns: self.mesh.1,
            reach_px: self.reach_px,
            max_size_px: self.max_size_px,
            clockwise: self.shape != Shape::SpiralCcw,
            alpha_only: self.alpha_only,
            dither: self.dither,
            noise_kind: if self.noise.is_some() { noise.kind as u32 } else { 0 },
            noise_scale: noise.scale,
            noise_amplitude: noise.amplitude,
            noise_octaves: noise.octaves,
            noise_seed: noise.seed,
            noise_warp: noise.warp,
            stops: self.stops.iter().map(|s| s.to_ffi()).collect(),
            nodes: self.nodes.iter().map(|n| n.to_ffi()).collect(),
        }
    }

    /// Builds the effect. Fails with the engine's reason for a gradient it cannot draw (no stops, a mesh with the wrong node count, ...).
    pub fn build(&self, options: EffectOptions) -> Result<UiEffect, String> {
        UiEffect::from_gradient(self.to_ffi(), options)
    }
}
