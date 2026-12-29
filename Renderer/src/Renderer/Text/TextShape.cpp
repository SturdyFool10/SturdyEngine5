#include <Renderer/Text/TextShape.hpp>

#pragma region Imports
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <unordered_map>
#pragma endregion

#include <glm/geometric.hpp>

namespace SFT::Text {

    namespace {

        const Font *font_for_id(const FontStack &fonts, u64 font_id) noexcept {
            if (font_id == fonts.primary_font_id) {
                return fonts.primary;
            }
            if (font_id == fonts.emoji_font_id && fonts.emoji != nullptr) {
                return fonts.emoji;
            }
            for (const FallbackFont &fallback : fonts.fallbacks) {
                if (fallback.font_id == font_id) {
                    return fallback.font;
                }
            }
            return fonts.primary;
        }

        void include(glm::vec4 &bounds, bool &valid, glm::vec2 point) noexcept {
            if (!valid) {
                bounds = glm::vec4{point.x, point.y, point.x, point.y};
                valid = true;
                return;
            }
            bounds = glm::vec4{std::min(bounds.x, point.x), std::min(bounds.y, point.y), std::max(bounds.z, point.x), std::max(bounds.w, point.y)};
        }

        void refresh_bounds(TextVectorShape &shape) {
            shape.has_bounds = false;
            for (VectorGlyph &glyph : shape.glyphs) {
                glyph.has_bounds = false;
                for (const Contour &contour : glyph.contours) {
                    for (const OutlineSegment &segment : contour) {
                        include(glyph.bounds, glyph.has_bounds, segment.to);
                        if (segment.kind == OutlineSegmentKind::QuadTo || segment.kind == OutlineSegmentKind::CubicTo) {
                            include(glyph.bounds, glyph.has_bounds, segment.control1);
                        }
                        if (segment.kind == OutlineSegmentKind::CubicTo) {
                            include(glyph.bounds, glyph.has_bounds, segment.control2);
                        }
                    }
                }
                if (glyph.has_bounds) {
                    include(shape.bounds, shape.has_bounds, glm::vec2{glyph.bounds.x, glyph.bounds.y});
                    include(shape.bounds, shape.has_bounds, glm::vec2{glyph.bounds.z, glyph.bounds.w});
                }
            }
        }

        f32 signed_area_of(const vector<glm::vec2> &points) noexcept {
            f32 twice = 0.0f;
            for (usize i = 0; i < points.size(); ++i) {
                const glm::vec2 a = points[i];
                const glm::vec2 b = points[(i + 1) % points.size()];
                twice += a.x * b.y - b.x * a.y;
            }
            return twice * 0.5f;
        }

        bool contains_point(const vector<glm::vec2> &polygon, glm::vec2 p) noexcept {
            bool inside = false;
            for (usize i = 0, j = polygon.size() - 1; i < polygon.size(); j = i++) {
                const glm::vec2 a = polygon[i];
                const glm::vec2 b = polygon[j];
                if (((a.y > p.y) != (b.y > p.y)) && (p.x < (b.x - a.x) * (p.y - a.y) / (b.y - a.y) + a.x)) {
                    inside = !inside;
                }
            }
            return inside;
        }

    } // namespace

    TextExpected<TextVectorShape> text_vector_shape(const FontStack &fonts, const ustr &text, const TextLayoutOptions &options) {
        auto layout = layout_text(fonts, text, options);
        if (!layout) {
            return unexpected(layout.error());
        }

        TextVectorShape shape;
        shape.ascender = layout->ascender_em;
        shape.descender = layout->descender_em;
        shape.line_height = layout->line_height_em;
        shape.line_count = layout->lines.size();
        shape.advance_width = layout->width_em;

        // Outlines are fetched once per (font, glyph): a paragraph repeats its letters.
        struct Key {
            u64 font;
            u32 glyph;
            bool operator==(const Key &) const = default;
        };
        struct KeyHash {
            usize operator()(const Key &key) const noexcept { return static_cast<usize>(key.font * 0x9E3779B97F4A7C15ull ^ key.glyph); }
        };
        std::unordered_map<Key, GlyphOutline, KeyHash> outlines;

        for (usize line_index = 0; line_index < layout->lines.size(); ++line_index) {
            const LaidOutLine &line = layout->lines[line_index];
            const f32 baseline = -static_cast<f32>(line_index) * layout->line_height_em;
            for (const ShapedRun &run : line.shaped.runs) {
                const Font *font = font_for_id(fonts, run.font_id);
                const f32 units = static_cast<f32>(std::max(run.units_per_em, 1u));
                f32 pen = line.offset_em + run.pen_origin_em;
                f32 pen_y = 0.0f;
                for (const PositionedGlyph &glyph : run.glyphs) {
                    VectorGlyph out;
                    out.glyph_id = glyph.glyph_id;
                    out.cluster = glyph.cluster;
                    out.line = line_index;
                    out.font_id = run.font_id;
                    out.is_color = glyph.is_color || run.is_color;
                    out.origin = glm::vec2{pen + glyph.x_offset / units, baseline + pen_y + glyph.y_offset / units};
                    pen += glyph.x_advance / units;
                    pen_y += glyph.y_advance / units;

                    if (font != nullptr && *font) {
                        const Key key{run.font_id, glyph.glyph_id};
                        auto cached = outlines.find(key);
                        if (cached == outlines.end()) {
                            auto outline = glyph_outline(*font, glyph.glyph_id);
                            cached = outlines.emplace(key, outline ? std::move(*outline) : GlyphOutline{}).first;
                        }
                        const f32 scale = 1.0f / static_cast<f32>(std::max(font->units_per_em(), 1u));
                        for (const Contour &source : cached->second.contours) {
                            Contour contour = source;
                            for (OutlineSegment &segment : contour) {
                                segment.control1 = segment.control1 * scale + out.origin;
                                segment.control2 = segment.control2 * scale + out.origin;
                                segment.to = segment.to * scale + out.origin;
                            }
                            out.contours.push_back(std::move(contour));
                        }
                    }
                    shape.glyphs.push_back(std::move(out));
                }
            }
        }
        refresh_bounds(shape);
        return shape;
    }

