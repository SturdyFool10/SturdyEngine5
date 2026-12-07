// bleed_color_into_transparent: the ring-by-ring version must produce exactly what the original whole-image-per-pass version did.
// The original is kept here verbatim as the reference.

#include <Renderer/UI/Svg/SvgBleed.hpp>

#include <cstdio>
#include <cstring>
#include <random>
#include <vector>

namespace {
    using namespace SFT;

    int failures = 0;
    void check(bool ok, const char *what) {
        if (!ok) {
            std::fprintf(stderr, "FAILED: %s\n", what);
            ++failures;
        }
    }

    // The implementation this replaced, unchanged.
    void reference_bleed(std::vector<std::byte> &pixels, u32 width, u32 height) {
        auto *const base = reinterpret_cast<u8 *>(pixels.data());
        std::vector<u8> rgba(base, base + pixels.size());
        const auto index = [width](u32 x, u32 y) { return (static_cast<usize>(y) * width + x) * 4; };
        std::vector<u8> known(static_cast<usize>(width) * height);
        for (usize i = 0; i < known.size(); ++i) {
            known[i] = rgba[i * 4 + 3] != 0 ? 1 : 0;
        }
        constexpr u32 passes = 8;
        for (u32 pass = 0; pass < passes; ++pass) {
            std::vector<u8> next = known;
            std::vector<u8> out = rgba;
            bool changed = false;
            for (u32 y = 0; y < height; ++y) {
                for (u32 x = 0; x < width; ++x) {
                    if (known[static_cast<usize>(y) * width + x] != 0) {
                        continue;
                    }
                    u32 sum[3]{};
                    u32 count = 0;
                    for (int dy = -1; dy <= 1; ++dy) {
                        for (int dx = -1; dx <= 1; ++dx) {
                            const int nx = static_cast<int>(x) + dx;
                            const int ny = static_cast<int>(y) + dy;
                            if (nx < 0 || ny < 0 || nx >= static_cast<int>(width) || ny >= static_cast<int>(height)) {
                                continue;
                            }
                            const auto n = static_cast<usize>(ny) * width + static_cast<usize>(nx);
                            if (known[n] == 0) {
                                continue;
                            }
                            const usize at = n * 4;
                            sum[0] += rgba[at];
                            sum[1] += rgba[at + 1];
                            sum[2] += rgba[at + 2];
                            ++count;
                        }
                    }
                    if (count == 0) {
                        continue;
                    }
                    const usize at = index(x, y);
                    out[at] = static_cast<u8>(sum[0] / count);
                    out[at + 1] = static_cast<u8>(sum[1] / count);
                    out[at + 2] = static_cast<u8>(sum[2] / count);
                    next[static_cast<usize>(y) * width + x] = 1;
                    changed = true;
                }
            }
            rgba = std::move(out);
            known = std::move(next);
            if (!changed) {
                break;
            }
        }
        std::memcpy(base, rgba.data(), rgba.size());
    }

    bool same_as_reference(const std::vector<std::byte> &input, u32 w, u32 h) {
        std::vector<std::byte> expected = input;
        std::vector<std::byte> actual = input;
        reference_bleed(expected, w, h);
        SFT::UI::Svg::bleed_color_into_transparent(actual, w, h);
        return expected == actual;
    }
} // namespace

int main() {
    std::mt19937 rng{4242};

    // Random images: sparse specks, dense noise, and blobs, at sizes that are not multiples of anything.
    const u32 sizes[][2] = {{1, 1}, {1, 9}, {9, 1}, {2, 2}, {3, 5}, {7, 7}, {16, 16}, {31, 17}, {64, 48}, {101, 53}};
    for (const auto &size : sizes) {
        for (const int density : {0, 1, 5, 30, 80, 100}) { // percent of texels with coverage
            for (int round = 0; round < 12; ++round) {
                std::vector<std::byte> image(static_cast<usize>(size[0]) * size[1] * 4);
                for (usize p = 0; p < image.size() / 4; ++p) {
                    const bool covered = static_cast<int>(rng() % 100) < density;
                    image[p * 4] = static_cast<std::byte>(covered ? rng() & 255 : (round % 3 == 0 ? rng() & 255 : 0));
                    image[p * 4 + 1] = static_cast<std::byte>(covered ? rng() & 255 : 0);
                    image[p * 4 + 2] = static_cast<std::byte>(covered ? rng() & 255 : 0);
                    image[p * 4 + 3] = static_cast<std::byte>(covered ? 1 + rng() % 255 : 0);
                }
                check(same_as_reference(image, size[0], size[1]), "random image matches the original algorithm");
            }
        }
    }

    // A single covered texel spreads exactly eight rings and no further.
    {
        const u32 w = 41, h = 41;
        std::vector<std::byte> image(static_cast<usize>(w) * h * 4, std::byte{0});
        const usize centre = (20u * w + 20u) * 4;
        image[centre] = std::byte{200};
        image[centre + 1] = std::byte{100};
        image[centre + 2] = std::byte{50};
        image[centre + 3] = std::byte{255};
        check(same_as_reference(image, w, h), "single texel matches the original algorithm");
        SFT::UI::Svg::bleed_color_into_transparent(image, w, h);
        check(image[(20u * w + 28u) * 4] == std::byte{200}, "eight texels away is colored");
        check(image[(20u * w + 29u) * 4] == std::byte{0}, "nine texels away is not");
        check(image[(20u * w + 28u) * 4 + 3] == std::byte{0}, "alpha is never changed");
    }

    // Edge cases: empty and fully covered images change nothing; a short buffer is left alone.
    {
        std::vector<std::byte> empty(16 * 16 * 4, std::byte{0});
        const auto before = empty;
        SFT::UI::Svg::bleed_color_into_transparent(empty, 16, 16);
        check(empty == before, "a fully transparent image is unchanged");
        std::vector<std::byte> solid(8 * 8 * 4, std::byte{255});
        const auto solid_before = solid;
        SFT::UI::Svg::bleed_color_into_transparent(solid, 8, 8);
        check(solid == solid_before, "a fully covered image is unchanged");
        std::vector<std::byte> shortbuf(10, std::byte{7});
        SFT::UI::Svg::bleed_color_into_transparent(shortbuf, 16, 16);
        check(shortbuf == std::vector<std::byte>(10, std::byte{7}), "a too-short buffer is left alone");
        std::vector<std::byte> none;
        SFT::UI::Svg::bleed_color_into_transparent(none, 0, 0);
    }

    if (failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::puts("SvgBleedTest passed");
    return 0;
}
