#pragma once

// `XR_KHR_visibility_mask`: the part of each eye's image the lens never shows. Drawing a hidden-area mesh into the depth buffer (or stencil) before the scene makes
// the GPU skip the corners nobody sees, a typical 10 to 15 percent saving in fragment work for no visual change. The mesh is per eye, changes with the headset's
// settings (IPD, fit), and the runtime says so with an event; `VisibilityMasks` caches the meshes and drops one when it changes.

#include <XR/Session.hpp>

#include <map>

namespace SFT::XR {

    enum class VisibilityMaskType : u32 {
        /// Triangles covering what cannot be seen: draw to depth/stencil first and skip it.
        HiddenTriangles,
        /// Triangles covering what can be seen: the complement; draw instead of a full-screen pass.
        VisibleTriangles,
        /// The outline of the visible area (for a vignette or a stencil by line loop).
        LineLoop,
    };

    /// A mesh in the extension's coordinates for the eye: positions in the plane at z = -1 of the eye's view space (tangent coordinates, so a vertex at (tan, tan)
    /// is the direction through it), triangle list indices (or a loop's order).
    struct VisibilityMask {
        std::vector<glm::vec2> vertices;
        std::vector<u32> indices;

        [[nodiscard]] bool empty() const noexcept { return vertices.empty(); }
    };

    /// The masks of a session, fetched on demand and kept until the runtime says they changed.
    class VisibilityMasks {
      public:
        VisibilityMasks() noexcept = default;

        /// @param instance Instance with `XR_KHR_visibility_mask` enabled.
        /// @param session The session (must outlive this object).
        /// @param view_configuration From `Instance::get_view_configuration`.
        ///
        /// @return The cache, or `Unsupported` when the runtime offers no masks.
        [[nodiscard]] static Expected<VisibilityMasks> create(const Instance &instance, const Session &session, const ViewConfiguration &view_configuration);

        /// The mask of one view, fetched the first time and after a change.
        ///
        /// @param view_index 0 left, 1 right.
        /// @param type Which mesh.
        ///
        /// @return The mask (an empty mask means the runtime has none for this view: draw everything), or the runtime's error.
        [[nodiscard]] Expected<const VisibilityMask *> get(u32 view_index, VisibilityMaskType type);

        /// Drops what is cached for a view; call for `SessionUpdate::visibility_mask_changed_views`.
        ///
        /// @param view_index The view that changed.
        void invalidate(u32 view_index);

        /// Drops everything cached for the views set in `view_mask`.
        void invalidate_views(u32 view_mask);

        [[nodiscard]] u32 view_count() const noexcept { return view_count_; }

      private:
        const OpenXrApi *api_ = nullptr;
        XrInstance instance_ = XR_NULL_HANDLE;
        XrSession session_ = XR_NULL_HANDLE;
        XrViewConfigurationType view_type_ = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
        u32 view_count_ = 0;
        PFN_xrGetVisibilityMaskKHR get_mask_ = nullptr;
        std::map<std::pair<u32, VisibilityMaskType>, VisibilityMask> cache_;
    };

} // namespace SFT::XR
