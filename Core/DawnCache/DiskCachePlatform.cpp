// Built with RTTI off (see Core/CMakeLists.txt) and without importing any engine module: see DiskCachePlatform.hpp.

#include <DawnCache/DiskCachePlatform.hpp>

#include <Foundation/CacheDirectory.hpp>

#include <dawn/platform/DawnPlatform.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <span>
#include <string>
#include <system_error>

namespace SturdyDawn {

    namespace {

        /// Dawn's own cache keys are not short hashes: they are the whole serialized compile request (shader
        /// source, entry points, pipeline layout, ...), which for a real shader/pipeline runs from hundreds of
        /// bytes to tens of kilobytes -- far past any filesystem's filename length limit. Reduced to a filename
        /// with the same FNV-1a 64-bit hash `Core/Slang/ShaderCache.cpp` already uses for exactly this purpose
        /// (mapping an arbitrary-length cache key to a short, safe file name). A 64-bit hash's collision risk is
        /// already negligible at any realistic number of cached shaders/pipelines, and Dawn's own
        /// `BlobCacheHashValidation` (on by default) stores and checks a hash of the payload itself on load, so
        /// a collision here would be caught and rejected rather than silently served, not just made unlikely.
        [[nodiscard]] std::uint64_t fnv1a_64(std::span<const std::byte> data) noexcept {
            std::uint64_t value = 0xcbf29ce484222325ull;
            for (std::byte b : data) {
                value = (value ^ static_cast<std::uint64_t>(b)) * 0x100000001b3ull;
            }
            return value;
        }

        [[nodiscard]] std::string hex_encode_u64(std::uint64_t value) {
            static constexpr char digits[] = "0123456789abcdef";
            std::string out(16, '0');
            for (int i = 15; i >= 0; --i) {
                out[static_cast<std::size_t>(i)] = digits[value & 0xF];
                value >>= 4;
            }
            return out;
        }

        /// Persists Dawn's own internal shader-translation and pipeline caches to disk (the same idea as the
        /// Vulkan backend's `VkPipelineCache` persistence, but Dawn keeps this per-entry rather than as one
        /// blob): without it, Dawn recompiles every shader module and pipeline it has ever built from scratch
        /// on every process launch, even on the same GPU/driver as last run. Queried by Dawn itself, possibly
        /// from more than one worker thread (pipeline creation can run asynchronously), so every method here
        /// must be safe to call concurrently for different keys; it holds no mutable state of its own, only
        /// reads/writes distinct files named by each call's own key.
        class WebGpuDiskCachingInterface final : public dawn::platform::CachingInterface {
          public:
            size_t FindKey(std::span<const std::byte> key) override {
                std::error_code ec;
                const auto size = std::filesystem::file_size(path_for(key), ec);
                return ec ? 0 : static_cast<size_t>(size);
            }

            size_t LoadData(std::span<const std::byte> key, std::span<std::byte> dest) override {
                std::ifstream file(path_for(key), std::ios::binary);
                if (!file) {
                    return 0;
                }
                file.read(reinterpret_cast<char *>(dest.data()), static_cast<std::streamsize>(dest.size()));
                const std::streamsize read = file.gcount();
                return read > 0 ? static_cast<size_t>(read) : 0;
            }

            void StoreData(std::span<const std::byte> key, std::span<const std::byte> src) override {
                if (src.empty()) {
                    return;
                }
                const std::filesystem::path path = path_for(key);
                std::error_code ec;
                std::filesystem::create_directories(path.parent_path(), ec);
                // Suffixed with a call-unique counter, not just ".tmp": two threads storing the same key at
                // once (a plausible race with Dawn's async pipeline creation) must not write the same temp
                // file, or one write could corrupt the other's.
                static std::atomic<std::uint64_t> temp_counter{0};
                const std::filesystem::path temp_path =
                    path.string() + "." + std::to_string(temp_counter.fetch_add(1, std::memory_order_relaxed)) + ".tmp";
                {
                    std::ofstream file(temp_path, std::ios::binary | std::ios::trunc);
                    if (!file) {
                        return;
                    }
                    file.write(reinterpret_cast<const char *>(src.data()), static_cast<std::streamsize>(src.size()));
                    if (!file) {
                        return;
                    }
                }
                std::filesystem::rename(temp_path, path, ec);
                if (ec) {
                    std::filesystem::remove(temp_path, ec);
                }
            }

          private:
            [[nodiscard]] static std::filesystem::path directory() {
                return SFT::Foundation::cache_subdirectory("webgpu", std::filesystem::path{".cache/webgpu"});
            }
            [[nodiscard]] static std::filesystem::path path_for(std::span<const std::byte> key) {
                return directory() / hex_encode_u64(fnv1a_64(key));
            }
        };

        /// A `dawn::platform::Platform` whose only customization is the disk-backed caching interface above;
        /// every other hook (tracing, histograms, worker pools, feature flags) keeps Dawn's own default
        /// behavior, which the base class already provides.
        class WebGpuDiskCachePlatform final : public dawn::platform::Platform {
          public:
            dawn::platform::CachingInterface *GetCachingInterface() override { return &caching_interface_; }

          private:
            WebGpuDiskCachingInterface caching_interface_;
        };

    } // namespace

    struct DiskCachePlatform::Impl {
        WebGpuDiskCachePlatform platform;
    };

    DiskCachePlatform::DiskCachePlatform() : impl_(std::make_unique<Impl>()) {}

    DiskCachePlatform::~DiskCachePlatform() = default;

    dawn::platform::Platform *DiskCachePlatform::platform() noexcept {
        return &impl_->platform;
    }

} // namespace SturdyDawn
