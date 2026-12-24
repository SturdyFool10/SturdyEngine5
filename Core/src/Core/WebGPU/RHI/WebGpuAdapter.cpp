#include <Core/WebGPU/RHI/WebGpuAdapter.hpp>

#include <mutex>
#include <sstream>
#include <cstdlib>
#include <cctype>
#include <array>
#include <string>

#include <Core/WebGPU/RHI/WebGpuCommon.hpp>
#include <Core/WebGPU/RHI/WebGpuDevice.hpp>

#include <algorithm>
#include <memory>
#include <vector>

#ifndef STURDY_PLATFORM_WEB
#include <dawn/native/DawnNative.h>
#include <dawn/platform/DawnPlatform.h>

#include <Foundation/CacheDirectory.hpp>

#include <atomic>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>
#endif

namespace SFT::Core::WebGpu {

    namespace rhi = ::SFT::RHI;

    namespace {

        /// Blocks until `future` resolves on `instance`.
        ///
        /// @param instance `instance` value used by the operation.
        /// @param future `future` value used by the operation.
        ///
        /// @return Returns `true` when the future completed.
        /// @note This function does not throw exceptions.
        [[nodiscard]] bool wait_on(WGPUInstance instance, WGPUFuture future) noexcept {
            WGPUFutureWaitInfo wait{.future = future, .completed = 0};
            return wgpuInstanceWaitAny(instance, 1, &wait, UINT64_MAX) == WGPUWaitStatus_Success &&
                   wait.completed != 0;
        }

        /// Maps a WebGPU adapter type onto the RHI's device classification.
        ///
        /// @param type `type` value used by the operation.
        ///
        /// @return Returns the value converted to the RHI representation.
        /// @note This function does not throw exceptions.
        [[nodiscard]] rhi::DeviceType to_rhi_device_type(WGPUAdapterType type) noexcept {
            switch (type) {
                case WGPUAdapterType_DiscreteGPU: return rhi::DeviceType::DiscreteGpu;
                case WGPUAdapterType_IntegratedGPU: return rhi::DeviceType::IntegratedGpu;
                case WGPUAdapterType_CPU: return rhi::DeviceType::Software;
                default: return rhi::DeviceType::Other;
            }
        }

        /// Fills the RHI's device limits from a WebGPU adapter's reported limits.
        ///
        /// Several RHI limits have no WebGPU counterpart and are left at values that describe what
        /// the API guarantees rather than what the driver could do: WebGPU has no push constants,
        /// no timestamp period query, and no way to ask which sample counts an attachment supports
        /// beyond the fixed 1 and 4 the specification requires.
        ///
        /// @param limits `limits` value used by the operation.
        ///
        /// @return Returns the value converted to the RHI representation.
        /// @note This function does not throw exceptions.
        [[nodiscard]] rhi::DeviceLimits to_rhi_limits(const WGPULimits &limits) noexcept {
            rhi::DeviceLimits out{};
            out.max_texture_dimension_2d = limits.maxTextureDimension2D;
            out.max_texture_array_layers = limits.maxTextureArrayLayers;
            out.max_bind_groups = limits.maxBindGroups;
            // WebGPU has no push constants, but this backend emulates them with a dynamic-offset
            // uniform buffer (WebGpuDevicePushConstants.cpp), so the limit reported is the block
            // size that emulation supports rather than zero -- a caller checking this is asking
            // whether it can use the RHI's push-constant entry points, and it can.
            out.max_push_constants_size = 256;
            out.max_vertex_buffers = limits.maxVertexBuffers;
            out.max_vertex_attributes = limits.maxVertexAttributes;
            out.max_color_attachments = limits.maxColorAttachments;
            // WebGPU requires 1x and 4x multisampling and offers nothing to query beyond that.
            out.max_framebuffer_sample_count = 4;
            out.framebuffer_sample_counts = 1u | 4u;
            out.supports_minimum_depth_resolve = false;
            out.supports_bc_texture_compression = false; // Set by the caller from the feature list.
            out.max_compute_workgroup_size_x = limits.maxComputeWorkgroupSizeX;
            out.max_compute_workgroup_size_y = limits.maxComputeWorkgroupSizeY;
            out.max_compute_workgroup_size_z = limits.maxComputeWorkgroupSizeZ;
            out.min_uniform_buffer_offset_alignment = limits.minUniformBufferOffsetAlignment;
            out.min_storage_buffer_offset_alignment = limits.minStorageBufferOffsetAlignment;
            // WebGPU timestamps are already in nanoseconds, so the period is exactly 1.
            out.timestamp_period_ns = 1.0f;
            // maxAnisotropy is a core sampler field, clamped by the implementation to 16.
            out.max_sampler_anisotropy = 16.0f;
            out.timestamp_valid_bits = 64;
            return out;
        }

