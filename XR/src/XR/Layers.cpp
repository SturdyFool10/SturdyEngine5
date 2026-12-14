#include <XR/Layers.hpp>

#include <format>

namespace SFT::XR {

    namespace {

        [[nodiscard]] XrPosef to_xr(const Pose &pose) noexcept {
            XrPosef out;
            out.orientation = XrQuaternionf{pose.orientation.x, pose.orientation.y, pose.orientation.z, pose.orientation.w};
            out.position = XrVector3f{pose.position.x, pose.position.y, pose.position.z};
            return out;
        }

        [[nodiscard]] XrEyeVisibility to_xr(EyeVisibility eyes) noexcept {
            switch (eyes) {
                case EyeVisibility::Left: return XR_EYE_VISIBILITY_LEFT;
                case EyeVisibility::Right: return XR_EYE_VISIBILITY_RIGHT;
                default: return XR_EYE_VISIBILITY_BOTH;
            }
        }

        [[nodiscard]] XrCompositionLayerFlags to_xr(const LayerFlags &flags) noexcept {
            XrCompositionLayerFlags out = 0;
            if (flags.correct_chromatic_aberration) out |= XR_COMPOSITION_LAYER_CORRECT_CHROMATIC_ABERRATION_BIT;
            if (flags.blend_texture_source_alpha) out |= XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
            if (flags.unpremultiplied_alpha) out |= XR_COMPOSITION_LAYER_UNPREMULTIPLIED_ALPHA_BIT;
            if (flags.inverted_alpha) out |= XR_COMPOSITION_LAYER_INVERTED_ALPHA_BIT_EXT;
            return out;
        }

        /// Where the structures the runtime reads live until `xrEndFrame` returns. One instance per thread is reused for every frame: each vector is reserved for the
        /// worst case of the layers being submitted before anything is pushed (so no push reallocates and the pointers handed to the runtime stay valid), and its
        /// capacity is kept between frames, so after the first frame a submission allocates nothing.
        struct Storage {
            std::vector<XrCompositionLayerProjection> projections;
            std::vector<std::array<XrCompositionLayerProjectionView, max_views>> projection_views;
            std::vector<XrCompositionLayerDepthInfoKHR> depths;
            std::vector<XrFrameSynthesisInfoEXT> synthesis;
            std::vector<XrCompositionLayerQuad> quads;
            std::vector<XrCompositionLayerCylinderKHR> cylinders;
            std::vector<XrCompositionLayerEquirectKHR> equirects;
            std::vector<XrCompositionLayerEquirect2KHR> equirect2s;
            std::vector<XrCompositionLayerCubeKHR> cubes;
            std::vector<XrCompositionLayerColorScaleBiasKHR> scale_biases;
            std::vector<const XrCompositionLayerBaseHeader *> headers;

            void reset(usize layers) {
                const auto prepare = [layers](auto &vector, usize per_layer) {
                    vector.clear();
                    vector.reserve(layers * per_layer);
                };
                prepare(projections, 1);
                prepare(projection_views, 1);
                prepare(depths, max_views);
                prepare(synthesis, max_views);
                prepare(quads, 1);
                prepare(cylinders, 1);
                prepare(equirects, 1);
                prepare(equirect2s, 1);
                prepare(cubes, 1);
                prepare(scale_biases, 1);
                prepare(headers, 1);
            }
        };

        [[nodiscard]] Expected<XrSwapchainSubImage> sub_image(const SubImage &image, const char *what) {
            if (image.swapchain == nullptr || !image.swapchain->valid()) {
                return fail(ErrorKind::Contract, std::format("{} has no swapchain", what));
            }
            XrSwapchainSubImage out{};
            out.swapchain = image.swapchain->handle();
            out.imageRect.offset = XrOffset2Di{image.x, image.y};
            out.imageRect.extent = XrExtent2Di{static_cast<i32>(image.width), static_cast<i32>(image.height)};
            out.imageArrayIndex = image.array_index;
            return out;
        }

        [[nodiscard]] Expected<void> need(bool available, const char *extension, const char *for_what) {
            if (!available) {
                return fail(ErrorKind::Unsupported, std::format("{} needs {}, which is not enabled on this instance (the runtime does not offer it, or it was disabled)", for_what, extension));
            }
            return {};
        }

        /// The colour scale/bias structure, to chain on a layer; null when none.
        [[nodiscard]] Expected<const void *> color_chain(Storage &storage, const std::optional<ColorScaleBias> &bias, const Features &features) {
            if (!bias) {
                return static_cast<const void *>(nullptr);
            }
            if (auto ok = need(features.layer_color_scale_bias, "XR_KHR_composition_layer_color_scale_bias", "a colour scale/bias"); !ok) {
                return std::unexpected(std::move(ok.error()));
            }
            XrCompositionLayerColorScaleBiasKHR out{XR_TYPE_COMPOSITION_LAYER_COLOR_SCALE_BIAS_KHR};
            out.colorScale = XrColor4f{bias->scale.r, bias->scale.g, bias->scale.b, bias->scale.a};
            out.colorBias = XrColor4f{bias->bias.r, bias->bias.g, bias->bias.b, bias->bias.a};
            storage.scale_biases.push_back(out);
            return static_cast<const void *>(&storage.scale_biases.back());
        }