    vector<glm::vec2> flatten_contour(const Contour &contour, f32 tolerance) {
        vector<glm::vec2> points;
        tolerance = std::max(tolerance, 1.0e-6f);
        glm::vec2 current{0.0f};
        for (const OutlineSegment &segment : contour) {
            switch (segment.kind) {
            case OutlineSegmentKind::MoveTo:
            case OutlineSegmentKind::LineTo:
                current = segment.to;
                points.push_back(current);
                break;
            case OutlineSegmentKind::QuadTo: {
                const glm::vec2 p0 = current;
                const glm::vec2 p1 = segment.control1;
                const glm::vec2 p2 = segment.to;
                const f32 deviation = glm::length(p0 - 2.0f * p1 + p2);
                const int steps = std::clamp(static_cast<int>(std::ceil(std::sqrt(deviation / (4.0f * tolerance)))), 1, 64);
                for (int i = 1; i <= steps; ++i) {
                    const f32 t = static_cast<f32>(i) / static_cast<f32>(steps);
                    const f32 u = 1.0f - t;
                    points.push_back(u * u * p0 + 2.0f * u * t * p1 + t * t * p2);
                }
                current = p2;
                break;
            }
            case OutlineSegmentKind::CubicTo: {
                const glm::vec2 p0 = current;
                const glm::vec2 p1 = segment.control1;
                const glm::vec2 p2 = segment.control2;
                const glm::vec2 p3 = segment.to;
                const f32 deviation = std::max(glm::length(p0 - 2.0f * p1 + p2), glm::length(p1 - 2.0f * p2 + p3));
                const int steps = std::clamp(static_cast<int>(std::ceil(std::sqrt(3.0f * deviation / (4.0f * tolerance)))), 1, 64);
                for (int i = 1; i <= steps; ++i) {
                    const f32 t = static_cast<f32>(i) / static_cast<f32>(steps);
                    const f32 u = 1.0f - t;
                    points.push_back(u * u * u * p0 + 3.0f * u * u * t * p1 + 3.0f * u * t * t * p2 + t * t * t * p3);
                }
                current = p3;
                break;
            }
            }
        }
        // Contours are implicitly closed: a last point that repeats the first is dropped.
        if (points.size() > 1 && glm::length(points.front() - points.back()) < tolerance * 0.01f) {
            points.pop_back();
        }
        return points;
    }

    vector<FlatContour> flatten_glyph(const VectorGlyph &glyph, f32 tolerance) {
        vector<FlatContour> out;
        for (const Contour &contour : glyph.contours) {
            FlatContour flat;
            flat.points = flatten_contour(contour, tolerance);
            if (flat.points.size() < 3) {
                continue;
            }
            flat.signed_area = signed_area_of(flat.points);
            out.push_back(std::move(flat));
        }
        for (usize i = 0; i < out.size(); ++i) {
            int enclosing = 0;
            for (usize j = 0; j < out.size(); ++j) {
                if (i != j && contains_point(out[j].points, out[i].points.front())) {
                    ++enclosing;
                }
            }
            out[i].hole = (enclosing % 2) == 1;
        }
        return out;
    }

    void transform_shape(TextVectorShape &shape, const std::function<glm::vec2(glm::vec2)> &map) {
        for (VectorGlyph &glyph : shape.glyphs) {
            for (Contour &contour : glyph.contours) {
                for (OutlineSegment &segment : contour) {
                    segment.to = map(segment.to);
                    if (segment.kind == OutlineSegmentKind::QuadTo || segment.kind == OutlineSegmentKind::CubicTo) {
                        segment.control1 = map(segment.control1);
                    }
                    if (segment.kind == OutlineSegmentKind::CubicTo) {
                        segment.control2 = map(segment.control2);
                    }
                }
            }
            glyph.origin = map(glyph.origin);
        }
        refresh_bounds(shape);
    }

    string to_svg_path(const TextVectorShape &shape, f32 scale) {
        string path;
        const auto number = [&path](f32 value) {
            char buffer[32];
            std::snprintf(buffer, sizeof(buffer), "%.5g", static_cast<double>(value));
            path += buffer;
        };
        const auto point = [&](glm::vec2 p) {
            number(p.x * scale);
            path += ' ';
            number(-p.y * scale);
        };
        for (const VectorGlyph &glyph : shape.glyphs) {
            for (const Contour &contour : glyph.contours) {
                bool open = false;
                for (const OutlineSegment &segment : contour) {
                    switch (segment.kind) {
                    case OutlineSegmentKind::MoveTo:
                        if (open) {
                            path += "Z";
                        }
                        path += "M";
                        point(segment.to);
                        open = true;
                        break;
                    case OutlineSegmentKind::LineTo:
                        path += "L";
                        point(segment.to);
                        break;
                    case OutlineSegmentKind::QuadTo:
                        path += "Q";
                        point(segment.control1);
                        path += ' ';
                        point(segment.to);
                        break;
                    case OutlineSegmentKind::CubicTo:
                        path += "C";
                        point(segment.control1);
                        path += ' ';
                        point(segment.control2);
                        path += ' ';
                        point(segment.to);
                        break;
                    }
                }
                if (open) {
                    path += "Z";
                }
            }
        }
        return path;
    }

} // namespace SFT::Text
