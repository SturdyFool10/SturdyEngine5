#pragma once

#include <Foundation/Foundation.hpp>

#pragma region Imports
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <glm/vec2.hpp>
#include <glm/vec3.hpp>
#include <glm/vec4.hpp>
#include <memory>
#include <optional>
#include <span>
#include <vector>
#pragma endregion

#include <Renderer/UI/Style.hpp>
#include <Renderer/UI/UiColor.hpp>
#include <Renderer/UI/UiEffect.hpp>

// Ready-made effects for the things UI authors reach for constantly: filters (blur, brightness, contrast, saturation, grayscale, sepia,
// hue rotation, invert, opacity), drop shadows and glows, and gradient fills. Each builds a `UiEffect` out of the engine's stock shaders
// (Shaders/ui_effect_*.slang), so they are also worked examples of the effect shader contract in UI/UiEffect.hpp. Build one once and
// assign it to any number of `ElementDecl::effect`s:
//
//     const auto shadow = UI::Effects::drop_shadow({4.0f, 6.0f}, 8.0f, glm::vec4{0.0f, 0.0f, 0.0f, 0.5f});
//     ctx.element(UI::ElementDecl{ ..., .effect = shadow });
//
// Colors are the vector types shaders use. A `glm::vec4` is straight-alpha RGBA, a `glm::vec3` the same with alpha 1, and unless a
// `ColorSpace` argument says otherwise the components are sRGB-encoded like a CSS hex color; pass `ColorSpace::Oklch` (or any other
// CSS space, UI/UiColor.hpp) to write the color in that space instead. `UI::Color` (an `Srgb`) works wherever a vector does.
//
// Colors are always blended in Oklab unless told otherwise. Gradients take a `ColorInterpolation` (the space, and for a polar space the
// hue method) for the whole gradient, and every stop can override how the gradient travels from it to the next stop.
//
// A gradient (or any effect that recolors) uses the element's own drawing as its shape: give the element an opaque background and,
// if wanted, corner radii and shapes, and the gradient fills exactly that.
namespace SFT::UI::Effects {

    namespace detail {

        template <typename T>
        void append_bytes(std::vector<std::byte> &out, const T &value) {
            const usize at = out.size();
            out.resize(at + sizeof(T));
            std::memcpy(out.data() + at, &value, sizeof(T));
        }

        /// What the effect shaders take: straight-alpha color in linear sRGB (out-of-gamut components kept; the render target clips).
        [[nodiscard]] inline glm::vec4 linear_rgba(glm::vec4 color, ColorSpace space) noexcept {
            return convert(color, space, ColorSpace::SrgbLinear);
        }

        /// A blur pass along one axis (see Shaders/ui_effect_blur.slang): `sigma` and `stride` are in the *source's* texels.
        [[nodiscard]] inline UiEffectPass blur_pass(bool horizontal, f32 sigma, f32 stride, f32 output_scale, UiEffectInput input) {
            UiEffectPass pass;
            pass.label = UString{horizontal ? "blur horizontal" : "blur vertical"};
            pass.shader_path = UString{"Shaders/ui_effect_blur.slang"};
            pass.module_name = UString{"ui_effect_blur"};
            pass.inputs = {input};
            pass.output.scale = output_scale;
            const glm::vec4 parameters{horizontal ? 1.0f : 0.0f, horizontal ? 0.0f : 1.0f, sigma, stride};
            append_bytes(pass.parameters, parameters);
            return pass;
        }

        /// The widest Gaussian (in texels) one blur pass is asked for. Beyond it the blur runs on a coarser level of the content's mip
        /// chain instead, where the same sigma covers fewer texels: the cost stays flat as the radius grows, and every texel the kernel
        /// spans is still sampled (the old fixed thirteen taps spread over a wide kernel skipped texels and banded).
        constexpr f32 kBlurMaxPassSigma = 4.0f;

        /// The two passes of a Gaussian blur of `sigma_px` surface pixels, appended to `effect`; the second pass's index is returned.
        /// A wide sigma reads a lower mip level of the group's content (the renderer builds the chain), so both passes run at that level's
        /// size with a sigma of at most `kBlurMaxPassSigma` texels (so at most 13 fetches per fragment per pass, whatever the radius) and a tap spacing of one texel.
        inline usize append_blur(UiEffect &effect, f32 sigma_px) {
            u32 level = 0;
            f32 sigma = sigma_px;
            while (sigma > kBlurMaxPassSigma && level < 12) {
                sigma *= 0.5f;
                ++level;
            }
            const f32 scale = std::ldexp(1.0f, -static_cast<int>(level));
            if (level > 0) {
                // 0 means the whole chain; otherwise make sure the chain reaches the level the first pass reads.
                if (effect.content.mip_levels != 0) {
                    effect.content.mip_levels = std::max(effect.content.mip_levels, level + 1);
                }
            }
            const usize first = effect.passes.size();
            effect.passes.push_back(blur_pass(true, sigma, 1.0f, scale,
                                              UiEffectInput{.kind = UiEffectInputKind::GroupContent, .base_mip = level, .mip_count = 1}));
            effect.passes.push_back(blur_pass(false, sigma, 1.0f, scale,
                                              UiEffectInput{.kind = UiEffectInputKind::PassOutput, .pass = static_cast<u32>(first)}));
            return first + 1;
        }

