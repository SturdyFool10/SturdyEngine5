#include <Foundation/Foundation.hpp>

#pragma region Imports
#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>
#include <vector>
#pragma endregion

#include <Renderer/UI/Svg/SvgIcon.hpp>
#include <Renderer/UI/Svg/SvgBleed.hpp>

#include <lunasvg.h>

namespace SFT::UI::Svg {

    void bleed_color_into_transparent(std::vector<std::byte> &pixels, u32 width, u32 height) {
        const usize texels = static_cast<usize>(width) * height;
        if (texels == 0 || pixels.size() < texels * 4) {
            return;
        }
        auto *const rgba = reinterpret_cast<u8 *>(pixels.data());
        const auto w = static_cast<i64>(width);
        const auto h = static_cast<i64>(height);

        // 1 where the texel holds real color: the covered ones at first, then each ring as it is filled.
        std::vector<u8> known(texels);
        usize covered = 0;
        for (usize i = 0; i < texels; ++i) {
            known[i] = rgba[i * 4 + 3] != 0 ? 1 : 0;
            covered += known[i];
        }
        if (covered == 0 || covered == texels) {
            return; // nothing to take a color from, or nothing to fill
        }

        // The texels to fill on the next ring: uncovered ones with a covered neighbour. Each is listed once (`queued`), so a ring costs its
        // own length, not the image's; the image is scanned once, here, to find the first ring.
        std::vector<u8> queued(texels, 0);
        std::vector<u32> ring;
        const auto push_unknown_neighbours = [&](i64 x, i64 y) {
            for (i64 dy = -1; dy <= 1; ++dy) {
                const i64 ny = y + dy;
                if (ny < 0 || ny >= h) continue;
                for (i64 dx = -1; dx <= 1; ++dx) {
                    const i64 nx = x + dx;
                    if (nx < 0 || nx >= w) continue;
                    const auto n = static_cast<usize>(ny * w + nx);
                    if (known[n] == 0 && queued[n] == 0) {
                        queued[n] = 1;
                        ring.push_back(static_cast<u32>(n));
                    }
                }
            }
        };
        if (covered * 2 < texels) {
            // Mostly empty (an outline icon): the covered texels are the few, so start from them.
            for (i64 y = 0; y < h; ++y) {
                const u8 *row = known.data() + y * w;
                for (i64 x = 0; x < w; ++x) {
                    if (row[x] != 0) {
                        push_unknown_neighbours(x, y);
                    }
                }
            }
        } else {
            // Mostly covered (a filled shape): the empty texels are the few, so start from them and ask each whether it touches a covered one.
            for (i64 y = 0; y < h; ++y) {
                const u8 *row = known.data() + y * w;
                for (i64 x = 0; x < w; ++x) {
                    if (row[x] != 0) {
                        continue;
                    }
                    bool touches = false;
                    for (i64 dy = -1; dy <= 1 && !touches; ++dy) {
                        const i64 ny = y + dy;
                        if (ny < 0 || ny >= h) continue;
                        for (i64 dx = -1; dx <= 1; ++dx) {
                            const i64 nx = x + dx;
                            if (nx >= 0 && nx < w && known[static_cast<usize>(ny * w + nx)] != 0) {
                                touches = true;
                                break;
                            }
                        }
                    }
                    if (touches) {
                        queued[static_cast<usize>(y * w + x)] = 1;
                        ring.push_back(static_cast<u32>(y * w + x));
                    }
                }
            }
        }

        // A ring's colors all come from the texels known when it began, so they are computed first and written once the ring is done:
        // the result does not depend on the order the ring is visited in.
        constexpr u32 passes = 8;
        std::vector<u32> next_ring;
        std::vector<u8> colors;
        for (u32 pass = 0; pass < passes && !ring.empty(); ++pass) {
            colors.resize(ring.size() * 3);
            for (usize k = 0; k < ring.size(); ++k) {
                const i64 x = static_cast<i64>(ring[k]) % w;
                const i64 y = static_cast<i64>(ring[k]) / w;
                u32 sum[3]{};
                u32 count = 0;
                for (i64 dy = -1; dy <= 1; ++dy) {
                    const i64 ny = y + dy;
                    if (ny < 0 || ny >= h) continue;
                    for (i64 dx = -1; dx <= 1; ++dx) {
                        const i64 nx = x + dx;
                        if (nx < 0 || nx >= w) continue;
                        const auto n = static_cast<usize>(ny * w + nx);
                        if (known[n] == 0) continue;
                        sum[0] += rgba[n * 4];
                        sum[1] += rgba[n * 4 + 1];
                        sum[2] += rgba[n * 4 + 2];
                        ++count;
                    }
                }
                // A listed texel always has a covered neighbour, so `count` is at least 1.
                colors[k * 3] = static_cast<u8>(sum[0] / count);
                colors[k * 3 + 1] = static_cast<u8>(sum[1] / count);
                colors[k * 3 + 2] = static_cast<u8>(sum[2] / count);
            }
            for (usize k = 0; k < ring.size(); ++k) {
                const usize n = ring[k];
                rgba[n * 4] = colors[k * 3];
                rgba[n * 4 + 1] = colors[k * 3 + 1];
                rgba[n * 4 + 2] = colors[k * 3 + 2];
                known[n] = 1;
            }
            if (pass + 1 == passes) {
                break;
            }
            next_ring.clear();
            std::swap(ring, next_ring); // `ring` is now empty and `next_ring` holds the ring just written
            for (const u32 n : next_ring) {
                push_unknown_neighbours(static_cast<i64>(n) % w, static_cast<i64>(n) / w);
            }
        }
    }

