#include <Core/Vulkan/VulkanRenderPasses.hpp>

#include <Core/Vulkan/VulkanHelpers.hpp>

#include <algorithm>
#include <atomic>
#include <tracy/Tracy.hpp>

namespace SFT::Core::Vulkan {

    namespace {

        /// The caches that exist, so a view being destroyed can tell all of them. There is one per device in practice.
        struct Registry {
            std::mutex mutex;
            std::vector<VulkanRenderPassCache *> caches;
            std::atomic<u32> framebuffers{0};
        };

        Registry &registry() {
            static Registry instance;
            return instance;
        }

        constexpr u32 kKeyVersion = 1;

        /// The attachment layout a depth/stencil format is kept in between passes (see VulkanResourceStates).
        [[nodiscard]] VkImageLayout depth_stencil_layout(VkFormat format) noexcept {
            return vulkan_format_has_stencil(format) ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL : VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
        }

        [[nodiscard]] std::vector<u32> make_key(const VulkanRenderPassDesc &desc) {
            std::vector<u32> key;
            key.reserve(8 + desc.colors.size() * 4);
            key.push_back(kKeyVersion);
            key.push_back(static_cast<u32>(desc.samples));
            key.push_back(static_cast<u32>(desc.colors.size()));
            for (const VulkanPassColorAttachment &color : desc.colors) {
                key.push_back(static_cast<u32>(color.format));
                key.push_back(static_cast<u32>(color.load_op));
                key.push_back(static_cast<u32>(color.store_op));
                key.push_back(static_cast<u32>(color.resolve_format));
            }
            const VulkanPassDepthStencilAttachment &ds = desc.depth_stencil;
            key.push_back(static_cast<u32>(ds.format));
            key.push_back(static_cast<u32>(ds.depth_load_op));
            key.push_back(static_cast<u32>(ds.depth_store_op));
            key.push_back(static_cast<u32>(ds.stencil_load_op));
            key.push_back(static_cast<u32>(ds.stencil_store_op));
            key.push_back(static_cast<u32>(ds.resolve_format));
            key.push_back(static_cast<u32>(ds.depth_resolve_mode));
            key.push_back(static_cast<u32>(ds.stencil_resolve_mode));
            return key;
        }

        /// What compatibility keeps: formats and sample count. Operations and resolves are normalised away.
        [[nodiscard]] VulkanRenderPassDesc compatible_shape(const VulkanRenderPassDesc &desc) {
            VulkanRenderPassDesc shape;
            shape.samples = desc.samples;
            shape.colors.reserve(desc.colors.size());
            for (const VulkanPassColorAttachment &color : desc.colors) {
                shape.colors.push_back(VulkanPassColorAttachment{.format = color.format});
            }
            shape.depth_stencil.format = desc.depth_stencil.format;
            return shape;
        }

    } // namespace

    void notify_image_view_destroyed(VkImageView view) noexcept {
        Registry &reg = registry();
        if (reg.framebuffers.load(std::memory_order_acquire) == 0) {
            return;
        }
        std::lock_guard lock{reg.mutex};
        for (VulkanRenderPassCache *cache : reg.caches) {
            cache->forget_view(view);
        }
    }

    VulkanRenderPassCache::~VulkanRenderPassCache() { destroy(); }

    void VulkanRenderPassCache::init(VkDevice device) noexcept {
        device_ = device;
        Registry &reg = registry();
        std::lock_guard lock{reg.mutex};
        if (std::ranges::find(reg.caches, this) == reg.caches.end()) {
            reg.caches.push_back(this);
        }
    }

