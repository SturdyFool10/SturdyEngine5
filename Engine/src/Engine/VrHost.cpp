#include <Engine/VrHost.hpp>

#include <Engine/EngineModule.hpp>

#include <Foundation/Foundation.hpp>

#include <Gaze/Global.hpp>

#include <format>

#if !defined(STURDY_GRAPHICS_PLATFORM_WEB)
#include <Core/Vulkan/Rhi/VulkanNativeAccessExtension.hpp>
#include <Core/Vulkan/Xr/VulkanXr.hpp>
#endif

namespace SFT::Engine {

    namespace {

#if !defined(STURDY_GRAPHICS_PLATFORM_WEB)

        // VkFormat values (the OpenXR swapchain format list uses the API's own numbers): sRGB colour first so the compositor sees what the renderer wrote, then
        // wider formats; depth from the usual 32-bit float down.
        constexpr i64 color_formats[] = {43 /*R8G8B8A8_SRGB*/, 50 /*B8G8R8A8_SRGB*/, 97 /*R16G16B16A16_SFLOAT*/, 37 /*R8G8B8A8_UNORM*/};
        constexpr i64 depth_formats[] = {126 /*D32_SFLOAT*/, 129 /*D24_UNORM_S8_UINT*/, 130 /*D32_SFLOAT_S8_UINT*/, 124 /*D16_UNORM*/};

        /// Vulkan: the runtime creates the instance, names the GPU and creates the device (`XR_KHR_vulkan_enable2`), through the engine's own live device switch.
        class VulkanVrHost final : public XR::VrGraphicsHost {
          public:
            explicit VulkanVrHost(Engine &engine) : engine_(engine) {}

            [[nodiscard]] std::string_view extension_name() const override { return images_.extension_name(); }
            [[nodiscard]] const XR::GraphicsBackend &images() const override { return images_; }
            [[nodiscard]] std::span<const i64> preferred_color_formats() const override { return color_formats; }
            [[nodiscard]] std::span<const i64> preferred_depth_formats() const override { return depth_formats; }

            [[nodiscard]] XR::Expected<void> attach(const XR::Instance &instance, const XR::SystemInfo &system) override {
                // The device is replaced only when the hooks are not already installed for this OpenXR instance, or when something else replaced it since.
                const bool current = hooks_ && hooks_instance_ == instance.handle() && engine_.device_generation() == device_generation_;
                if (!current) {
                    auto requirements = Core::Vulkan::Xr::query_requirements(instance, system.id);
                    if (!requirements) {
                        return std::unexpected(std::move(requirements.error()));
                    }
                    auto hooks = Core::Vulkan::Xr::make_hooks(instance, system.id, vkGetInstanceProcAddr);
                    if (!hooks) {
                        return std::unexpected(std::move(hooks.error()));
                    }
                    hooks_ = *hooks;
                    hooks_instance_ = instance.handle();

                    DeviceRequest request;
                    request.backend = RHI::BackendType::Vulkan;
                    request.force_recreate = true;
                    request.xr_graphics_hooks = std::shared_ptr<const void>(hooks_, hooks_.get());
                    const DeviceSwitchResult result = engine_.switch_device(request);
                    if (result.outcome == DeviceSwitchOutcome::Failed) {
                        hooks_.reset();
                        return XR::fail(XR::ErrorKind::Runtime, std::format("the engine could not move its graphics device to the headset's GPU: {}", result.reason));
                    }
                    device_generation_ = engine_.device_generation();
                }

                // The session binding is the device's own handles, which the native-access extension publishes.
                RHI::RhiDevice *device = engine_.rhi_device();
                auto *native = device == nullptr ? nullptr
                                                 : static_cast<Core::Vulkan::VulkanNativeAccessExtension *>(
                                                       device->extension_interface(Core::Vulkan::VulkanNativeAccessExtension::id()));
                if (native == nullptr) {
                    return XR::fail(XR::ErrorKind::Runtime, "the graphics device does not publish its native handles, which the OpenXR session needs");
                }
                const RHI::QueueLane graphics{RHI::QueueClass::Graphics, 0};
                binding_ = Core::Vulkan::Xr::make_binding(native->native_instance(), native->native_physical_device(), native->native_device(),
                                                          native->native_queue_family(graphics), 0);
                return {};
            }

