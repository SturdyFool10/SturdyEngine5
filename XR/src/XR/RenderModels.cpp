#include <XR/RenderModels.hpp>

#include <algorithm>
#include <cstring>
#include <format>

namespace SFT::XR {

    namespace {

        [[nodiscard]] Pose pose_from(const XrPosef &pose) noexcept {
            return Pose{glm::vec3(pose.position.x, pose.position.y, pose.position.z),
                        glm::quat(pose.orientation.w, pose.orientation.x, pose.orientation.y, pose.orientation.z)};
        }

    } // namespace

    // ---- RenderModel ----------------------------------------------------------------------------------------------------------------------------

    RenderModel::~RenderModel() { destroy(); }

    RenderModel::RenderModel(RenderModel &&other) noexcept
        : api_(other.api_), instance_(other.instance_), handle_(other.handle_), cache_id_(other.cache_id_), animatable_node_count_(other.animatable_node_count_),
          owner_(other.owner_), destroy_(other.destroy_), state_(other.state_), create_space_(other.create_space_), subaction_paths_(other.subaction_paths_) {
        other.handle_ = XR_NULL_HANDLE;
    }

    RenderModel &RenderModel::operator=(RenderModel &&other) noexcept {
        if (this != &other) {
            destroy();
            api_ = other.api_;
            instance_ = other.instance_;
            handle_ = other.handle_;
            cache_id_ = other.cache_id_;
            animatable_node_count_ = other.animatable_node_count_;
            owner_ = other.owner_;
            destroy_ = other.destroy_;
            state_ = other.state_;
            create_space_ = other.create_space_;
            subaction_paths_ = other.subaction_paths_;
            other.handle_ = XR_NULL_HANDLE;
        }
        return *this;
    }

    void RenderModel::destroy() noexcept {
        if (handle_ != XR_NULL_HANDLE && destroy_ != nullptr) {
            (void)destroy_(handle_);
        }
        handle_ = XR_NULL_HANDLE;
    }

    Expected<Space> RenderModel::create_space(const Session &session) const {
        XrRenderModelSpaceCreateInfoEXT info{XR_TYPE_RENDER_MODEL_SPACE_CREATE_INFO_EXT};
        info.renderModel = handle_;
        Space space;
        space.api_ = api_;
        space.instance_ = instance_;
        if (const XrResult result = create_space_(session.handle(), &info, &space.handle_); XR_FAILED(result)) {
            space.handle_ = XR_NULL_HANDLE;
            return std::unexpected(runtime_error(*api_, instance_, result, "xrCreateRenderModelSpaceEXT"));
        }
        return space;
    }

    Expected<std::vector<RenderModelNodeState>> RenderModel::node_states(i64 time) const {
        std::vector<XrRenderModelNodeStateEXT> nodes(animatable_node_count_);
        XrRenderModelStateGetInfoEXT info{XR_TYPE_RENDER_MODEL_STATE_GET_INFO_EXT};
        info.displayTime = time;
        XrRenderModelStateEXT state{XR_TYPE_RENDER_MODEL_STATE_EXT};
        state.nodeStateCount = animatable_node_count_;
        state.nodeStates = nodes.empty() ? nullptr : nodes.data();
        if (const XrResult result = state_(handle_, &info, &state); XR_FAILED(result)) {
            return std::unexpected(runtime_error(*api_, instance_, result, "xrGetRenderModelStateEXT"));
        }
        std::vector<RenderModelNodeState> out;
        out.reserve(std::min<usize>(state.nodeStateCount, nodes.size()));
        for (u32 i = 0; i < state.nodeStateCount && i < nodes.size(); ++i) {
            out.push_back(RenderModelNodeState{pose_from(nodes[i].nodePose), nodes[i].isVisible == XR_TRUE});
        }
        return out;
    }

    Expected<std::vector<std::string>> RenderModel::user_paths() const {
        if (subaction_paths_ == nullptr) {
            return std::vector<std::string>{};
        }
        XrInteractionRenderModelSubactionPathInfoEXT info{XR_TYPE_INTERACTION_RENDER_MODEL_SUBACTION_PATH_INFO_EXT};
        u32 count = 0;
        if (const XrResult result = subaction_paths_(handle_, &info, 0, &count, nullptr); XR_FAILED(result)) {
            return std::unexpected(runtime_error(*api_, instance_, result, "xrEnumerateRenderModelSubactionPathsEXT"));
        }
        std::vector<XrPath> paths(count);
        if (count > 0) {
            if (const XrResult result = subaction_paths_(handle_, &info, count, &count, paths.data()); XR_FAILED(result)) {
                return std::unexpected(runtime_error(*api_, instance_, result, "xrEnumerateRenderModelSubactionPathsEXT"));
            }
        }
        std::vector<std::string> out;
        for (u32 i = 0; i < count && i < paths.size(); ++i) {
            u32 length = 0;
            if (XR_FAILED(api_->xrPathToString(instance_, paths[i], 0, &length, nullptr))) {
                continue;
            }
            std::string text(length, '\0');
            if (XR_FAILED(api_->xrPathToString(instance_, paths[i], length, &length, text.data()))) {
                continue;
            }
            while (!text.empty() && text.back() == '\0') {
                text.pop_back();
            }
            out.push_back(std::move(text));
        }
        return out;
    }