    RendererExpected<VkRenderPass> VulkanRenderPassCache::create_render_pass(const VulkanRenderPassDesc &desc) const {
        ZoneScopedN("VulkanRenderPassCache::create_render_pass");
        if (vkCreateRenderPass2 == nullptr) {
            return graphics_backend_error(GraphicsBackendErrorCode::Unsupported,
                                          "vkCreateRenderPass2 is not available: render passes need Vulkan 1.2 (or VK_KHR_create_renderpass2).");
        }

        std::vector<VkAttachmentDescription2> attachments;
        std::vector<VkAttachmentReference2> color_refs;
        std::vector<VkAttachmentReference2> resolve_refs;
        attachments.reserve(desc.colors.size() * 2 + 2);
        color_refs.reserve(desc.colors.size());
        resolve_refs.reserve(desc.colors.size());

        const auto describe = [&](VkFormat format, VkSampleCountFlagBits samples, VkAttachmentLoadOp load, VkAttachmentStoreOp store,
                                  VkAttachmentLoadOp stencil_load, VkAttachmentStoreOp stencil_store, VkImageLayout layout) {
            attachments.push_back(VkAttachmentDescription2{
                .sType = VK_STRUCTURE_TYPE_ATTACHMENT_DESCRIPTION_2,
                .format = format,
                .samples = samples,
                .loadOp = load,
                .storeOp = store,
                .stencilLoadOp = stencil_load,
                .stencilStoreOp = stencil_store,
                // The renderer moves attachments to their layout with its own barriers before the pass, as it does for dynamic rendering,
                // and leaves them there: the pass must not transition anything.
                .initialLayout = layout,
                .finalLayout = layout,
            });
            return static_cast<u32>(attachments.size() - 1);
        };
        const auto reference = [](u32 attachment, VkImageLayout layout, VkImageAspectFlags aspects) {
            return VkAttachmentReference2{
                .sType = VK_STRUCTURE_TYPE_ATTACHMENT_REFERENCE_2,
                .attachment = attachment,
                .layout = layout,
                .aspectMask = aspects,
            };
        };
        const VkAttachmentReference2 unused = reference(VK_ATTACHMENT_UNUSED, VK_IMAGE_LAYOUT_UNDEFINED, 0);

        for (const VulkanPassColorAttachment &color : desc.colors) {
            if (color.format == VK_FORMAT_UNDEFINED) {
                color_refs.push_back(unused);
                continue;
            }
            const u32 index = describe(color.format, desc.samples, color.load_op, color.store_op, VK_ATTACHMENT_LOAD_OP_DONT_CARE,
                                       VK_ATTACHMENT_STORE_OP_DONT_CARE, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
            color_refs.push_back(reference(index, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_ASPECT_COLOR_BIT));
        }

        const VulkanPassDepthStencilAttachment &ds = desc.depth_stencil;
        VkAttachmentReference2 depth_ref = unused;
        if (ds.format != VK_FORMAT_UNDEFINED) {
            const VkImageLayout layout = depth_stencil_layout(ds.format);
            const bool has_stencil = vulkan_format_has_stencil(ds.format);
            const u32 index = describe(ds.format, desc.samples, ds.depth_load_op, ds.depth_store_op,
                                       has_stencil ? ds.stencil_load_op : VK_ATTACHMENT_LOAD_OP_DONT_CARE,
                                       has_stencil ? ds.stencil_store_op : VK_ATTACHMENT_STORE_OP_DONT_CARE, layout);
            depth_ref = reference(index, layout, 0);
        }

        // Resolve targets come after every attachment they resolve, in the same order as the colors.
        bool any_color_resolve = false;
        for (const VulkanPassColorAttachment &color : desc.colors) {
            if (color.format != VK_FORMAT_UNDEFINED && color.resolve_format != VK_FORMAT_UNDEFINED) {
                const u32 index = describe(color.resolve_format, VK_SAMPLE_COUNT_1_BIT, VK_ATTACHMENT_LOAD_OP_DONT_CARE,
                                           VK_ATTACHMENT_STORE_OP_STORE, VK_ATTACHMENT_LOAD_OP_DONT_CARE, VK_ATTACHMENT_STORE_OP_DONT_CARE,
                                           VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
                resolve_refs.push_back(reference(index, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_ASPECT_COLOR_BIT));
                any_color_resolve = true;
            } else {
                resolve_refs.push_back(unused);
            }
        }

        VkAttachmentReference2 depth_resolve_ref = unused;
        const bool depth_resolve = ds.format != VK_FORMAT_UNDEFINED && ds.resolve_format != VK_FORMAT_UNDEFINED;
        if (depth_resolve) {
            const VkImageLayout layout = depth_stencil_layout(ds.resolve_format);
            const bool has_stencil = vulkan_format_has_stencil(ds.resolve_format);
            const u32 index = describe(ds.resolve_format, VK_SAMPLE_COUNT_1_BIT, VK_ATTACHMENT_LOAD_OP_DONT_CARE, VK_ATTACHMENT_STORE_OP_STORE,
                                       VK_ATTACHMENT_LOAD_OP_DONT_CARE, has_stencil ? VK_ATTACHMENT_STORE_OP_STORE : VK_ATTACHMENT_STORE_OP_DONT_CARE,
                                       layout);
            depth_resolve_ref = reference(index, layout, 0);
        }

        const VkSubpassDescriptionDepthStencilResolve depth_stencil_resolve{
            .sType = VK_STRUCTURE_TYPE_SUBPASS_DESCRIPTION_DEPTH_STENCIL_RESOLVE,
            .depthResolveMode = ds.depth_resolve_mode,
            .stencilResolveMode = ds.stencil_resolve_mode,
            .pDepthStencilResolveAttachment = &depth_resolve_ref,
        };
        const VkSubpassDescription2 subpass{
            .sType = VK_STRUCTURE_TYPE_SUBPASS_DESCRIPTION_2,
            .pNext = depth_resolve ? &depth_stencil_resolve : nullptr,
            .pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS,
            .colorAttachmentCount = static_cast<u32>(color_refs.size()),
            .pColorAttachments = color_refs.empty() ? nullptr : color_refs.data(),
            .pResolveAttachments = any_color_resolve ? resolve_refs.data() : nullptr,
            .pDepthStencilAttachment = ds.format != VK_FORMAT_UNDEFINED ? &depth_ref : nullptr,
        };
        const VkRenderPassCreateInfo2 info{
            .sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO_2,
            .attachmentCount = static_cast<u32>(attachments.size()),
            .pAttachments = attachments.empty() ? nullptr : attachments.data(),
            .subpassCount = 1,
            .pSubpasses = &subpass,
        };

        VkRenderPass pass = VK_NULL_HANDLE;
        if (const VkResult result = vkCreateRenderPass2(device_, &info, nullptr, &pass); result != VK_SUCCESS) {
            return graphics_backend_error(GraphicsBackendErrorCode::OperationFailed, vulkan_failure_message("vkCreateRenderPass2", result));
        }
        return pass;
    }

    RendererExpected<VkRenderPass> VulkanRenderPassCache::render_pass(const VulkanRenderPassDesc &desc) {
        std::lock_guard lock{mutex_};
        const std::vector<u32> key = make_key(desc);
        if (const auto found = render_passes_.find(key); found != render_passes_.end()) {
            return found->second;
        }
        auto created = create_render_pass(desc);
        if (!created) {
            return created;
        }
        render_passes_.emplace(key, *created);
        return created;
    }

    RendererExpected<VkRenderPass> VulkanRenderPassCache::compatible_render_pass(const VulkanRenderPassDesc &desc) {
        std::lock_guard lock{mutex_};
        const VulkanRenderPassDesc shape = compatible_shape(desc);
        const std::vector<u32> key = make_key(shape);
        if (const auto found = compatible_render_passes_.find(key); found != compatible_render_passes_.end()) {
            return found->second;
        }
        auto created = create_render_pass(shape);
        if (!created) {
            return created;
        }
        compatible_render_passes_.emplace(key, *created);
        return created;
    }

    RendererExpected<VkFramebuffer> VulkanRenderPassCache::framebuffer(VkRenderPass render_pass, const VulkanRenderPassDesc &desc,
                                                                       const VulkanPassViews &views, u32 width, u32 height) {
        ZoneScopedN("VulkanRenderPassCache::framebuffer");
        std::vector<VkImageView> ordered;
        ordered.reserve(views.colors.size() + views.color_resolves.size() + 2);
        for (usize i = 0; i < views.colors.size(); ++i) {
            if (i < desc.colors.size() && desc.colors[i].format != VK_FORMAT_UNDEFINED) {
                ordered.push_back(views.colors[i]);
            }
        }
        if (desc.depth_stencil.format != VK_FORMAT_UNDEFINED) {
            ordered.push_back(views.depth_stencil);
        }
        for (usize i = 0; i < views.color_resolves.size(); ++i) {
            if (views.color_resolves[i] != VK_NULL_HANDLE) {
                ordered.push_back(views.color_resolves[i]);
            }
        }
        if (views.depth_stencil_resolve != VK_NULL_HANDLE) {
            ordered.push_back(views.depth_stencil_resolve);
        }

        std::lock_guard lock{mutex_};
        for (const FramebufferEntry &entry : framebuffers_) {
            if (entry.render_pass == render_pass && entry.width == width && entry.height == height && entry.views == ordered) {
                return entry.framebuffer;
            }
        }
        const VkFramebufferCreateInfo info{
            .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
            .renderPass = render_pass,
            .attachmentCount = static_cast<u32>(ordered.size()),
            .pAttachments = ordered.empty() ? nullptr : ordered.data(),
            .width = width,
            .height = height,
            .layers = 1,
        };
        VkFramebuffer framebuffer = VK_NULL_HANDLE;
        if (const VkResult result = vkCreateFramebuffer(device_, &info, nullptr, &framebuffer); result != VK_SUCCESS) {
            return graphics_backend_error(GraphicsBackendErrorCode::OperationFailed, vulkan_failure_message("vkCreateFramebuffer", result));
        }
        framebuffers_.push_back(FramebufferEntry{std::move(ordered), render_pass, width, height, framebuffer});
        registry().framebuffers.fetch_add(1, std::memory_order_release);
        return framebuffer;
    }

    void VulkanRenderPassCache::forget_view(VkImageView view) noexcept {
        std::lock_guard lock{mutex_};
        const auto doomed = std::remove_if(framebuffers_.begin(), framebuffers_.end(), [&](FramebufferEntry &entry) {
            if (std::ranges::find(entry.views, view) == entry.views.end()) {
                return false;
            }
            vkDestroyFramebuffer(device_, entry.framebuffer, nullptr);
            registry().framebuffers.fetch_sub(1, std::memory_order_release);
            return true;
        });
        framebuffers_.erase(doomed, framebuffers_.end());
    }

    void VulkanRenderPassCache::destroy() noexcept {
        {
            Registry &reg = registry();
            std::lock_guard lock{reg.mutex};
            std::erase(reg.caches, this);
        }
        std::lock_guard lock{mutex_};
        if (device_ == VK_NULL_HANDLE) {
            return;
        }
        for (const FramebufferEntry &entry : framebuffers_) {
            vkDestroyFramebuffer(device_, entry.framebuffer, nullptr);
            registry().framebuffers.fetch_sub(1, std::memory_order_release);
        }
        framebuffers_.clear();
        for (const auto &[key, pass] : render_passes_) {
            vkDestroyRenderPass(device_, pass, nullptr);
        }
        for (const auto &[key, pass] : compatible_render_passes_) {
            vkDestroyRenderPass(device_, pass, nullptr);
        }
        render_passes_.clear();
        compatible_render_passes_.clear();
        device_ = VK_NULL_HANDLE;
    }

} // namespace SFT::Core::Vulkan