        [[nodiscard]] inline std::shared_ptr<UiEffect> shadow_like(const char *name, glm::vec2 offset, f32 blur_sigma, glm::vec4 color,
                                                                   ColorSpace space, f32 strength) {
            auto effect = std::make_shared<UiEffect>();
            effect->name = UString{name};
            const f32 sigma = std::max(blur_sigma, 0.0f);
            const usize blurred = append_blur(*effect, std::max(sigma, 0.5f));
            UiEffectPass compose;
            compose.label = UString{"compose"};
            compose.shader_path = UString{"Shaders/ui_effect_shadow.slang"};
            compose.module_name = UString{"ui_effect_shadow"};
            compose.inputs = {UiEffectInput{.kind = UiEffectInputKind::GroupContent},
                              UiEffectInput{.kind = UiEffectInputKind::PassOutput, .pass = static_cast<u32>(blurred)}};
            append_bytes(compose.parameters, linear_rgba(color, space));
            append_bytes(compose.parameters, glm::vec4{offset.x, offset.y, strength, 0.0f});
            effect->passes.push_back(std::move(compose));
            effect->outset = UiEffectOutset::all(std::ceil(3.0f * sigma + std::max(std::abs(offset.x), std::abs(offset.y)) + 2.0f));
            return effect;
        }

    } // namespace detail

    /// Filters that change an element's color as a whole. The defaults change nothing; set only what you want.
    struct ColorAdjust {
        f32 brightness = 1.0f; ///< multiplies the color; 0 is black, 1 unchanged
        f32 contrast = 1.0f;   ///< stretches around mid gray; 0 is flat gray, 1 unchanged
        f32 saturation = 1.0f; ///< 0 is gray, 1 unchanged, above 1 more vivid
        f32 grayscale = 0.0f;  ///< 0..1 blend towards grayscale
        f32 sepia = 0.0f;      ///< 0..1 blend towards sepia
        f32 invert = 0.0f;     ///< 0..1 blend towards the inverted color
        f32 hue_radians = 0.0f;
        f32 opacity = 1.0f; ///< multiplies the whole element, alpha included
    };

    [[nodiscard]] inline std::shared_ptr<UiEffect> color_adjust(const ColorAdjust &adjust) {
        auto effect = std::make_shared<UiEffect>();
        effect->name = UString{"color adjust"};
        UiEffectPass pass;
        pass.label = UString{"color adjust"};
        pass.shader_path = UString{"Shaders/ui_effect_color.slang"};
        pass.module_name = UString{"ui_effect_color"};
        pass.inputs = {UiEffectInput{.kind = UiEffectInputKind::GroupContent}};
        detail::append_bytes(pass.parameters, glm::vec4{adjust.brightness, adjust.contrast, adjust.saturation, adjust.grayscale});
        detail::append_bytes(pass.parameters, glm::vec4{adjust.sepia, adjust.invert, adjust.hue_radians, adjust.opacity});
        effect->passes.push_back(std::move(pass));
        return effect;
    }

    /// Multiplies color and alpha: a tint, and (with alpha below 1) a fade.
    [[nodiscard]] inline std::shared_ptr<UiEffect> tint(glm::vec4 color, ColorSpace space = ColorSpace::Srgb) {
        auto effect = std::make_shared<UiEffect>();
        effect->name = UString{"tint"};
        UiEffectPass pass;
        pass.label = UString{"tint"};
        pass.shader_path = UString{"Shaders/ui_effect_tint.slang"};
        pass.module_name = UString{"ui_effect_tint"};
        pass.inputs = {UiEffectInput{.kind = UiEffectInputKind::GroupContent}};
        detail::append_bytes(pass.parameters, detail::linear_rgba(color, space));
        detail::append_bytes(pass.parameters, glm::vec4{0.0f});
        effect->passes.push_back(std::move(pass));
        return effect;
    }
    [[nodiscard]] inline std::shared_ptr<UiEffect> tint(glm::vec3 color, ColorSpace space = ColorSpace::Srgb) {
        return tint(glm::vec4{color, 1.0f}, space);
    }
    [[nodiscard]] inline std::shared_ptr<UiEffect> tint(const Color &color) { return tint(color.vec4(), ColorSpace::Srgb); }

    /// A Gaussian blur of `sigma_px` surface pixels over the element and everything in it (CSS `filter: blur()`), spreading outside the
    /// element by about three sigma.
    [[nodiscard]] inline std::shared_ptr<UiEffect> blur(f32 sigma_px) {
        auto effect = std::make_shared<UiEffect>();
        effect->name = UString{"blur"};
        const f32 sigma = std::max(sigma_px, 0.5f);
        detail::append_blur(*effect, sigma);
        effect->outset = UiEffectOutset::all(std::ceil(3.0f * sigma + 2.0f));
        return effect;
    }

    /// Puts an element and everything inside it in a later layer: drawn in its own overlay pass above the lower layers (see
    /// `UiSurface::finish_overlays`), where an effect (`frosted_glass`, any pass that reads `Backdrop`) sees what they drew. Combine with
    /// an effect by setting `UiEffect::layer` on it instead. A layer has no cost of its own beyond the extra pass.
    [[nodiscard]] inline std::shared_ptr<UiEffect> layer(u8 index = 1) {
        auto effect = std::make_shared<UiEffect>();
        effect->name = UString{"layer"};
        effect->layer = index;
        return effect;
    }

