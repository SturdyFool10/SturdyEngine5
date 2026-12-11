#include <Renderer/UI/SceneViewport.hpp>

namespace SFT::UI {

    SceneViewport::SceneViewport(Renderer::Renderer &renderer, Core::RenderSurfaceHandle surface, SceneViewportOptions options)
        : renderer_(&renderer), surface_(surface), options_(std::move(options)) {}

    SceneViewport::~SceneViewport() { release(); }

    void SceneViewport::release() noexcept {
        if (renderer_ != nullptr && target_) renderer_->destroy_offscreen_render_target(target_);
        target_ = {};
        extent_ = {};
    }

    bool SceneViewport::ensure(Core::Extent2D extent) {
        if (extent.x == 0 || extent.y == 0) return false;
        if (target_ && extent_.x == extent.x && extent_.y == extent.y) return true;
        if (target_) {
            if (renderer_->resize_offscreen_render_target(target_, extent)) {
                extent_ = extent;
                return true;
            }
            release(); // a target that cannot be resized is recreated
        }
        auto created = renderer_->create_offscreen_render_target(Renderer::OffscreenRenderTargetDescription{
            .extent = extent,
            .format = options_.hdr ? RHI::Format::RGBA16Float : RHI::Format::Undefined,
            .label = UString::from_c_str(options_.label.c_str()),
            .mip_levels = options_.mip_levels,
        });
        if (!created) return false;
        target_ = *created;
        extent_ = extent;
        return true;
    }

    Renderer::RenderFrameDesc SceneViewport::frame_desc(const Renderer::RenderViewDesc &view, u64 frame_index) const {
        Renderer::RenderFrameDesc desc{};
        desc.surface = surface_;
        desc.offscreen_target = target_;
        desc.frame.framebuffer_width = extent_.x;
        desc.frame.framebuffer_height = extent_.y;
        desc.frame.frame_index = frame_index;
        desc.view = view;
        return desc;
    }

    Core::RendererResult SceneViewport::render(const Renderer::RenderViewDesc &view, u64 frame_index) {
        if (!target_) {
            return Core::graphics_backend_error(Core::GraphicsBackendErrorCode::OperationFailed, "the scene viewport has no target (call ensure first)");
        }
        return renderer_->render_frame(frame_desc(view, frame_index));
    }

    bool SceneViewport::queue(const Renderer::RenderViewDesc &view, u64 frame_index) {
        if (!target_) {
            return false;
        }
        renderer_->queue_view(frame_desc(view, frame_index));
        return true;
    }

    Renderer::TextureHandle SceneViewport::texture() const { return target_ ? renderer_->offscreen_render_target_texture(target_) : Renderer::TextureHandle{}; }

} // namespace SFT::UI