    // ---- RenderModels ---------------------------------------------------------------------------------------------------------------------------

    Expected<RenderModels> RenderModels::create(const Instance &instance, const Session &session) {
        if (!instance.features().render_model) {
            return fail(ErrorKind::Unsupported, "XR_EXT_render_model is not enabled (the runtime does not offer it, or it was disabled)");
        }
        RenderModels models;
        models.create_ = instance.function<PFN_xrCreateRenderModelEXT>("xrCreateRenderModelEXT");
        models.destroy_ = instance.function<PFN_xrDestroyRenderModelEXT>("xrDestroyRenderModelEXT");
        models.properties_ = instance.function<PFN_xrGetRenderModelPropertiesEXT>("xrGetRenderModelPropertiesEXT");
        models.create_space_ = instance.function<PFN_xrCreateRenderModelSpaceEXT>("xrCreateRenderModelSpaceEXT");
        models.state_ = instance.function<PFN_xrGetRenderModelStateEXT>("xrGetRenderModelStateEXT");
        models.create_asset_ = instance.function<PFN_xrCreateRenderModelAssetEXT>("xrCreateRenderModelAssetEXT");
        models.destroy_asset_ = instance.function<PFN_xrDestroyRenderModelAssetEXT>("xrDestroyRenderModelAssetEXT");
        models.asset_data_ = instance.function<PFN_xrGetRenderModelAssetDataEXT>("xrGetRenderModelAssetDataEXT");
        models.asset_properties_ = instance.function<PFN_xrGetRenderModelAssetPropertiesEXT>("xrGetRenderModelAssetPropertiesEXT");
        if (!models.create_ || !models.destroy_ || !models.properties_ || !models.create_space_ || !models.state_ || !models.create_asset_ || !models.destroy_asset_ ||
            !models.asset_data_ || !models.asset_properties_) {
            return fail(ErrorKind::Unsupported, "the runtime enables XR_EXT_render_model but does not provide all of its functions");
        }
        if (instance.features().interaction_render_model) {
            models.enumerate_ = instance.function<PFN_xrEnumerateInteractionRenderModelIdsEXT>("xrEnumerateInteractionRenderModelIdsEXT");
            models.subaction_paths_ = instance.function<PFN_xrEnumerateRenderModelSubactionPathsEXT>("xrEnumerateRenderModelSubactionPathsEXT");
        }
        models.api_ = &session.api();
        models.instance_ = session.instance_handle();
        models.session_ = session.handle();
        return models;
    }

    Expected<std::vector<RenderModelId>> RenderModels::interaction_model_ids() const {
        if (enumerate_ == nullptr) {
            return fail(ErrorKind::Unsupported, "XR_EXT_interaction_render_model is not available");
        }
        XrInteractionRenderModelIdsEnumerateInfoEXT info{XR_TYPE_INTERACTION_RENDER_MODEL_IDS_ENUMERATE_INFO_EXT};
        u32 count = 0;
        if (const XrResult result = enumerate_(session_, &info, 0, &count, nullptr); XR_FAILED(result)) {
            return std::unexpected(runtime_error(*api_, instance_, result, "xrEnumerateInteractionRenderModelIdsEXT"));
        }
        std::vector<XrRenderModelIdEXT> ids(count);
        if (count > 0) {
            if (const XrResult result = enumerate_(session_, &info, count, &count, ids.data()); XR_FAILED(result)) {
                return std::unexpected(runtime_error(*api_, instance_, result, "xrEnumerateInteractionRenderModelIdsEXT"));
            }
        }
        ids.resize(std::min<usize>(count, ids.size()));
        return std::vector<RenderModelId>(ids.begin(), ids.end());
    }