    /// A 2D transform (CSS `transform` + `transform-origin`): the element and everything in it is drawn scaled, then rotated, then moved
    /// by `translate` pixels, about `origin` (0..1 across the element's box; the center by default). The layout is unchanged and so is
    /// hit testing: this is a visual transform. `angle_radians` grows clockwise (y points down). Anything the transform moves outside the
    /// element's box needs room to be drawn in: give `max_box_size` (the largest box the effect will be used on, in pixels) to size that
    /// room exactly, or leave it zero to let the effect draw anywhere on the surface (simpler, uses a surface-sized image).
    [[nodiscard]] inline std::shared_ptr<UiEffect> transform(glm::vec2 translate, f32 angle_radians = 0.0f, glm::vec2 scale = glm::vec2{1.0f},
                                                               glm::vec2 origin = glm::vec2{0.5f}, glm::vec2 max_box_size = glm::vec2{0.0f}) {
        auto effect = std::make_shared<UiEffect>();
        effect->name = UString{"transform"};
        effect->transform = UiTransform2D{.translate = translate, .angle_radians = angle_radians, .scale = scale, .origin = origin};
        const f32 c = std::cos(angle_radians);
        const f32 s = std::sin(angle_radians);
        // Forward linear part L = R * S (scale first, then rotate); the shader needs its inverse.
        const f32 l00 = c * scale.x, l01 = -s * scale.y, l10 = s * scale.x, l11 = c * scale.y;
        const f32 det = l00 * l11 - l01 * l10;
        const f32 safe = std::abs(det) < 1e-12f ? 1e-12f : det;
        const glm::vec4 inverse{l11 / safe, -l01 / safe, -l10 / safe, l00 / safe};
        UiEffectPass pass;
        pass.label = UString{"transform"};
        pass.shader_path = UString{"Shaders/ui_effect_transform.slang"};
        pass.module_name = UString{"ui_effect_transform"};
        pass.inputs = {UiEffectInput{.kind = UiEffectInputKind::GroupContent}};
        detail::append_bytes(pass.parameters, inverse);
        detail::append_bytes(pass.parameters, glm::vec4{translate.x, translate.y, origin.x, origin.y});
        effect->passes.push_back(std::move(pass));
        if (max_box_size.x > 0.0f && max_box_size.y > 0.0f) {
            // Where the box's corners end up, relative to the box: the bounding box of that is the room the result needs.
            const glm::vec2 corners[4] = {{0.0f, 0.0f}, {max_box_size.x, 0.0f}, {0.0f, max_box_size.y}, max_box_size};
            const glm::vec2 pivot = max_box_size * origin;
            glm::vec2 low{0.0f};
            glm::vec2 high = max_box_size;
            for (const glm::vec2 &corner : corners) {
                const glm::vec2 d = corner - pivot;
                const glm::vec2 moved = pivot + glm::vec2{l00 * d.x + l01 * d.y, l10 * d.x + l11 * d.y} + translate;
                low = glm::min(low, moved);
                high = glm::max(high, moved);
            }
            effect->outset = UiEffectOutset{std::ceil(-low.x) + 1.0f, std::ceil(high.x - max_box_size.x) + 1.0f, std::ceil(-low.y) + 1.0f,
                                            std::ceil(high.y - max_box_size.y) + 1.0f};
        } else {
            effect->clip_to_bounds = false;
        }
        return effect;
    }

    namespace detail {
        [[nodiscard]] inline std::shared_ptr<UiEffect> clip_effect(const char *name, f32 mode, f32 points, f32 radius, glm::vec4 a,
                                                                   const glm::vec4 (&rows)[3]) {
            auto effect = std::make_shared<UiEffect>();
            effect->name = UString{name};
            UiEffectPass pass;
            pass.label = UString{name};
            pass.shader_path = UString{"Shaders/ui_effect_clip_path.slang"};
            pass.module_name = UString{"ui_effect_clip_path"};
            pass.inputs = {UiEffectInput{.kind = UiEffectInputKind::GroupContent}};
            append_bytes(pass.parameters, glm::vec4{mode, points, radius, 0.0f});
            append_bytes(pass.parameters, a);
            for (const glm::vec4 &row : rows) {
                append_bytes(pass.parameters, row);
            }
            effect->passes.push_back(std::move(pass));
            return effect;
        }
    } // namespace detail

    /// CSS `clip-path: inset(...)`: cuts the element to its box shrunk by the given pixels on each side, with rounded corners of `radius`.
    [[nodiscard]] inline std::shared_ptr<UiEffect> clip_inset(f32 top, f32 right, f32 bottom, f32 left, f32 radius = 0.0f) {
        const glm::vec4 none[3]{};
        auto effect = detail::clip_effect("clip inset", 0.0f, 0.0f, radius, glm::vec4{top, right, bottom, left}, none);
        effect->clip_shape = UiClipShape{.kind = UiClipShape::Kind::Inset, .inset = {top, right, bottom, left}, .radius = radius};
        return effect;
    }

