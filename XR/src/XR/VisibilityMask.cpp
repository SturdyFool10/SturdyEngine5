#include <XR/VisibilityMask.hpp>

#include <format>

namespace SFT::XR {

    namespace {

        [[nodiscard]] XrVisibilityMaskTypeKHR to_xr(VisibilityMaskType type) noexcept {
            switch (type) {
                case VisibilityMaskType::HiddenTriangles: return XR_VISIBILITY_MASK_TYPE_HIDDEN_TRIANGLE_MESH_KHR;
                case VisibilityMaskType::VisibleTriangles: return XR_VISIBILITY_MASK_TYPE_VISIBLE_TRIANGLE_MESH_KHR;
                case VisibilityMaskType::LineLoop: return XR_VISIBILITY_MASK_TYPE_LINE_LOOP_KHR;
            }
            return XR_VISIBILITY_MASK_TYPE_HIDDEN_TRIANGLE_MESH_KHR;
        }

    } // namespace

    Expected<VisibilityMasks> VisibilityMasks::create(const Instance &instance, const Session &session, const ViewConfiguration &view_configuration) {
        if (!instance.features().visibility_mask) {
            return fail(ErrorKind::Unsupported, "XR_KHR_visibility_mask is not enabled (the runtime does not offer it, or it was disabled)");
        }
        VisibilityMasks masks;
        masks.get_mask_ = instance.function<PFN_xrGetVisibilityMaskKHR>("xrGetVisibilityMaskKHR");
        if (masks.get_mask_ == nullptr) {
            return fail(ErrorKind::Unsupported, "the runtime enables XR_KHR_visibility_mask but does not provide xrGetVisibilityMaskKHR");
        }
        masks.api_ = &session.api();
        masks.instance_ = session.instance_handle();
        masks.session_ = session.handle();
        masks.view_type_ = view_configuration.type;
        masks.view_count_ = static_cast<u32>(view_configuration.views.size());
        return masks;
    }

    Expected<const VisibilityMask *> VisibilityMasks::get(u32 view_index, VisibilityMaskType type) {
        if (view_index >= view_count_) {
            return fail(ErrorKind::Contract, std::format("visibility mask requested for view {} of {}", view_index, view_count_));
        }
        const auto key = std::make_pair(view_index, type);
        if (const auto found = cache_.find(key); found != cache_.end()) {
            return &found->second;
        }

        // The two-call idiom with two arrays: ask for the sizes, then fill.
        XrVisibilityMaskKHR query{XR_TYPE_VISIBILITY_MASK_KHR};
        if (const XrResult result = get_mask_(session_, view_type_, view_index, to_xr(type), &query); XR_FAILED(result)) {
            return std::unexpected(runtime_error(*api_, instance_, result, "xrGetVisibilityMaskKHR"));
        }
        std::vector<XrVector2f> vertices(query.vertexCountOutput);
        std::vector<u32> indices(query.indexCountOutput);
        XrVisibilityMaskKHR filled{XR_TYPE_VISIBILITY_MASK_KHR};
        filled.vertexCapacityInput = static_cast<u32>(vertices.size());
        filled.vertices = vertices.empty() ? nullptr : vertices.data();
        filled.indexCapacityInput = static_cast<u32>(indices.size());
        filled.indices = indices.empty() ? nullptr : indices.data();
        if (!vertices.empty() || !indices.empty()) {
            if (const XrResult result = get_mask_(session_, view_type_, view_index, to_xr(type), &filled); XR_FAILED(result)) {
                return std::unexpected(runtime_error(*api_, instance_, result, "xrGetVisibilityMaskKHR"));
            }
        }
        VisibilityMask mask;
        mask.vertices.reserve(filled.vertexCountOutput);
        for (u32 i = 0; i < filled.vertexCountOutput && i < vertices.size(); ++i) {
            mask.vertices.emplace_back(vertices[i].x, vertices[i].y);
        }
        indices.resize(std::min<usize>(filled.indexCountOutput, indices.size()));
        mask.indices = std::move(indices);
        return &cache_.emplace(key, std::move(mask)).first->second;
    }

    void VisibilityMasks::invalidate(u32 view_index) {
        for (auto it = cache_.begin(); it != cache_.end();) {
            it = it->first.first == view_index ? cache_.erase(it) : std::next(it);
        }
    }

    void VisibilityMasks::invalidate_views(u32 view_mask) {
        for (u32 view = 0; view < view_count_; ++view) {
            if ((view_mask & (1u << view)) != 0) {
                invalidate(view);
            }
        }
    }

} // namespace SFT::XR