    namespace {
        std::optional<RasterizedSvg> rasterize_document(std::unique_ptr<lunasvg::Document> document, f32 target_px) {
            if (!document) {
                return std::nullopt;
            }

            const f32 intrinsic_width = document->width();
            const f32 intrinsic_height = document->height();
            if (intrinsic_width <= 0.0f || intrinsic_height <= 0.0f) {
                return std::nullopt;
            }
            const f32 longer_side = std::max(intrinsic_width, intrinsic_height);
            const f32 scale = target_px / longer_side;
            const u32 width = std::max<u32>(static_cast<u32>(std::lround(intrinsic_width * scale)), 1u);
            const u32 height = std::max<u32>(static_cast<u32>(std::lround(intrinsic_height * scale)), 1u);

            lunasvg::Bitmap bitmap =
                document->renderToBitmap(static_cast<int>(width), static_cast<int>(height), 0x00000000);
            if (bitmap.isNull()) {
                return std::nullopt;
            }

            bitmap.convertToRGBA();

            RasterizedSvg result;
            result.width = width;
            result.height = height;
            result.rgba.resize(static_cast<usize>(width) * static_cast<usize>(height) * 4);
            const u8 *src = bitmap.data();
            const usize row_bytes = static_cast<usize>(width) * 4;
            const usize stride = static_cast<usize>(bitmap.stride());

            for (u32 row = 0; row < height; ++row) {
                std::memcpy(result.rgba.data() + static_cast<usize>(row) * row_bytes,
                            src + static_cast<usize>(row) * stride, row_bytes);
            }
            bleed_color_into_transparent(result.rgba, width, height);
            return result;
        }
    } // namespace

    std::optional<RasterizedSvg> rasterize_svg_file(const std::filesystem::path &path, f32 target_px) {
        return rasterize_document(lunasvg::Document::loadFromFile(path.string()), target_px);
    }

    std::optional<RasterizedSvg> rasterize_svg_data(std::string_view svg, f32 target_px) {
        return rasterize_document(lunasvg::Document::loadFromData(svg.data(), svg.size()), target_px);
    }

} // namespace SFT::UI::Svg