        /// A WebGPU adapter.
        class WebGpuAdapter final : public rhi::RhiAdapter {
          public:
            /// Constructs an adapter around a Dawn adapter handle.
            ///
            /// @param instance The instance the adapter came from.
            /// @param adapter The Dawn adapter, whose ownership passes to this object.
            /// @param fallback_name A human-readable label to use for `info().name` when the
            /// browser reports every `WGPUAdapterInfo` string field as empty (see the long comment
            /// below) -- typically distinguishes *which* of the two requested power preferences this
            /// adapter came from, since that is otherwise the only surviving distinguishing detail.
            ///
            /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
            WebGpuAdapter(WGPUInstance instance, WGPUAdapter adapter, std::string_view fallback_name = "WebGPU Adapter")
                : instance_(instance), adapter_(adapter) {
                wgpuInstanceAddRef(instance_);

                WGPUAdapterInfo info{};
                if (wgpuAdapterGetInfo(adapter_, &info) == WGPUStatus_Success) {
                    std::string device_name = to_string(info.device);
                    std::string vendor_name = to_string(info.vendor);
                    std::string description = to_string(info.description);

                    // Confirmed empirically (not assumed): real WebGPU-enabled Firefox returns every
                    // one of vendor/architecture/device/description as an empty string, backendType
                    // as the generic WGPUBackendType_WebGPU rather than the real native backend
                    // Dawn picked, adapterType as Unknown, and vendorID/deviceID as 0 -- a
                    // fingerprinting-resistance stance, not a bug in this engine's reflection of it.
                    // Native Dawn (desktop) does populate `device` with the real GPU name, which is
                    // why `RhiAdapter::info().name` was blank specifically on Web and not elsewhere:
                    // the old code took `device` unconditionally and never had a fallback for a
                    // browser that legitimately has nothing else to offer. Fall back through
                    // whichever field the browser *did* populate before resorting to a generic label.
                    if (!device_name.empty()) {
                        info_.name = device_name;
                    } else if (!description.empty()) {
                        info_.name = description;
                    } else if (!vendor_name.empty()) {
                        info_.name = vendor_name;
                    } else {
                        info_.name = std::string{fallback_name};
                    }
                    info_.vendor = std::move(vendor_name);
                    info_.driver_version = std::move(description);
                    info_.vendor_id = info.vendorID;
                    info_.device_id = info.deviceID;
                    info_.device_type = to_rhi_device_type(info.adapterType);
                    info_.is_discrete = info.adapterType == WGPUAdapterType_DiscreteGPU;
                    // Names which of the three enabled native APIs Dawn actually chose, which is the
                    // single most useful thing to know when a WebGPU-only bug appears. On a browser
                    // that withholds this (backendType comes back as the generic WGPUBackendType_
                    // WebGPU value above, not a real native backend), this correctly falls through
                    // to the plain "WebGPU" label instead of guessing.
                    switch (info.backendType) {
                        case WGPUBackendType_Vulkan: info_.api_version = "WebGPU (Vulkan)"; break;
                        case WGPUBackendType_Metal: info_.api_version = "WebGPU (Metal)"; break;
                        case WGPUBackendType_D3D12: info_.api_version = "WebGPU (D3D12)"; break;
                        default: info_.api_version = "WebGPU"; break;
                    }
                    wgpuAdapterInfoFreeMembers(info);
                } else {
                    info_.name = std::string{fallback_name};
                }
                info_.backend = rhi::BackendType::WebGpu;
                // Deliberately left empty: WebGPU exposes no device UUID or adapter LUID, and the
                // PCI vendor/device pair is not unique across two identical cards. The inventory
                // has a fallback for exactly this case (see find_physical_gpu in RHI/Inventory.cpp);
                // inventing an ID here would defeat it and list this GPU twice.
                info_.physical_device_id.clear();

                WGPULimits limits{};
                if (wgpuAdapterGetLimits(adapter_, &limits) == WGPUStatus_Success) {
                    limits_ = to_rhi_limits(limits);
                }
                limits_.supports_bc_texture_compression =
                    wgpuAdapterHasFeature(adapter_, WGPUFeatureName_TextureCompressionBC) != 0;
                populate_features();

                queue_infos_.push_back(rhi::QueueInfo{
                    .queue = rhi::QueueClass::Graphics,
                    .capabilities = rhi::QueueCapability::Graphics | rhi::QueueCapability::Compute |
                                    rhi::QueueCapability::Transfer,
                    .lane_count = 1,
                });
            }