    /// CSS `clip-path: circle(...)`: a circle of `radius_px` centered at (`center.x`, `center.y`) across the box (0..1; 0.5, 0.5 is the middle).
    [[nodiscard]] inline std::shared_ptr<UiEffect> clip_circle(f32 radius_px, glm::vec2 center = glm::vec2{0.5f}) {
        const glm::vec4 none[3]{};
        auto effect = detail::clip_effect("clip circle", 1.0f, 0.0f, 0.0f, glm::vec4{center.x, center.y, radius_px, 0.0f}, none);
        effect->clip_shape = UiClipShape{.kind = UiClipShape::Kind::Circle, .radius = radius_px, .center = center};
        return effect;
    }

    /// CSS `clip-path: ellipse(...)`: radii in pixels, center across the box (0..1).
    [[nodiscard]] inline std::shared_ptr<UiEffect> clip_ellipse(glm::vec2 radii_px, glm::vec2 center = glm::vec2{0.5f}) {
        const glm::vec4 none[3]{};
        auto effect = detail::clip_effect("clip ellipse", 2.0f, 0.0f, 0.0f, glm::vec4{center.x, center.y, radii_px.x, radii_px.y}, none);
        effect->clip_shape = UiClipShape{.kind = UiClipShape::Kind::Ellipse, .center = center, .radii = radii_px};
        return effect;
    }

    /// CSS `clip-path: polygon(...)`: three to six points across the box (0..1 on each axis, y down). More points are ignored.
    [[nodiscard]] inline std::shared_ptr<UiEffect> clip_polygon(std::span<const glm::vec2> points) {
        glm::vec4 rows[3]{};
        const usize count = std::min<usize>(points.size(), 6);
        for (usize i = 0; i < count; ++i) {
            glm::vec4 &row = rows[i / 2];
            (i % 2 == 0 ? row.x : row.z) = points[i].x;
            (i % 2 == 0 ? row.y : row.w) = points[i].y;
        }
        auto effect = detail::clip_effect("clip polygon", 3.0f, static_cast<f32>(std::max<usize>(count, 3)), 0.0f, glm::vec4{0.0f}, rows);
        UiClipShape shape{.kind = UiClipShape::Kind::Polygon};
        for (usize i = 0; i < count; ++i) {
            shape.points[i] = points[i];
        }
        shape.point_count = static_cast<u32>(count);
        effect->clip_shape = shape;
        return effect;
    }

    /// Clips to the element's own box with corner radii (surface pixels: top left, top right, bottom left, bottom right) and corner profiles
    /// (`pack_corner_shapes`): what `ClipConfig::follow_corners` builds.
    [[nodiscard]] inline std::shared_ptr<UiEffect> clip_box(glm::vec4 radii_px, u32 shape_codes) {
        auto effect = std::make_shared<UiEffect>();
        effect->name = UString{"clip box"};
        UiEffectPass pass;
        pass.label = UString{"clip box"};
        pass.shader_path = UString{"Shaders/ui_effect_clip_box.slang"};
        pass.module_name = UString{"ui_effect_clip_box"};
        pass.inputs = {UiEffectInput{.kind = UiEffectInputKind::GroupContent}};
        detail::append_bytes(pass.parameters, radii_px);
        detail::append_bytes(pass.parameters, glm::vec4{static_cast<f32>(shape_codes & 0xFFu), static_cast<f32>((shape_codes >> 8u) & 0xFFu),
                                                          static_cast<f32>((shape_codes >> 16u) & 0xFFu), static_cast<f32>((shape_codes >> 24u) & 0xFFu)});
        effect->passes.push_back(std::move(pass));
        effect->clip_shape = UiClipShape{.kind = UiClipShape::Kind::RoundedBox, .corner_radii = radii_px, .corner_codes = shape_codes};
        return effect;
    }

    /// `base` (may be null) followed by the passes of `clip`: the clip's passes read what the base's last pass produced (or the element's content
    /// when there is no base). The result keeps the base's composite, opacity, outset, layer and transform, and the clip's shape for hit testing.
    [[nodiscard]] inline std::shared_ptr<UiEffect> then_clip(const std::shared_ptr<const UiEffect> &base, const UiEffect &clip) {
        auto out = base ? std::make_shared<UiEffect>(*base) : std::make_shared<UiEffect>();
        if (!base) {
            out->name = clip.name;
        }
        const usize first = out->passes.size();
        for (usize i = 0; i < clip.passes.size(); ++i) {
            UiEffectPass pass = clip.passes[i];
            if (first > 0 && i == 0 && !pass.inputs.empty() && pass.inputs.front().kind == UiEffectInputKind::GroupContent) {
                pass.inputs.front() = UiEffectInput{.kind = UiEffectInputKind::PassOutput, .pass = static_cast<u32>(first - 1)};
            } else {
                for (UiEffectInput &input : pass.inputs) {
                    if (input.kind == UiEffectInputKind::PassOutput) {
                        input.pass += static_cast<u32>(first);
                    }
                }
            }
            out->passes.push_back(std::move(pass));
        }
        if (clip.clip_shape) {
            out->clip_shape = clip.clip_shape;
        }
        return out;
    }

