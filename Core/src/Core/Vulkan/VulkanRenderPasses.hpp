#pragma once

#include <Core/Vulkan/VulkanApiLevel.hpp>
#include <Core/GraphicsBackendError.hpp>

#include <map>
#include <mutex>
#include <span>
#include <vector>

namespace SFT::Core::Vulkan {

    /// Render passes for devices that have no dynamic rendering.
    ///
    /// The renderer describes a pass the way dynamic rendering does: attachment views with load/store operations, resolve targets, and
    /// pipelines that only know the formats and sample count they will draw into. Without `vkCmdBeginRendering` the same passes are
    /// expressed as a `VkRenderPass` with one subpass and a `VkFramebuffer` over the views. Both are created on first use and cached:
    ///  - a render pass per distinct shape (formats, samples, load/store operations, resolves). Layouts never change inside the pass
    ///    (initial == final == the attachment layout), because the renderer places its own barriers, exactly as it does for dynamic rendering.
    ///  - a *compatible* render pass per format/sample shape, which is what pipelines and render bundles are created against (render pass
    ///    compatibility ignores operations, layouts and, with a single subpass, resolves).
    ///  - a framebuffer per distinct set of views and extent, dropped when one of its views is destroyed.

    struct VulkanPassColorAttachment {
        VkFormat format = VK_FORMAT_UNDEFINED;
        VkAttachmentLoadOp load_op = VK_ATTACHMENT_LOAD_OP_LOAD;
        VkAttachmentStoreOp store_op = VK_ATTACHMENT_STORE_OP_STORE;
        /// Not `VK_FORMAT_UNDEFINED`: the attachment is resolved into a single-sampled attachment of this format.
        VkFormat resolve_format = VK_FORMAT_UNDEFINED;
    };

    struct VulkanPassDepthStencilAttachment {
        VkFormat format = VK_FORMAT_UNDEFINED;
        VkAttachmentLoadOp depth_load_op = VK_ATTACHMENT_LOAD_OP_LOAD;
        VkAttachmentStoreOp depth_store_op = VK_ATTACHMENT_STORE_OP_STORE;
        VkAttachmentLoadOp stencil_load_op = VK_ATTACHMENT_LOAD_OP_LOAD;
        VkAttachmentStoreOp stencil_store_op = VK_ATTACHMENT_STORE_OP_STORE;
        /// Not `VK_FORMAT_UNDEFINED`: the depth/stencil attachment is resolved into a single-sampled attachment of this format.
        VkFormat resolve_format = VK_FORMAT_UNDEFINED;
        VkResolveModeFlagBits depth_resolve_mode = VK_RESOLVE_MODE_NONE;
        VkResolveModeFlagBits stencil_resolve_mode = VK_RESOLVE_MODE_NONE;
    };

    struct VulkanRenderPassDesc {
        std::vector<VulkanPassColorAttachment> colors;
        VulkanPassDepthStencilAttachment depth_stencil;
        VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_1_BIT;
    };

    /// The attachments of a pass in the order a framebuffer wants them: colors, depth/stencil, color resolves, depth/stencil resolve.
    /// Views that the description does not use (no depth, no resolve) are left null and skipped.
    struct VulkanPassViews {
        std::vector<VkImageView> colors;
        VkImageView depth_stencil = VK_NULL_HANDLE;
        std::vector<VkImageView> color_resolves;
        VkImageView depth_stencil_resolve = VK_NULL_HANDLE;
    };

    class VulkanRenderPassCache {
      public:
        VulkanRenderPassCache() = default;
        ~VulkanRenderPassCache();
        VulkanRenderPassCache(const VulkanRenderPassCache &) = delete;
        VulkanRenderPassCache &operator=(const VulkanRenderPassCache &) = delete;

        /// Binds the cache to a device; render passes and framebuffers are created on it.
        void init(VkDevice device) noexcept;

        /// The render pass for `desc` with its operations and resolves (what `vkCmdBeginRenderPass` is given).
        [[nodiscard]] RendererExpected<VkRenderPass> render_pass(const VulkanRenderPassDesc &desc);

        /// A render pass that is *compatible* with every pass of the same formats and sample count: what pipelines and render bundles
        /// are created against. Operations and resolves of `desc` are ignored.
        [[nodiscard]] RendererExpected<VkRenderPass> compatible_render_pass(const VulkanRenderPassDesc &desc);

        /// The framebuffer of `render_pass` over `views` at the given extent (the render area's far corner).
        [[nodiscard]] RendererExpected<VkFramebuffer> framebuffer(VkRenderPass render_pass, const VulkanRenderPassDesc &desc,
                                                                   const VulkanPassViews &views, u32 width, u32 height);

        /// Drops every framebuffer that includes `view`; called when a view is destroyed.
        void forget_view(VkImageView view) noexcept;

        /// Destroys everything the cache created.
        void destroy() noexcept;

      private:
        struct FramebufferEntry {
            std::vector<VkImageView> views;
            VkRenderPass render_pass = VK_NULL_HANDLE;
            u32 width = 0;
            u32 height = 0;
            VkFramebuffer framebuffer = VK_NULL_HANDLE;
        };

        [[nodiscard]] RendererExpected<VkRenderPass> create_render_pass(const VulkanRenderPassDesc &desc) const;

        VkDevice device_ = VK_NULL_HANDLE;
        std::mutex mutex_;
        std::map<std::vector<u32>, VkRenderPass> render_passes_;
        std::map<std::vector<u32>, VkRenderPass> compatible_render_passes_;
        std::vector<FramebufferEntry> framebuffers_;
    };

    /// Tells the caches that `view` is about to be destroyed (a framebuffer over it would dangle). Cheap while no cache holds framebuffers.
    void notify_image_view_destroyed(VkImageView view) noexcept;

    /// Whether a format has a depth aspect / a stencil aspect.
    [[nodiscard]] constexpr bool vulkan_format_has_depth(VkFormat format) noexcept {
        return format == VK_FORMAT_D16_UNORM || format == VK_FORMAT_D16_UNORM_S8_UINT || format == VK_FORMAT_X8_D24_UNORM_PACK32 ||
               format == VK_FORMAT_D24_UNORM_S8_UINT || format == VK_FORMAT_D32_SFLOAT || format == VK_FORMAT_D32_SFLOAT_S8_UINT;
    }
    [[nodiscard]] constexpr bool vulkan_format_has_stencil(VkFormat format) noexcept {
        return format == VK_FORMAT_S8_UINT || format == VK_FORMAT_D16_UNORM_S8_UINT || format == VK_FORMAT_D24_UNORM_S8_UINT ||
               format == VK_FORMAT_D32_SFLOAT_S8_UINT;
    }

} // namespace SFT::Core::Vulkan