            /// Destroys the adapter.
            ///
            /// @note This function does not throw exceptions.
            ~WebGpuAdapter() override {
                if (adapter_ != nullptr) {
                    wgpuAdapterRelease(adapter_);
                }
                if (instance_ != nullptr) {
                    wgpuInstanceRelease(instance_);
                }
            }

            [[nodiscard]] const rhi::AdapterInfo &info() const noexcept override { return info_; }
            [[nodiscard]] const rhi::FeatureSet &supported_features() const noexcept override {
                return features_;
            }
            [[nodiscard]] const rhi::FeatureProperties &feature_properties() const noexcept override {
                return feature_properties_;
            }
            [[nodiscard]] span<const rhi::ExtensionId> supported_extensions() const noexcept override {
                return {};
            }
            [[nodiscard]] span<const rhi::QueueInfo> queue_infos() const noexcept override {
                return queue_infos_;
            }
            [[nodiscard]] const rhi::DeviceLimits &limits() const noexcept override { return limits_; }

            /// Creates a device on this adapter.
            ///
            /// @param request `request` value used by the operation.
            ///
            /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
            /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
            [[nodiscard]] rhi::RhiExpected<std::unique_ptr<rhi::RhiDevice>> create_device(
                const rhi::DeviceRequest &request) override {
                // A caller that marked a feature *required* has to be told when this adapter cannot
                // provide it, rather than being handed a device that silently lacks it.
                if (!features_.contains_all(request.required_features)) {
                    return std::unexpected(rhi::rhi_error(
                        rhi::RhiErrorCode::Unsupported,
                        "create_device: this WebGPU adapter cannot provide every required feature."));
                }

                // Only features this backend can actually use are requested, and only when the
                // adapter has them: asking for one it lacks fails device creation outright.
                std::vector<WGPUFeatureName> features;
                for (WGPUFeatureName candidate : {WGPUFeatureName_TextureCompressionBC,
                                                  WGPUFeatureName_TimestampQuery,
                                                  WGPUFeatureName_Depth32FloatStencil8,
                                                  WGPUFeatureName_IndirectFirstInstance,
                                                  WGPUFeatureName_Float32Filterable,
                                                  // WebGPU's base spec marks rg11b10ufloat
                                                  // non-renderable; the renderer uses it as a
                                                  // render-attachment format for bloom
                                                  // (RendererLifecycle.cpp's bloom_format), which
                                                  // Vulkan/D3D12 both allow natively. Requesting
                                                  // this optional feature when the adapter has it
                                                  // keeps that one format working unchanged instead
                                                  // of needing a WebGPU-specific format substitution.
                                                  WGPUFeatureName_RG11B10UfloatRenderable,
                                                  // Everything `populate_features` claims to the engine has to be on
                                                  // the device too, or the engine plans around a capability that the
                                                  // device then rejects at pipeline creation.
                                                  WGPUFeatureName_TextureCompressionETC2,
                                                  WGPUFeatureName_TextureCompressionASTC,
                                                  WGPUFeatureName_DualSourceBlending,
                                                  WGPUFeatureName_ClipDistances,
                                                  WGPUFeatureName_Subgroups,
                                                  // Additive capabilities with no downside when the adapter has them.
                                                  WGPUFeatureName_DepthClipControl,
                                                  WGPUFeatureName_ShaderF16,
                                                  WGPUFeatureName_BGRA8UnormStorage,
                                                  WGPUFeatureName_Float32Blendable,
                                                  WGPUFeatureName_TextureCompressionBCSliced3D,
                                                  WGPUFeatureName_PrimitiveIndex,
                                                  WGPUFeatureName_TextureComponentSwizzle}) {
                    if (wgpuAdapterHasFeature(adapter_, candidate) != 0) {
                        features.push_back(candidate);
                    }
                }

                struct DeviceResult {
                    WGPUDevice device = nullptr;
                    std::string message;
                } result;

                // Without an explicit requiredLimits, WebGPU hands out a device capped at the
                // spec-minimum guaranteed limits (e.g. maxStorageTexturesPerShaderStage=4) rather
                // than whatever this adapter can actually provide (Dawn on native commonly supports
                // 8+) -- real render passes using more than the guaranteed minimum then fail
                // pipeline-layout validation outright. Requesting the adapter's own reported limits
                // back is always satisfiable by definition (they came from this same adapter) and
                // gives every pass access to the real hardware limits instead of the floor.
                WGPULimits adapter_limits{};
                const bool have_adapter_limits =
                    wgpuAdapterGetLimits(adapter_, &adapter_limits) == WGPUStatus_Success;

                WGPUDeviceDescriptor device_desc{};
                device_desc.label = wgpu_string(request.label);
                device_desc.requiredFeatureCount = features.size();
                device_desc.requiredFeatures = features.data();
                if (have_adapter_limits) {
                    device_desc.requiredLimits = &adapter_limits;
                }
                // A lost device is fatal for the frame loop above; logged here so it is not silent.
                device_desc.deviceLostCallbackInfo.mode = WGPUCallbackMode_AllowSpontaneous;
                device_desc.deviceLostCallbackInfo.callback =
                    [](const WGPUDevice *, WGPUDeviceLostReason, WGPUStringView message, void *, void *) {
                        Foundation::log_error("WebGPU device lost: {}", to_string(message));
                    };
                device_desc.uncapturedErrorCallbackInfo.callback =
                    [](const WGPUDevice *, WGPUErrorType, WGPUStringView message, void *, void *) {
                        // A broken pass repeats the same error every frame, and the logging alone (formatting a long Dawn
                        // message, a write to stderr) then costs more than the frame. Say it once, then count: the same
                        // message again is only reported on the 1st, 2nd, 10th, 100th... repeat.
                        static std::mutex mutex;
                        static std::string last;
                        static u64 repeats = 0;
                        const std::string text = to_string(message);
                        const std::lock_guard<std::mutex> lock{mutex};
                        if (text == last) {
                            ++repeats;
                            const bool power_of_ten = repeats == 1 || repeats == 10 || repeats == 100 || repeats == 1000 ||
                                                      repeats == 10000 || repeats == 100000;
                            if (power_of_ten) {
                                Foundation::log_error("WebGPU validation error repeated {} more time(s): {}", repeats,
                                                      text.substr(0, 160));
                            }
                            return;
                        }
                        last = text;
                        repeats = 0;
                        Foundation::log_error("WebGPU validation error: {}", text);
                    };

                WGPURequestDeviceCallbackInfo callback{};
                callback.mode = WGPUCallbackMode_WaitAnyOnly;
                callback.callback = [](WGPURequestDeviceStatus status, WGPUDevice device,
                                       WGPUStringView message, void *user_data, void *) {
                    auto &out = *static_cast<DeviceResult *>(user_data);
                    if (status == WGPURequestDeviceStatus_Success) {
                        out.device = device;
                    } else {
                        out.message = to_string(message);
                    }
                };
                callback.userdata1 = &result;

                if (!wait_on(instance_, wgpuAdapterRequestDevice(adapter_, &device_desc, callback)) ||
                    result.device == nullptr) {
                    return std::unexpected(webgpu_error("request_device", result.message));
                }

                rhi::DeviceLimits device_limits = limits_;
                device_limits.supports_bc_texture_compression =
                    wgpuDeviceHasFeature(result.device, WGPUFeatureName_TextureCompressionBC) != 0;

                // Requested as optional rather than required, matching how the Vulkan/D3D12 backends
                // treat their own native-access extensions: a caller that asked for raw handles
                // should still get a working device rather than failing outright, and find out this
                // was not published by checking sturdy_native_available()/enabled_extensions().
                const bool enable_native_access = std::ranges::any_of(
                    request.optional_extensions, [](rhi::ExtensionId candidate) {
                        return rhi::extension_matches(WebGpuNativeAccessExtension::id(), candidate);
                    });

                return std::make_unique<WebGpuDevice>(instance_, adapter_, result.device, info_,
                                                      device_limits, features_, enable_native_access);
            }