    namespace detail {
        [[nodiscard]] inline std::shared_ptr<UiEffect> mask_effect(const char *name, f32 mode, bool invert, bool luminance, glm::vec4 ramp,
                                                                   glm::vec2 place, std::optional<Renderer::TextureHandle> texture) {
            auto effect = std::make_shared<UiEffect>();
            effect->name = UString{name};
            UiEffectPass pass;
            pass.label = UString{name};
            pass.shader_path = UString{"Shaders/ui_effect_mask.slang"};
            pass.module_name = UString{"ui_effect_mask"};
            pass.inputs = {UiEffectInput{.kind = UiEffectInputKind::GroupContent}};
            if (texture) {
                pass.inputs.push_back(UiEffectInput{.kind = UiEffectInputKind::Texture, .texture = *texture});
            } else {
                // A pass reads the same number of inputs whatever the mode, so the shader's second texture is always bound.
                pass.inputs.push_back(UiEffectInput{.kind = UiEffectInputKind::GroupContent});
            }
            append_bytes(pass.parameters, glm::vec4{mode, invert ? 1.0f : 0.0f, luminance ? 1.0f : 0.0f, 0.0f});
            append_bytes(pass.parameters, ramp);
            append_bytes(pass.parameters, glm::vec4{place.x, place.y, 0.0f, 0.0f});
            effect->passes.push_back(std::move(pass));
            return effect;
        }
    } // namespace detail

    /// CSS `mask-image: linear-gradient(...)` in alpha only: the element is multiplied by an alpha that runs from `alpha_start` at
    /// `start` to `alpha_end` at `end` (0..1 along the gradient line) and holds beyond them. `angle_radians` 0 runs left to right and grows
    /// clockwise. Fading an element out toward an edge is (angle 0, 1, 0, 0.6, 1).
    [[nodiscard]] inline std::shared_ptr<UiEffect> mask_linear(f32 angle_radians, f32 alpha_start, f32 alpha_end, f32 start = 0.0f, f32 end = 1.0f,
                                                               bool invert = false) {
        auto effect = detail::mask_effect("mask linear", 0.0f, invert, false, glm::vec4{angle_radians, alpha_start, alpha_end, 0.0f}, {start, end}, std::nullopt);
        effect->mask = UiMaskShape{.angle_radians = angle_radians, .alpha_start = alpha_start, .alpha_end = alpha_end, .start = start, .end = end, .invert = invert};
        return effect;
    }

    /// CSS `mask-image: url(...)`: the element is multiplied by the image's alpha (or its luminance), the image stretched across the
    /// element's box. `invert` keeps what the mask hides.
    [[nodiscard]] inline std::shared_ptr<UiEffect> mask_image(Renderer::TextureHandle texture, bool use_luminance = false, bool invert = false) {
        auto effect = detail::mask_effect("mask image", 1.0f, invert, use_luminance, glm::vec4{0.0f}, {0.0f, 1.0f}, texture);
        effect->mask = UiMaskShape{.image = true, .invert = invert, .texture = texture, .luminance = use_luminance};
        return effect;
    }

    /// Frosted glass (CSS `backdrop-filter: blur()`): fills the element's shape with a blurred copy of what is behind it, mixed toward
    /// `tint_color` (linear-light sRGB components) by `tint_strength`, and draws the element's own content on top. `saturation` scales
    /// the backdrop's color (1 = unchanged). Needs a UI that has a backdrop: a top-level element of an overlay drawn over a scene or
    /// earlier overlay.
    [[nodiscard]] inline std::shared_ptr<UiEffect> frosted_glass(f32 radius_px, glm::vec3 tint_color = glm::vec3{1.0f},
                                                                   f32 tint_strength = 0.15f, f32 saturation = 1.0f) {
        auto effect = std::make_shared<UiEffect>();
        effect->name = UString{"frosted glass"};
        UiEffectPass pass;
        pass.label = UString{"frosted glass"};
        pass.shader_path = UString{"Shaders/ui_effect_frosted.slang"};
        pass.module_name = UString{"ui_effect_frosted"};
        pass.inputs = {UiEffectInput{.kind = UiEffectInputKind::Backdrop}, UiEffectInput{.kind = UiEffectInputKind::GroupContent}};
        detail::append_bytes(pass.parameters, glm::vec4{tint_color, tint_strength});
        detail::append_bytes(pass.parameters, glm::vec4{radius_px, saturation, 0.0f, 0.0f});
        effect->passes.push_back(std::move(pass));
        return effect;
    }

    /// A wide blur at a fixed, small cost: the element's content gets a mip chain and one pass reads it at the level whose texels are about
    /// as wide as `sigma_px` calls for. Use this for large radii (a frosted-glass panel, a big glow source); `blur` is better for small
    /// radii, where this one is blockier. Spreads outside the element by about three sigma.
    [[nodiscard]] inline std::shared_ptr<UiEffect> fast_blur(f32 sigma_px) {
        auto effect = std::make_shared<UiEffect>();
        effect->name = UString{"fast blur"};
        const f32 sigma = std::max(sigma_px, 1.0f);
        effect->content.mip_levels = 0; // the whole chain: any radius the surface can hold
        UiEffectPass pass;
        pass.label = UString{"mip blur"};
        pass.shader_path = UString{"Shaders/ui_effect_mipblur.slang"};
        pass.module_name = UString{"ui_effect_mipblur"};
        pass.inputs = {UiEffectInput{.kind = UiEffectInputKind::GroupContent}};
        // A box of width w has sigma w / sqrt(12), and level L's texels are 2^L pixels wide.
        const f32 level = std::max(0.0f, std::log2(sigma * 3.4641016f));
        detail::append_bytes(pass.parameters, glm::vec4{level, 0.5f, 0.0f, 0.0f});
        effect->passes.push_back(std::move(pass));
        effect->outset = UiEffectOutset::all(std::ceil(3.0f * sigma + 2.0f));
        return effect;
    }