        [[nodiscard]] Expected<void> check_flags(const LayerFlags &flags, const Features &features) {
            if (flags.inverted_alpha) {
                return need(features.layer_inverted_alpha, "XR_EXT_composition_layer_inverted_alpha", "inverted alpha");
            }
            return {};
        }

        [[nodiscard]] Expected<XrCompositionLayerDepthInfoKHR> depth_info(const DepthInfo &depth) {
            auto image = sub_image(depth.image, "a depth image");
            if (!image) {
                return std::unexpected(std::move(image.error()));
            }
            XrCompositionLayerDepthInfoKHR out{XR_TYPE_COMPOSITION_LAYER_DEPTH_INFO_KHR};
            out.subImage = *image;
            out.minDepth = depth.min_depth;
            out.maxDepth = depth.max_depth;
            out.nearZ = depth.near_z;
            out.farZ = depth.far_z;
            return out;
        }

        /// Encodes one projection layer (and the per-view depth / frame-synthesis chains) into `storage`.
        [[nodiscard]] Expected<void> encode_projection(const ProjectionLayer *projection, Storage &storage, const Features &features) {
        if (projection->space == nullptr || projection->views.empty() || projection->views.size() > max_views) {
            return fail(ErrorKind::Contract, "a projection layer needs a space and one to four views");
        }
        if (auto ok = check_flags(projection->flags, features); !ok) return std::unexpected(std::move(ok.error()));
        storage.projection_views.emplace_back();
        auto &views = storage.projection_views.back();
        for (usize i = 0; i < projection->views.size(); ++i) {
            const LayerView &view = projection->views[i];
            auto image = sub_image(view.image, "a projection view");
            if (!image) return std::unexpected(std::move(image.error()));
            views[i] = XrCompositionLayerProjectionView{XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW};
            views[i].pose = to_xr(view.eye.pose);
            views[i].fov = XrFovf{view.eye.fov.left, view.eye.fov.right, view.eye.fov.up, view.eye.fov.down};
            views[i].subImage = *image;
            // Chain order on a view: depth, then frame synthesis.
            const void **tail = &views[i].next;
            if (view.depth) {
                if (auto ok = need(features.layer_depth, "XR_KHR_composition_layer_depth", "a depth layer"); !ok) return std::unexpected(std::move(ok.error()));
                auto info = depth_info(*view.depth);
                if (!info) return std::unexpected(std::move(info.error()));
                storage.depths.push_back(*info);
                *tail = &storage.depths.back();
                tail = &storage.depths.back().next;
            }
            if (view.frame_synthesis) {
                if (auto ok = need(features.frame_synthesis, "XR_EXT_frame_synthesis", "frame synthesis"); !ok) return std::unexpected(std::move(ok.error()));
                const FrameSynthesisInfo &fs = *view.frame_synthesis;
                auto motion = sub_image(fs.motion_vectors, "frame synthesis motion vectors");
                auto depth = sub_image(fs.depth.image, "frame synthesis depth");
                if (!motion) return std::unexpected(std::move(motion.error()));
                if (!depth) return std::unexpected(std::move(depth.error()));
                XrFrameSynthesisInfoEXT out{XR_TYPE_FRAME_SYNTHESIS_INFO_EXT};
                out.layerFlags = fs.relaxed_frame_interval ? XR_FRAME_SYNTHESIS_INFO_REQUEST_RELAXED_FRAME_INTERVAL_BIT_EXT : 0;
                out.motionVectorSubImage = *motion;
                out.motionVectorScale = XrVector4f{fs.motion_vector_scale.x, fs.motion_vector_scale.y, fs.motion_vector_scale.z, fs.motion_vector_scale.w};
                out.motionVectorOffset = XrVector4f{fs.motion_vector_offset.x, fs.motion_vector_offset.y, fs.motion_vector_offset.z, fs.motion_vector_offset.w};
                out.appSpaceDeltaPose = to_xr(fs.app_space_delta);
                out.depthSubImage = *depth;
                out.minDepth = fs.depth.min_depth;
                out.maxDepth = fs.depth.max_depth;
                out.nearZ = fs.depth.near_z;
                out.farZ = fs.depth.far_z;
                storage.synthesis.push_back(out);
                *tail = &storage.synthesis.back();
            }
        }
        XrCompositionLayerProjection out{XR_TYPE_COMPOSITION_LAYER_PROJECTION};
        out.layerFlags = to_xr(projection->flags);
        out.space = projection->space->handle();
        out.viewCount = static_cast<u32>(projection->views.size());
        out.views = views.data();
        auto chain = color_chain(storage, projection->color_scale_bias, features);
        if (!chain) return std::unexpected(std::move(chain.error()));
        out.next = *chain;
        storage.projections.push_back(out);
        storage.headers.push_back(reinterpret_cast<const XrCompositionLayerBaseHeader *>(&storage.projections.back()));
            return {};
        }

    } // namespace