          private:
            /// Records the RHI features this adapter can actually honor.
            ///
            /// WebGPU's own optional-feature list is short and mostly does not line up with the
            /// RHI's, which is modeled on Vulkan's. Only the ones with a genuine WebGPU
            /// counterpart are claimed here; everything else stays unset, which is the honest
            /// answer rather than an omission -- WebGPU has no ray tracing, mesh shaders, bindless
            /// descriptors or timeline semaphores to report in the first place.
            ///
            /// @note This function does not throw exceptions.
            void populate_features() noexcept {
                const auto claim = [this](WGPUFeatureName dawn_feature, rhi::Feature rhi_feature) {
                    if (wgpuAdapterHasFeature(adapter_, dawn_feature) != 0) {
                        features_.set(rhi_feature);
                    }
                };
                claim(WGPUFeatureName_TextureCompressionBC, rhi::Feature::TextureCompressionBC);
                claim(WGPUFeatureName_TextureCompressionETC2, rhi::Feature::TextureCompressionETC2);
                claim(WGPUFeatureName_TextureCompressionASTC, rhi::Feature::TextureCompressionASTC);
#if !defined(STURDY_PLATFORM_WEB)
                // The adapter genuinely reports this feature on Web too (confirmed: Firefox/Dawn's
                // WGPUFeatureName_TimestampQuery bit is set), but the standalone
                // wgpuCommandEncoderWriteTimestamp() this backend's write_timestamp() calls has been
                // removed from the real WebGPU spec (timestamps now go through a pass descriptor's
                // timestampWrites instead) -- Emscripten's JS binding for it simply doesn't exist,
                // throwing "commandEncoder.writeTimestamp is not a function" the first time any GPU
                // timing pass runs. Not claiming the RHI feature on Web lets the Renderer's existing
                // "is TimestampQueries enabled" gating skip GPU timing entirely there instead of
                // crashing on first use -- the adapter bit alone isn't a reliable signal on this
                // backend for this specific capability.
                claim(WGPUFeatureName_TimestampQuery, rhi::Feature::TimestampQueries);
#endif
                claim(WGPUFeatureName_IndirectFirstInstance, rhi::Feature::DrawIndirectFirstInstance);
                claim(WGPUFeatureName_DualSourceBlending, rhi::Feature::DualSourceBlending);
                claim(WGPUFeatureName_ClipDistances, rhi::Feature::ShaderClipDistance);
                claim(WGPUFeatureName_Subgroups, rhi::Feature::SubgroupOperations);
                claim(WGPUFeatureName_ShaderF16, rhi::Feature::ShaderFloat16);
                claim(WGPUFeatureName_DepthClipControl, rhi::Feature::DepthClipControl);
                // RenderBundles is deliberately not claimed although bundles are implemented: the Renderer turns on parallel bundle recording
                // when it is set, a path that has only been validated on Vulkan.

                // Not gated on an optional WebGPU feature: occlusion queries are part of the core
                // API, so every adapter has them.
                features_.set(rhi::Feature::OcclusionQueries);
            }