    /// A soft shadow shaped like the element (CSS `box-shadow` / `drop-shadow()`): the element's silhouette blurred by `blur_sigma`
    /// pixels, colored `color`, moved by `offset` pixels, and drawn under the element. `strength` scales how dense it is (1 as is).
    [[nodiscard]] inline std::shared_ptr<UiEffect> drop_shadow(glm::vec2 offset, f32 blur_sigma, glm::vec4 color, f32 strength = 1.0f,
                                                               ColorSpace space = ColorSpace::Srgb) {
        return detail::shadow_like("drop shadow", offset, blur_sigma, color, space, strength);
    }
    [[nodiscard]] inline std::shared_ptr<UiEffect> drop_shadow(glm::vec2 offset, f32 blur_sigma, glm::vec3 color, f32 strength = 1.0f,
                                                               ColorSpace space = ColorSpace::Srgb) {
        return drop_shadow(offset, blur_sigma, glm::vec4{color, 1.0f}, strength, space);
    }
    [[nodiscard]] inline std::shared_ptr<UiEffect> drop_shadow(glm::vec2 offset, f32 blur_sigma, const Color &color, f32 strength = 1.0f) {
        return drop_shadow(offset, blur_sigma, color.vec4(), strength, ColorSpace::Srgb);
    }

    /// A halo of `color` around the element's shape, `radius_sigma` pixels soft. A shadow with no offset and a dense core.
    [[nodiscard]] inline std::shared_ptr<UiEffect> glow(glm::vec4 color, f32 radius_sigma, f32 strength = 2.0f, ColorSpace space = ColorSpace::Srgb) {
        return detail::shadow_like("glow", glm::vec2{0.0f}, radius_sigma, color, space, strength);
    }
    [[nodiscard]] inline std::shared_ptr<UiEffect> glow(glm::vec3 color, f32 radius_sigma, f32 strength = 2.0f, ColorSpace space = ColorSpace::Srgb) {
        return glow(glm::vec4{color, 1.0f}, radius_sigma, strength, space);
    }
    [[nodiscard]] inline std::shared_ptr<UiEffect> glow(const Color &color, f32 radius_sigma, f32 strength = 2.0f) {
        return glow(color.vec4(), radius_sigma, strength, ColorSpace::Srgb);
    }

    /// A ring around the element's shape, `width` pixels wide and starting `offset` pixels out from its edge (CSS `outline` with
    /// `outline-offset`). Follows the shape: corner radii and shapes, an image's alpha, text.
    [[nodiscard]] inline std::shared_ptr<UiEffect> outline(f32 width, glm::vec4 color, f32 offset = 0.0f, ColorSpace space = ColorSpace::Srgb) {
        auto effect = std::make_shared<UiEffect>();
        effect->name = UString{"outline"};
        UiEffectPass pass;
        pass.label = UString{"outline"};
        pass.shader_path = UString{"Shaders/ui_effect_outline.slang"};
        pass.module_name = UString{"ui_effect_outline"};
        pass.inputs = {UiEffectInput{.kind = UiEffectInputKind::GroupContent}};
        detail::append_bytes(pass.parameters, detail::linear_rgba(color, space));
        detail::append_bytes(pass.parameters, glm::vec4{std::max(width, 0.0f), std::max(offset, 0.0f), 0.0f, 0.0f});
        effect->passes.push_back(std::move(pass));
        effect->outset = UiEffectOutset::all(std::ceil(std::max(width, 0.0f) + std::max(offset, 0.0f) + 2.0f));
        return effect;
    }
    [[nodiscard]] inline std::shared_ptr<UiEffect> outline(f32 width, glm::vec3 color, f32 offset = 0.0f, ColorSpace space = ColorSpace::Srgb) {
        return outline(width, glm::vec4{color, 1.0f}, offset, space);
    }
    [[nodiscard]] inline std::shared_ptr<UiEffect> outline(f32 width, const Color &color, f32 offset = 0.0f) {
        return outline(width, color.vec4(), offset, ColorSpace::Srgb);
    }