    namespace {

        /// The one implementation: an optional first projection layer (passed by pointer so the caller need not copy it into a `Layer`), then `layers`.
        [[nodiscard]] Expected<void> submit_impl(Session &session, i64 display_time, XrEnvironmentBlendMode blend_mode, const ProjectionLayer *first_projection,
                                                 std::span<const Layer> layers) {
        const Features &features = session.features();
        thread_local Storage storage;
        storage.reset(layers.size() + (first_projection != nullptr ? 1 : 0));
        if (first_projection != nullptr) {
            if (auto ok = encode_projection(first_projection, storage, features); !ok) return std::unexpected(std::move(ok.error()));
        }

        for (const Layer &layer : layers) {
            if (const auto *projection = std::get_if<ProjectionLayer>(&layer)) {
                if (auto ok = encode_projection(projection, storage, features); !ok) return std::unexpected(std::move(ok.error()));
            } else if (const auto *quad = std::get_if<QuadLayer>(&layer)) {
                if (quad->space == nullptr) return fail(ErrorKind::Contract, "a quad layer needs a space");
                if (auto ok = check_flags(quad->flags, features); !ok) return std::unexpected(std::move(ok.error()));
                auto image = sub_image(quad->image, "a quad layer");
                auto chain = color_chain(storage, quad->color_scale_bias, features);
                if (!image) return std::unexpected(std::move(image.error()));
                if (!chain) return std::unexpected(std::move(chain.error()));
                XrCompositionLayerQuad out{XR_TYPE_COMPOSITION_LAYER_QUAD};
                out.next = *chain;
                out.layerFlags = to_xr(quad->flags);
                out.space = quad->space->handle();
                out.eyeVisibility = to_xr(quad->eyes);
                out.subImage = *image;
                out.pose = to_xr(quad->pose);
                out.size = XrExtent2Df{quad->size.x, quad->size.y};
                storage.quads.push_back(out);
                storage.headers.push_back(reinterpret_cast<const XrCompositionLayerBaseHeader *>(&storage.quads.back()));
            } else if (const auto *cylinder = std::get_if<CylinderLayer>(&layer)) {
                if (cylinder->space == nullptr) return fail(ErrorKind::Contract, "a cylinder layer needs a space");
                if (auto ok = need(features.layer_cylinder, "XR_KHR_composition_layer_cylinder", "a cylinder layer"); !ok) return std::unexpected(std::move(ok.error()));
                if (auto ok = check_flags(cylinder->flags, features); !ok) return std::unexpected(std::move(ok.error()));
                auto image = sub_image(cylinder->image, "a cylinder layer");
                auto chain = color_chain(storage, cylinder->color_scale_bias, features);
                if (!image) return std::unexpected(std::move(image.error()));
                if (!chain) return std::unexpected(std::move(chain.error()));
                XrCompositionLayerCylinderKHR out{XR_TYPE_COMPOSITION_LAYER_CYLINDER_KHR};
                out.next = *chain;
                out.layerFlags = to_xr(cylinder->flags);
                out.space = cylinder->space->handle();
                out.eyeVisibility = to_xr(cylinder->eyes);
                out.subImage = *image;
                out.pose = to_xr(cylinder->pose);
                out.radius = cylinder->radius;
                out.centralAngle = cylinder->central_angle;
                out.aspectRatio = cylinder->aspect_ratio;
                storage.cylinders.push_back(out);
                storage.headers.push_back(reinterpret_cast<const XrCompositionLayerBaseHeader *>(&storage.cylinders.back()));
            } else if (const auto *equirect = std::get_if<EquirectLayer>(&layer)) {
                if (equirect->space == nullptr) return fail(ErrorKind::Contract, "an equirect layer needs a space");
                if (auto ok = need(features.layer_equirect, "XR_KHR_composition_layer_equirect", "an equirect layer"); !ok) return std::unexpected(std::move(ok.error()));
                if (auto ok = check_flags(equirect->flags, features); !ok) return std::unexpected(std::move(ok.error()));
                auto image = sub_image(equirect->image, "an equirect layer");
                auto chain = color_chain(storage, equirect->color_scale_bias, features);
                if (!image) return std::unexpected(std::move(image.error()));
                if (!chain) return std::unexpected(std::move(chain.error()));
                XrCompositionLayerEquirectKHR out{XR_TYPE_COMPOSITION_LAYER_EQUIRECT_KHR};
                out.next = *chain;
                out.layerFlags = to_xr(equirect->flags);
                out.space = equirect->space->handle();
                out.eyeVisibility = to_xr(equirect->eyes);
                out.subImage = *image;
                out.pose = to_xr(equirect->pose);
                out.radius = equirect->radius;
                out.scale = XrVector2f{equirect->scale.x, equirect->scale.y};
                out.bias = XrVector2f{equirect->bias.x, equirect->bias.y};
                storage.equirects.push_back(out);
                storage.headers.push_back(reinterpret_cast<const XrCompositionLayerBaseHeader *>(&storage.equirects.back()));
            } else if (const auto *equirect2 = std::get_if<Equirect2Layer>(&layer)) {
                if (equirect2->space == nullptr) return fail(ErrorKind::Contract, "an equirect2 layer needs a space");
                if (auto ok = need(features.layer_equirect2, "XR_KHR_composition_layer_equirect2", "an equirect2 layer"); !ok) return std::unexpected(std::move(ok.error()));
                if (auto ok = check_flags(equirect2->flags, features); !ok) return std::unexpected(std::move(ok.error()));
                auto image = sub_image(equirect2->image, "an equirect2 layer");
                auto chain = color_chain(storage, equirect2->color_scale_bias, features);
                if (!image) return std::unexpected(std::move(image.error()));
                if (!chain) return std::unexpected(std::move(chain.error()));
                XrCompositionLayerEquirect2KHR out{XR_TYPE_COMPOSITION_LAYER_EQUIRECT2_KHR};
                out.next = *chain;
                out.layerFlags = to_xr(equirect2->flags);
                out.space = equirect2->space->handle();
                out.eyeVisibility = to_xr(equirect2->eyes);
                out.subImage = *image;
                out.pose = to_xr(equirect2->pose);
                out.radius = equirect2->radius;
                out.centralHorizontalAngle = equirect2->central_horizontal_angle;
                out.upperVerticalAngle = equirect2->upper_vertical_angle;
                out.lowerVerticalAngle = equirect2->lower_vertical_angle;
                storage.equirect2s.push_back(out);
                storage.headers.push_back(reinterpret_cast<const XrCompositionLayerBaseHeader *>(&storage.equirect2s.back()));
            } else if (const auto *cube = std::get_if<CubeLayer>(&layer)) {
                if (cube->space == nullptr || cube->swapchain == nullptr || !cube->swapchain->valid()) return fail(ErrorKind::Contract, "a cube layer needs a space and a swapchain");
                if (auto ok = need(features.layer_cube, "XR_KHR_composition_layer_cube", "a cube layer"); !ok) return std::unexpected(std::move(ok.error()));
                if (auto ok = check_flags(cube->flags, features); !ok) return std::unexpected(std::move(ok.error()));
                auto chain = color_chain(storage, cube->color_scale_bias, features);
                if (!chain) return std::unexpected(std::move(chain.error()));
                XrCompositionLayerCubeKHR out{XR_TYPE_COMPOSITION_LAYER_CUBE_KHR};
                out.next = *chain;
                out.layerFlags = to_xr(cube->flags);
                out.space = cube->space->handle();
                out.eyeVisibility = to_xr(cube->eyes);
                out.swapchain = cube->swapchain->handle();
                out.imageArrayIndex = cube->array_index;
                out.orientation = XrQuaternionf{cube->orientation.x, cube->orientation.y, cube->orientation.z, cube->orientation.w};
                storage.cubes.push_back(out);
                storage.headers.push_back(reinterpret_cast<const XrCompositionLayerBaseHeader *>(&storage.cubes.back()));
            }
        }

        XrFrameEndInfo end_info{XR_TYPE_FRAME_END_INFO};
        end_info.displayTime = display_time;
        end_info.environmentBlendMode = blend_mode;
        end_info.layerCount = static_cast<u32>(storage.headers.size());
        end_info.layers = storage.headers.empty() ? nullptr : storage.headers.data();
        return session.end_frame_raw(end_info);
        }

    } // namespace

    Expected<void> submit_frame(Session &session, i64 display_time, XrEnvironmentBlendMode blend_mode, std::span<const Layer> layers) {
        return submit_impl(session, display_time, blend_mode, nullptr, layers);
    }

    Expected<void> submit_projection_frame(Session &session, i64 display_time, XrEnvironmentBlendMode blend_mode, const ProjectionLayer &projection,
                                           std::span<const Layer> extra_layers) {
        return submit_impl(session, display_time, blend_mode, &projection, extra_layers);
    }


} // namespace SFT::XR