            WGPUInstance instance_ = nullptr;
            WGPUAdapter adapter_ = nullptr;
            rhi::AdapterInfo info_{};
            rhi::DeviceLimits limits_{};
            rhi::FeatureSet features_{};
            rhi::FeatureProperties feature_properties_{};
            std::vector<rhi::QueueInfo> queue_infos_{};
        };

#ifdef STURDY_PLATFORM_WEB
        /// The browser picks the implementation; there is nothing to name.
        [[nodiscard]] std::vector<WGPUBackendType> native_backend_order() {
            return {WGPUBackendType_Undefined};
        }
#else
        /// The native APIs WebGPU may run on here, in the order they are tried: the platform's own API first (Metal on macOS, D3D12 on
        /// Windows), then the other members of the D3D12 / Vulkan / Metal matrix that exist on this platform (Vulkan on Windows; Linux has
        /// only Vulkan; Dawn is built without Vulkan on Apple platforms, see sturdy_fetch_dawn).
        ///
        /// `STURDY_WEBGPU_BACKENDS` (a comma- or space-separated list such as "vulkan" or "vulkan,d3d12") overrides the order and restricts
        /// the set; names outside the platform's matrix are ignored, and an override naming nothing valid falls back to the default.
        [[nodiscard]] std::vector<WGPUBackendType> native_backend_order() {
#if defined(_WIN32)
            constexpr std::array<WGPUBackendType, 2> platform_matrix{WGPUBackendType_D3D12, WGPUBackendType_Vulkan};
#elif defined(__APPLE__)
            constexpr std::array<WGPUBackendType, 1> platform_matrix{WGPUBackendType_Metal};
#else
            constexpr std::array<WGPUBackendType, 1> platform_matrix{WGPUBackendType_Vulkan};
#endif
            std::vector<WGPUBackendType> order;
            if (const char *requested = std::getenv("STURDY_WEBGPU_BACKENDS"); requested != nullptr) {
                std::string text{requested};
                for (char &c : text) {
                    c = (c == ',' || c == ';') ? ' ' : static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                }
                std::istringstream words{text};
                for (std::string word; words >> word;) {
                    const WGPUBackendType type = word == "d3d12"    ? WGPUBackendType_D3D12
                                                 : word == "vulkan" ? WGPUBackendType_Vulkan
                                                 : word == "metal"  ? WGPUBackendType_Metal
                                                                    : WGPUBackendType_Undefined;
                    const bool valid = std::find(platform_matrix.begin(), platform_matrix.end(), type) != platform_matrix.end();
                    if (valid && std::find(order.begin(), order.end(), type) == order.end()) {
                        order.push_back(type);
                    }
                }
            }
            if (order.empty()) {
                order.assign(platform_matrix.begin(), platform_matrix.end());
            }
            return order;
        }
#endif