    /// A shadow inside the element's shape, darkest along its edges (CSS `box-shadow: inset`), `blur_sigma` pixels soft and moved by
    /// `offset`. `strength` scales how dense it is.
    [[nodiscard]] inline std::shared_ptr<UiEffect> inset_shadow(glm::vec2 offset, f32 blur_sigma, glm::vec4 color, f32 strength = 1.0f,
                                                                ColorSpace space = ColorSpace::Srgb) {
        auto effect = std::make_shared<UiEffect>();
        effect->name = UString{"inset shadow"};
        const usize blurred = detail::append_blur(*effect, std::max(blur_sigma, 0.5f));
        UiEffectPass compose;
        compose.label = UString{"compose"};
        compose.shader_path = UString{"Shaders/ui_effect_inset_shadow.slang"};
        compose.module_name = UString{"ui_effect_inset_shadow"};
        compose.inputs = {UiEffectInput{.kind = UiEffectInputKind::GroupContent},
                          UiEffectInput{.kind = UiEffectInputKind::PassOutput, .pass = static_cast<u32>(blurred)}};
        detail::append_bytes(compose.parameters, detail::linear_rgba(color, space));
        detail::append_bytes(compose.parameters, glm::vec4{offset.x, offset.y, strength, 0.0f});
        effect->passes.push_back(std::move(compose));
        // The blur must see the transparent surroundings or the shadow would not darken the edges: a little room beyond the box.
        effect->outset = UiEffectOutset::all(std::ceil(3.0f * std::max(blur_sigma, 0.5f) + 2.0f));
        return effect;
    }
    [[nodiscard]] inline std::shared_ptr<UiEffect> inset_shadow(glm::vec2 offset, f32 blur_sigma, glm::vec3 color, f32 strength = 1.0f,
                                                                ColorSpace space = ColorSpace::Srgb) {
        return inset_shadow(offset, blur_sigma, glm::vec4{color, 1.0f}, strength, space);
    }
    [[nodiscard]] inline std::shared_ptr<UiEffect> inset_shadow(glm::vec2 offset, f32 blur_sigma, const Color &color, f32 strength = 1.0f) {
        return inset_shadow(offset, blur_sigma, color.vec4(), strength, ColorSpace::Srgb);
    }

    /// How a gradient's progress between two stops is shaped before the colors are mixed (the values are the ids the gradient shader
    /// reads; see Shaders/gradient_common.slang).
    enum class GradientEasing : u8 {
        Linear,
        Smoothstep,
        Sine,        ///< ease in-out, a half cosine
        Cubic,       ///< ease in-out
        CubicBezier, ///< CSS `cubic-bezier(x1, y1, x2, y2)` with `GradientTransition::bezier`
        Step,        ///< the first color until the middle of the segment, then the second
        CubicIn,
        CubicOut,
    };

    /// How the gradient travels from one stop to the next. Every field left at its default means "as the gradient says".
    struct GradientTransition {
        /// The space (and hue method) the two colors are mixed in. Unset: the gradient's own interpolation.
        std::optional<ColorInterpolation> interpolation{};
        GradientEasing easing = GradientEasing::Linear;
        /// Control points (x1, y1, x2, y2) of `GradientEasing::CubicBezier`; the default is CSS `ease`.
        glm::vec4 bezier{0.25f, 0.1f, 0.25f, 1.0f};
        /// Where the halfway color sits along the segment, 0..1 (CSS color-hint); 0.5 is the plain midpoint.
        f32 midpoint = 0.5f;
    };

    /// How many levels of its pyramid a bloom is made of, at the most and by default (each is half the size of the one before).
    inline constexpr u32 kBloomMaxLevels = 7;
    inline constexpr u32 kBloomDefaultLevels = 5;

