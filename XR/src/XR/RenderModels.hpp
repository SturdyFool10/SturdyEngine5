#pragma once

// `XR_EXT_render_model` and `XR_EXT_interaction_render_model`: the runtime's own 3D models of the devices in the user's hands, as glTF, with the pose and
// visibility of their animatable nodes (a trigger that moves, a button that lights) each frame. Showing what the user actually holds, in the runtime's idea of
// where it is, is the difference between "some hands" and "my controllers".
//
// The model data (`RenderModelAsset`) is identified by a cache id: load it once, keep it across sessions and devices of the same kind. The per-device object
// (`RenderModel`) supplies the node states and the space the model hangs from.

#include <XR/Session.hpp>

#include <array>

namespace SFT::XR {

    /// The runtime's identifier for a model of a device; stable within a session.
    using RenderModelId = u64;

    /// Identifies a model asset for caching across sessions (`XrUuidEXT`).
    struct RenderModelCacheId {
        std::array<u8, 16> data{};
        friend bool operator==(const RenderModelCacheId &, const RenderModelCacheId &) = default;
    };

    /// A glTF model and the names of the nodes whose state changes at run time.
    struct RenderModelAsset {
        /// The glTF/GLB bytes.
        std::vector<u8> gltf;
        /// Node names in the order `RenderModel::node_states` reports them.
        std::vector<std::string> animatable_node_names;
    };

    struct RenderModelNodeState {
        Pose pose;
        bool visible = true;
    };

    class RenderModels;

    /// One device's model. Move-only; destroy before the session.
    class RenderModel {
      public:
        RenderModel() noexcept = default;
        ~RenderModel();
        RenderModel(const RenderModel &) = delete;
        RenderModel &operator=(const RenderModel &) = delete;
        RenderModel(RenderModel &&other) noexcept;
        RenderModel &operator=(RenderModel &&other) noexcept;

        [[nodiscard]] bool valid() const noexcept { return handle_ != XR_NULL_HANDLE; }
        [[nodiscard]] const RenderModelCacheId &cache_id() const noexcept { return cache_id_; }
        /// How many nodes `node_states` reports.
        [[nodiscard]] u32 animatable_node_count() const noexcept { return animatable_node_count_; }

        /// The space the model's origin follows (where the device is).
        [[nodiscard]] Expected<Space> create_space(const Session &session) const;

        /// Pose and visibility of each animatable node at `time`.
        ///
        /// @param time `FrameState::predicted_display_time`.
        [[nodiscard]] Expected<std::vector<RenderModelNodeState>> node_states(i64 time) const;

        /// The top-level user paths (`/user/hand/left`, ...) whose input this device provides, as strings (for a model that belongs to a hand).
        [[nodiscard]] Expected<std::vector<std::string>> user_paths() const;

      private:
        friend class RenderModels;
        void destroy() noexcept;

        const OpenXrApi *api_ = nullptr;
        XrInstance instance_ = XR_NULL_HANDLE;
        XrRenderModelEXT handle_ = XR_NULL_HANDLE;
        RenderModelCacheId cache_id_;
        u32 animatable_node_count_ = 0;
        const RenderModels *owner_ = nullptr;
        PFN_xrDestroyRenderModelEXT destroy_ = nullptr;
        PFN_xrGetRenderModelStateEXT state_ = nullptr;
        PFN_xrCreateRenderModelSpaceEXT create_space_ = nullptr;
        PFN_xrEnumerateRenderModelSubactionPathsEXT subaction_paths_ = nullptr;
    };

    /// The runtime's render models for one session.
    class RenderModels {
      public:
        RenderModels() noexcept = default;

        /// @param instance Instance with `XR_EXT_render_model` (and for controllers `XR_EXT_interaction_render_model`) enabled.
        /// @param session The session (must outlive this object).
        ///
        /// @return The object, or `Unsupported`.
        [[nodiscard]] static Expected<RenderModels> create(const Instance &instance, const Session &session);

        [[nodiscard]] bool can_enumerate_interaction_models() const noexcept { return enumerate_ != nullptr; }

        /// The models of the devices currently interacting (controllers in hand): `SessionUpdate::render_models_changed` says when to ask again.
        [[nodiscard]] Expected<std::vector<RenderModelId>> interaction_model_ids() const;

        /// Creates the per-device object for a model.
        ///
        /// @param id From `interaction_model_ids` (or another extension that hands out ids).
        /// @param gltf_extensions glTF extensions the application's renderer can load (`KHR_materials_unlit`, ...); the runtime restricts the model to them.
        [[nodiscard]] Expected<RenderModel> create_model(RenderModelId id, const std::vector<std::string> &gltf_extensions = {}) const;

        /// Downloads the glTF for a cache id (do this once per id and keep the result).
        ///
        /// @param cache_id From `RenderModel::cache_id`.
        [[nodiscard]] Expected<RenderModelAsset> load_asset(const RenderModelCacheId &cache_id) const;

      private:
        const OpenXrApi *api_ = nullptr;
        XrInstance instance_ = XR_NULL_HANDLE;
        XrSession session_ = XR_NULL_HANDLE;
        PFN_xrEnumerateInteractionRenderModelIdsEXT enumerate_ = nullptr;
        PFN_xrCreateRenderModelEXT create_ = nullptr;
        PFN_xrDestroyRenderModelEXT destroy_ = nullptr;
        PFN_xrGetRenderModelPropertiesEXT properties_ = nullptr;
        PFN_xrCreateRenderModelSpaceEXT create_space_ = nullptr;
        PFN_xrGetRenderModelStateEXT state_ = nullptr;
        PFN_xrEnumerateRenderModelSubactionPathsEXT subaction_paths_ = nullptr;
        PFN_xrCreateRenderModelAssetEXT create_asset_ = nullptr;
        PFN_xrDestroyRenderModelAssetEXT destroy_asset_ = nullptr;
        PFN_xrGetRenderModelAssetDataEXT asset_data_ = nullptr;
        PFN_xrGetRenderModelAssetPropertiesEXT asset_properties_ = nullptr;
    };

} // namespace SFT::XR