        /// A WebGPU instance.
        class WebGpuInstance final : public rhi::RhiInstance {
          public:
            /// Constructs an instance around a Dawn instance handle.
            ///
            /// @param instance The Dawn instance, whose ownership passes to this object.
            ///
            /// @note This function does not throw exceptions.
            explicit WebGpuInstance(WGPUInstance instance) noexcept : instance_(instance) {}

#ifndef STURDY_PLATFORM_WEB
            /// Constructs an instance around a Dawn instance handle, keeping the `Platform` it was created
            /// with alive alongside it -- see `WebGpuDiskCachePlatform`. Dawn's own comment on
            /// `GetCachingInterface` requires the platform to outlive the device(s) that use it, so this
            /// object keeps it alive at least that long. Native only: there is no custom `Platform` to attach
            /// on Web (see `create_webgpu_instance`).
            ///
            /// @note This function does not throw exceptions.
            WebGpuInstance(WGPUInstance instance, std::unique_ptr<dawn::platform::Platform> cache_platform) noexcept
                : instance_(instance), cache_platform_(std::move(cache_platform)) {}
#endif

            /// Destroys the instance.
            ///
            /// @note This function does not throw exceptions.
            ~WebGpuInstance() override {
                if (instance_ != nullptr) {
                    wgpuInstanceRelease(instance_);
                }
                // cache_platform_ (native only) is destroyed here, after the native instance has released
                // everything that could still query it.
            }

            [[nodiscard]] rhi::BackendType backend_type() const noexcept override {
                return rhi::BackendType::WebGpu;
            }