            [[nodiscard]] const void *session_binding() const override { return &binding_; }

            void detach() override {
                if (!hooks_ || shutting_down_) {
                    hooks_.reset();
                    return;
                }
                // Back to the engine's ordinary device choice, live.
                DeviceRequest request;
                request.backend = RHI::BackendType::Vulkan;
                request.xr_graphics_hooks = std::shared_ptr<const void>{};
                const DeviceSwitchResult result = engine_.switch_device(request);
                if (result.outcome == DeviceSwitchOutcome::Failed) {
                    Foundation::log_warn("VR: could not return the graphics device to ordinary selection: {}", result.reason);
                }
                hooks_.reset();
                hooks_instance_ = XR_NULL_HANDLE;
            }

            [[nodiscard]] u64 device_generation() const override { return engine_.device_generation(); }

            void engine_is_shutting_down() noexcept { shutting_down_ = true; }

          private:
            Engine &engine_;
            Core::Vulkan::Xr::VulkanXrBackend images_;
            std::shared_ptr<Core::Vulkan::VulkanXrHooks> hooks_;
            XrInstance hooks_instance_ = XR_NULL_HANDLE;
            u64 device_generation_ = 0;
            XrGraphicsBindingVulkan2KHR binding_{XR_TYPE_GRAPHICS_BINDING_VULKAN2_KHR};
            bool shutting_down_ = false;
        };

#else

        /// A platform with no OpenXR graphics binding (the Web build): VR is a setting like any other, and it waits with a reason.
        class NoVrHost final : public XR::VrGraphicsHost {
          public:
            [[nodiscard]] std::string_view extension_name() const override { return "XR_KHR_vulkan_enable2"; }
            [[nodiscard]] const XR::GraphicsBackend &images() const override { return images_; }
            [[nodiscard]] std::span<const i64> preferred_color_formats() const override { return {}; }
            [[nodiscard]] std::span<const i64> preferred_depth_formats() const override { return {}; }
            [[nodiscard]] XR::Expected<void> attach(const XR::Instance &, const XR::SystemInfo &) override {
                return XR::fail(XR::ErrorKind::Unsupported, "VR is not available on this platform");
            }
            [[nodiscard]] const void *session_binding() const override { return nullptr; }
            void detach() override {}
            [[nodiscard]] u64 device_generation() const override { return 0; }

          private:
            struct Images final : XR::GraphicsBackend {
                [[nodiscard]] std::string_view extension_name() const override { return "XR_KHR_vulkan_enable2"; }
                [[nodiscard]] XrStructureType swapchain_image_type() const override { return XR_TYPE_UNKNOWN; }
                [[nodiscard]] usize swapchain_image_size() const override { return sizeof(XrSwapchainImageBaseHeader); }
                [[nodiscard]] u64 native_image(const XrSwapchainImageBaseHeader &) const override { return 0; }
            } images_;
        };

#endif

    } // namespace

    EngineVr::EngineVr(Engine &engine) {
#if !defined(STURDY_GRAPHICS_PLATFORM_WEB)
        host_ = std::make_unique<VulkanVrHost>(engine);
#else
        (void)engine;
        host_ = std::make_unique<NoVrHost>();
#endif
        XR::VrRuntimeDesc desc;
        desc.host = host_.get();
        desc.gaze = &Gaze::global_service();
        auto created = XR::VrRuntime::create(std::move(desc));
        runtime_ = std::move(*created); // a host is always supplied, so creation cannot fail
    }

    EngineVr::~EngineVr() {
#if !defined(STURDY_GRAPHICS_PLATFORM_WEB)
        // The engine is going away: do not switch its device back on the way out.
        static_cast<VulkanVrHost *>(host_.get())->engine_is_shutting_down();
#endif
        runtime_.reset();
    }

    void EngineVr::update(i64 now_ns) {
        if (auto result = runtime_->update(now_ns); !result) {
            Foundation::log_warn("VR update failed: {}", result.error().message);
        }
    }

    // ---- Engine ----------------------------------------------------------------------------------------------------------------------------------

    XR::VrRuntime &Engine::vr() {
        if (!vr_) {
            vr_ = std::make_shared<EngineVr>(*this);
        }
        return vr_->runtime();
    }

} // namespace SFT::Engine