    Expected<RenderModel> RenderModels::create_model(RenderModelId id, const std::vector<std::string> &gltf_extensions) const {
        std::vector<const char *> extensions;
        for (const std::string &name : gltf_extensions) {
            extensions.push_back(name.c_str());
        }
        XrRenderModelCreateInfoEXT info{XR_TYPE_RENDER_MODEL_CREATE_INFO_EXT};
        info.renderModelId = id;
        info.gltfExtensionCount = static_cast<u32>(extensions.size());
        info.gltfExtensions = extensions.empty() ? nullptr : extensions.data();

        RenderModel model;
        if (const XrResult result = create_(session_, &info, &model.handle_); XR_FAILED(result)) {
            model.handle_ = XR_NULL_HANDLE;
            return std::unexpected(runtime_error(*api_, instance_, result, "xrCreateRenderModelEXT"));
        }
        model.api_ = api_;
        model.instance_ = instance_;
        model.owner_ = this;
        model.destroy_ = destroy_;
        model.state_ = state_;
        model.create_space_ = create_space_;
        model.subaction_paths_ = subaction_paths_;

        XrRenderModelPropertiesGetInfoEXT get{XR_TYPE_RENDER_MODEL_PROPERTIES_GET_INFO_EXT};
        XrRenderModelPropertiesEXT properties{XR_TYPE_RENDER_MODEL_PROPERTIES_EXT};
        if (const XrResult result = properties_(model.handle_, &get, &properties); XR_FAILED(result)) {
            return std::unexpected(runtime_error(*api_, instance_, result, "xrGetRenderModelPropertiesEXT")); // ~RenderModel destroys the model
        }
        std::memcpy(model.cache_id_.data.data(), properties.cacheId.data, model.cache_id_.data.size());
        model.animatable_node_count_ = properties.animatableNodeCount;
        return model;
    }

    Expected<RenderModelAsset> RenderModels::load_asset(const RenderModelCacheId &cache_id) const {
        XrRenderModelAssetCreateInfoEXT create{XR_TYPE_RENDER_MODEL_ASSET_CREATE_INFO_EXT};
        std::memcpy(create.cacheId.data, cache_id.data.data(), cache_id.data.size());
        XrRenderModelAssetEXT asset = XR_NULL_HANDLE;
        if (const XrResult result = create_asset_(session_, &create, &asset); XR_FAILED(result)) {
            return std::unexpected(runtime_error(*api_, instance_, result, "xrCreateRenderModelAssetEXT"));
        }
        // The asset handle only lives for this call: the glTF bytes and node names are copied out, so the caller keeps data, not a handle.
        struct AssetGuard {
            PFN_xrDestroyRenderModelAssetEXT destroy;
            XrRenderModelAssetEXT handle;
            ~AssetGuard() { (void)destroy(handle); }
        } guard{destroy_asset_, asset};

        RenderModelAsset out;
        XrRenderModelAssetDataGetInfoEXT data_info{XR_TYPE_RENDER_MODEL_ASSET_DATA_GET_INFO_EXT};
        XrRenderModelAssetDataEXT data{XR_TYPE_RENDER_MODEL_ASSET_DATA_EXT};
        if (const XrResult result = asset_data_(asset, &data_info, &data); XR_FAILED(result)) {
            return std::unexpected(runtime_error(*api_, instance_, result, "xrGetRenderModelAssetDataEXT"));
        }
        out.gltf.resize(data.bufferCountOutput);
        if (!out.gltf.empty()) {
            data.bufferCapacityInput = static_cast<u32>(out.gltf.size());
            data.buffer = out.gltf.data();
            if (const XrResult result = asset_data_(asset, &data_info, &data); XR_FAILED(result)) {
                return std::unexpected(runtime_error(*api_, instance_, result, "xrGetRenderModelAssetDataEXT"));
            }
            out.gltf.resize(std::min<usize>(data.bufferCountOutput, out.gltf.size()));
        }

        XrRenderModelAssetPropertiesGetInfoEXT props_info{XR_TYPE_RENDER_MODEL_ASSET_PROPERTIES_GET_INFO_EXT};
        XrRenderModelAssetPropertiesEXT props{XR_TYPE_RENDER_MODEL_ASSET_PROPERTIES_EXT};
        if (const XrResult result = asset_properties_(asset, &props_info, &props); XR_FAILED(result)) {
            return std::unexpected(runtime_error(*api_, instance_, result, "xrGetRenderModelAssetPropertiesEXT"));
        }
        std::vector<XrRenderModelAssetNodePropertiesEXT> nodes(props.nodePropertyCount);
        if (!nodes.empty()) {
            props.nodePropertyCount = static_cast<u32>(nodes.size());
            props.nodeProperties = nodes.data();
            if (const XrResult result = asset_properties_(asset, &props_info, &props); XR_FAILED(result)) {
                return std::unexpected(runtime_error(*api_, instance_, result, "xrGetRenderModelAssetPropertiesEXT"));
            }
            for (u32 i = 0; i < props.nodePropertyCount && i < nodes.size(); ++i) {
                nodes[i].uniqueName[XR_MAX_RENDER_MODEL_ASSET_NODE_NAME_SIZE_EXT - 1] = '\0';
                out.animatable_node_names.emplace_back(nodes[i].uniqueName);
            }
        }
        return out;
    }

} // namespace SFT::XR