            /// Enumerates the adapters this instance can reach.
            ///
            /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
            /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
            [[nodiscard]] rhi::RhiExpected<std::vector<std::unique_ptr<rhi::RhiAdapter>>>
            enumerate_adapters() override {
                // WebGPU has no adapter enumeration: it asks the implementation to *pick* one for a
                // stated preference. Both preferences are requested and de-duplicated, which on a
                // hybrid machine surfaces the discrete and the integrated GPU separately and on a
                // single-GPU machine collapses to one entry. Whatever comes back is already
                // restricted to Vulkan, Metal, or D3D12, because those are the only backends this
                // Dawn is compiled with.
                std::vector<std::unique_ptr<rhi::RhiAdapter>> adapters;
                std::vector<WGPUAdapter> seen;

                // The backends are tried in `native_backend_order()` (the platform's own API first), and a GPU that an earlier backend
                // already exposed is not listed again through a later one, so a later backend only ever adds GPUs the earlier ones could not
                // reach. The de-duplication below is by vendor/device ID, which is the same across a GPU's backends.
                for (const WGPUBackendType backend : native_backend_order()) {
                for (WGPUPowerPreference preference :
                     {WGPUPowerPreference_HighPerformance, WGPUPowerPreference_LowPower}) {
                    struct AdapterResult {
                        WGPUAdapter adapter = nullptr;
                        std::string message;
                    } result;

                    WGPURequestAdapterOptions options{};
                    options.powerPreference = preference;
#ifndef STURDY_PLATFORM_WEB
                    // Name the backend explicitly: a Dawn built from source here only has the explicit APIs compiled in (see
                    // sturdy_fetch_dawn), but Google's prebuilt releases also carry the OpenGL and Null backends, and without this an unlucky
                    // machine could resolve to one of those weaker devices.
                    options.backendType = backend;
#else
                    (void)backend;
#endif

                    WGPURequestAdapterCallbackInfo callback{};
                    callback.mode = WGPUCallbackMode_WaitAnyOnly;
                    callback.callback = [](WGPURequestAdapterStatus status, WGPUAdapter adapter,
                                           WGPUStringView message, void *user_data, void *) {
                        auto &out = *static_cast<AdapterResult *>(user_data);
                        if (status == WGPURequestAdapterStatus_Success) {
                            out.adapter = adapter;
                        } else {
                            out.message = to_string(message);
                        }
                    };
                    callback.userdata1 = &result;

                    if (!wait_on(instance_, wgpuInstanceRequestAdapter(instance_, &options, callback)) ||
                        result.adapter == nullptr) {
                        continue;
                    }

                    // The two preferences commonly resolve to the same physical adapter; comparing
                    // the reported device IDs avoids listing it twice. On a browser that withholds
                    // this information (confirmed live: real WebGPU-enabled Firefox reports
                    // vendorID=deviceID=0 for every adapter, see the fallback-name comment in
                    // WebGpuAdapter's constructor above), a 0==0 match would falsely call every
                    // later preference a "duplicate" of the first regardless of whether the browser
                    // actually picked the same physical GPU -- so an all-zero pair is treated as "no
                    // signal" rather than "a match," at the cost of possibly listing one adapter
                    // twice on such a browser instead of silently dropping a real second GPU.
                    WGPUAdapterInfo info{};
                    bool duplicate = false;
                    if (wgpuAdapterGetInfo(result.adapter, &info) == WGPUStatus_Success) {
                        const bool has_real_id = info.vendorID != 0 || info.deviceID != 0;
                        if (has_real_id) {
                            for (WGPUAdapter existing : seen) {
                                WGPUAdapterInfo other{};
                                if (wgpuAdapterGetInfo(existing, &other) == WGPUStatus_Success) {
                                    duplicate = other.deviceID == info.deviceID &&
                                                other.vendorID == info.vendorID;
                                    wgpuAdapterInfoFreeMembers(other);
                                }
                                if (duplicate) {
                                    break;
                                }
                            }
                        }
                        wgpuAdapterInfoFreeMembers(info);
                    }
                    if (duplicate) {
                        wgpuAdapterRelease(result.adapter);
                        continue;
                    }

                    seen.push_back(result.adapter);
                    adapters.push_back(std::make_unique<WebGpuAdapter>(
                        instance_, result.adapter,
                        preference == WGPUPowerPreference_HighPerformance
                            ? "WebGPU Adapter (High Performance)"
                            : "WebGPU Adapter (Low Power)"));
                }
                }

                if (adapters.empty()) {
                    return std::unexpected(webgpu_error(
                        "enumerate_adapters",
                        "no adapter is reachable through the WebGPU backend matrix (D3D12, Vulkan, Metal)"));
                }
                return adapters;
            }

          private:
            WGPUInstance instance_ = nullptr;
#ifndef STURDY_PLATFORM_WEB
            std::unique_ptr<dawn::platform::Platform> cache_platform_;
#endif
        };

#ifndef STURDY_PLATFORM_WEB
        /// Dawn's own cache keys are not short hashes: they are the whole serialized compile request (shader
        /// source, entry points, pipeline layout, ...), which for a real shader/pipeline runs from hundreds of
        /// bytes to tens of kilobytes -- far past any filesystem's filename length limit. Reduced to a filename
        /// with the same FNV-1a 64-bit hash `Core/Slang/ShaderCache.cpp` already uses for exactly this purpose
        /// (mapping an arbitrary-length cache key to a short, safe file name). A 64-bit hash's collision risk is
        /// already negligible at any realistic number of cached shaders/pipelines, and Dawn's own
        /// `BlobCacheHashValidation` (on by default) stores and checks a hash of the payload itself on load, so
        /// a collision here would be caught and rejected rather than silently served, not just made unlikely.
        [[nodiscard]] u64 fnv1a_64(std::span<const std::byte> data) noexcept {
            u64 value = 0xcbf29ce484222325ull;
            for (std::byte b : data) {
                value = (value ^ static_cast<u64>(b)) * 0x100000001b3ull;
            }
            return value;
        }