    /// A bloom of what the element draws (and everything inside it): the engine's own bloom (`add_bloom_passes`, Shaders/fullscreen_bloom.slang -- a Karis-weighted
    /// 13-tap prefilter, a progressive 13-tap downsample pyramid, tent reconstruction with a scatter mix) made of effect passes, so it runs on one part of the interface,
    /// drawn off-screen, instead of on the whole frame. Every pixel of the element lights the pixels around it in its own color (a gradient name has a gradient halo),
    /// added to the element as it is drawn (premultiplied, so the halo is a translucent light, not a rectangle).
    ///
    /// `intensity` is how much of the blurred copy is added (1 adds as much light as the element has), `scatter` 0..1 how far it spreads (0 stays tight, 1 reaches the whole
    /// pyramid), `levels` how many halvings (1..`kBloomMaxLevels`; the halo reaches about 2^(levels+1) pixels). `threshold` 0 is *no threshold*: the whole element blooms,
    /// which is the point -- which parts bloom is chosen by what is put inside the element, not by brightness. A threshold above 0 keeps only what is brighter than it
    /// (in the element's linear color), softened by `soft_knee`, as the scene bloom does.
    ///
    /// With `halo_only` the result is the halo alone, added as light (`Additive`) to what is under it: for an element that is drawn in place as it is, with this effect on a copy
    /// of it in a later layer (`UiEffect::layer`), so the glow lies over everything drawn after the element and not only over what was drawn before it.
    [[nodiscard]] inline std::shared_ptr<UiEffect> bloom(f32 intensity = 0.8f, f32 scatter = 0.7f, u32 levels = kBloomDefaultLevels, f32 threshold = 0.0f,
                                                         f32 soft_knee = 0.5f, bool halo_only = false) {
        auto effect = std::make_shared<UiEffect>();
        effect->name = UString{"bloom"};
        levels = std::clamp(levels, 1u, kBloomMaxLevels);
        const glm::vec4 a{std::max(threshold, 0.0f), std::clamp(soft_knee, 0.0f, 1.0f), std::clamp(scatter, 0.0f, 1.0f), std::max(intensity, 0.0f)};
        const glm::vec4 b{halo_only ? 1.0f : 0.0f, 0.0f, 0.0f, 0.0f};
        const auto make_pass = [&](const char *label, const char *entry, std::vector<UiEffectInput> inputs, f32 scale) {
            UiEffectPass pass;
            pass.label = UString{label};
            pass.shader_path = UString{"Shaders/ui_effect_bloom.slang"};
            pass.module_name = UString{"ui_effect_bloom"};
            pass.fragment_entry_point = UString{entry};
            // The shader declares both textures for every entry point and a pass is checked against all of them, so a pass that reads one still binds a second (the same one).
            if (inputs.size() == 1) inputs.push_back(inputs.front());
            pass.inputs = std::move(inputs);
            pass.output.scale = scale;
            detail::append_bytes(pass.parameters, a);
            detail::append_bytes(pass.parameters, b);
            return pass;
        };
        // Down: level 0 from the content (the Karis step, and the threshold), level n from level n-1.
        std::vector<u32> down(levels);
        for (u32 level = 0; level < levels; ++level) {
            down[level] = static_cast<u32>(effect->passes.size());
            const UiEffectInput source = level == 0 ? UiEffectInput{.kind = UiEffectInputKind::GroupContent}
                                                    : UiEffectInput{.kind = UiEffectInputKind::PassOutput, .pass = down[level - 1]};
            effect->passes.push_back(make_pass(level == 0 ? "bloom prefilter" : "bloom downsample", level == 0 ? "prefilterMain" : "downsampleMain", {source},
                                               std::ldexp(1.0f, -static_cast<int>(level + 1))));
        }
        // Up: from the coarsest level back to level 0, each mixing the reconstructed coarser level into the one of its own size.
        u32 reconstructed = down[levels - 1];
        for (u32 level = levels - 1; level-- > 0;) {
            const u32 index = static_cast<u32>(effect->passes.size());
            effect->passes.push_back(make_pass("bloom upsample", "upsampleMain",
                                               {UiEffectInput{.kind = UiEffectInputKind::PassOutput, .pass = reconstructed},
                                                UiEffectInput{.kind = UiEffectInputKind::PassOutput, .pass = down[level]}},
                                               std::ldexp(1.0f, -static_cast<int>(level + 1))));
            reconstructed = index;
        }
        // The element and its halo.
        effect->passes.push_back(make_pass("bloom composite", "compositeMain",
                                           {UiEffectInput{.kind = UiEffectInputKind::GroupContent},
                                            UiEffectInput{.kind = UiEffectInputKind::PassOutput, .pass = reconstructed}},
                                           1.0f));
        // The halo reaches about 2^(levels + 2) pixels (the coarsest level is 2^-levels of the size and its kernel reaches a few of its own texels), and it is not cut off by the
        // clip of what holds the element: a glow spreads over whatever is around it.
        effect->outset = UiEffectOutset::all(std::ldexp(1.0f, static_cast<int>(levels) + 2));
        effect->bleed = true;
        if (halo_only) {
            effect->composite = UiEffectBlend::Additive;
        }
        return effect;
    }

    /// One color stop of a gradient.
    struct GradientStop {
        /// Straight-alpha components in `space`.
        glm::vec4 color{1.0f};
        /// Where along the gradient, normally 0..1; the stops must be in ascending order (positions outside 0..1 are fine: the ends hold).
        f32 position = 0.0f;
        /// The space `color` is written in. sRGB for a hex-style color; `Oklch`, `DisplayP3`, ... for a color in that space.
        ColorSpace space = ColorSpace::Srgb;
        /// How the gradient travels from this stop to the next one, when that differs from the gradient's own interpolation.
        /// (`transition.interpolation`, when set, wins over this.)
        std::optional<ColorInterpolation> toward_next{};
        /// The full control of the stretch from this stop to the next: space, hue method, easing, midpoint. Unused on the last stop.
        GradientTransition transition{};

        constexpr GradientStop() noexcept = default;
        constexpr GradientStop(glm::vec4 stop_color, f32 stop_position, ColorSpace stop_space = ColorSpace::Srgb,
                               std::optional<ColorInterpolation> to_next = std::nullopt) noexcept
            : color(stop_color), position(stop_position), space(stop_space), toward_next(to_next) {}
        constexpr GradientStop(glm::vec3 stop_color, f32 stop_position, ColorSpace stop_space = ColorSpace::Srgb,
                               std::optional<ColorInterpolation> to_next = std::nullopt) noexcept
            : color(stop_color, 1.0f), position(stop_position), space(stop_space), toward_next(to_next) {}
        constexpr GradientStop(const Color &stop_color, f32 stop_position, std::optional<ColorInterpolation> to_next = std::nullopt) noexcept
            : color(stop_color.vec4()), position(stop_position), space(ColorSpace::Srgb), toward_next(to_next) {}
    };

} // namespace SFT::UI::Effects

// The gradient maker (`Gradient`, and `linear_gradient` / `radial_gradient` / `conic_gradient` on top of it) lives in its own header;
// included here so `UiEffectLibrary.hpp` stays the one include for every effect.
#include <Renderer/UI/UiGradient.hpp>