        [[nodiscard]] std::string hex_encode_u64(u64 value) {
            static constexpr char digits[] = "0123456789abcdef";
            std::string out(16, '0');
            for (int i = 15; i >= 0; --i) {
                out[static_cast<usize>(i)] = digits[value & 0xF];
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
                static std::atomic<u64> temp_counter{0};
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
                return Foundation::cache_subdirectory("webgpu", std::filesystem::path{".cache/webgpu"});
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
#endif

        /// Creates the WebGPU instance the backend registry hands out.
        ///
        /// @param desc `desc` value used by the operation.
        ///
        /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] rhi::RhiExpected<std::unique_ptr<rhi::RhiInstance>> create_webgpu_instance(
            const rhi::InstanceDesc &desc) {
            // TimedWaitAny is what makes wgpuInstanceWaitAny usable to block on a future, which is
            // how every asynchronous WebGPU entry point is turned back into the synchronous call
            // the RHI declares.
            std::vector<WGPUInstanceFeatureName> required{WGPUInstanceFeatureName_TimedWaitAny};

            WGPUInstanceDescriptor instance_desc{};
            instance_desc.requiredFeatureCount = required.size();
            instance_desc.requiredFeatures = required.data();

#ifndef STURDY_PLATFORM_WEB
            // Dawn's toggles are how validation is controlled; the RHI's enable_validation maps onto
            // *disabling* Dawn's "skip_validation" rather than enabling anything. WGPUDawnTogglesDescriptor
            // is a Dawn-native extension with no equivalent in Emscripten's own webgpu.h (the
            // `emdawnwebgpu` port this backend uses on Web instead of a fetched Dawn) -- a browser's
            // WebGPU implementation has no such knob to turn from outside it, validation is however
            // much the browser itself decides to do, so there is nothing to configure here on Web.
            const char *enabled_toggles[] = {"allow_unsafe_apis"};
            const char *disabled_toggles[] = {"skip_validation"};
            WGPUDawnTogglesDescriptor toggles{};
            toggles.chain.sType = WGPUSType_DawnTogglesDescriptor;
            toggles.enabledToggleCount = 1;
            toggles.enabledToggles = enabled_toggles;
            if (desc.enable_validation) {
                toggles.disabledToggleCount = 1;
                toggles.disabledToggles = disabled_toggles;
            }

            // Chains a custom dawn::platform::Platform in, whose only job is answering
            // GetCachingInterface() with a disk-backed one (WebGpuDiskCachePlatform above), so Dawn's own
            // shader-translation and pipeline caches survive across process launches the same way the Vulkan
            // backend's VkPipelineCache now does. dawn::native::DawnInstanceDescriptor is a C++ type but is
            // layout-compatible with WGPUChainedStruct (Dawn's own webgpu_cpp.h static_asserts this), so it
            // chains onto the plain-C WGPUInstanceDescriptor exactly like WGPUDawnTogglesDescriptor above.
            auto cache_platform = std::make_unique<WebGpuDiskCachePlatform>();
            dawn::native::DawnInstanceDescriptor cache_desc;
            cache_desc.platform = cache_platform.get();
            cache_desc.nextInChain = reinterpret_cast<const wgpu::ChainedStruct *>(&toggles.chain);
            instance_desc.nextInChain = reinterpret_cast<WGPUChainedStruct *>(&cache_desc);
#endif

            WGPUInstance instance = wgpuCreateInstance(&instance_desc);
            if (instance == nullptr) {
                return std::unexpected(webgpu_error("wgpuCreateInstance"));
            }
#ifndef STURDY_PLATFORM_WEB
            return std::make_unique<WebGpuInstance>(instance, std::move(cache_platform));
#else
            return std::make_unique<WebGpuInstance>(instance);
#endif
        }

    } // namespace

    /// Returns this backend's registration entry.
    ///
    /// @return Returns the current backend registration value.
    /// @note This function does not throw exceptions.
    RHI::BackendRegistration webgpu_backend_registration() noexcept {
        return {.backend = RHI::BackendType::WebGpu, .name = "WebGPU", .create_instance = create_webgpu_instance};
    }

} // namespace SFT::Core::WebGpu
