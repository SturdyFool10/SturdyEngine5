// The GPU instance-culling shader (Shaders/gpu_instance_cull.slang), run for real against a CPU judgment: out of thousands of random spheres
// it must keep the ones well inside the frustum, drop the ones well outside, write each kept instance once, count them right in the
// indirect command, and write only inside the batch's own slots. A batch size that is not a multiple of the 64-thread group and a nonzero
// command offset and first slot check the edges. (A wave-aggregated variant was tried against this test and measured no faster, so it
// was removed; see the comment in the shader.) SKIPs (exit 0) without a Vulkan device.

#include <Core/Core.hpp>
#include <Core/Renderer.hpp>
#include <Core/Slang/Shader.hpp>
#include <Renderer/FrameUpload.hpp>
#include <Renderer/ReflectionBinding.hpp>
#include <Renderer/RendererModule.hpp>
#include <Renderer/ShaderTarget.hpp>
#include <RHI/RHI.hpp>
#include <WindowManager/Providers/SDL3/SDL3.hpp>
#include <WindowManager/WindowManager.hpp>

#include <glm/ext/matrix_clip_space.hpp>
#include <glm/ext/matrix_transform.hpp>
#include <glm/glm.hpp>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <memory>
#include <random>
#include <set>
#include <string>
#include <vector>

namespace {
    using namespace SFT;
    namespace slang = SFT::Core::Slang;
    namespace rhi = SFT::RHI;
    int g_failures = 0;
    void check(bool condition, const std::string &message) {
        if (!condition) {
            std::cerr << "FAILED: " << message << '\n';
            ++g_failures;
        }
    }

    struct SceneObject {
        glm::mat4 model;
        glm::mat4 previous_model;
        glm::vec4 id_sort_visibility_flags;
    };
    static_assert(sizeof(SceneObject) == 144);

    struct Push {
        glm::mat4 view_projection;
        glm::vec4 bounds_center_radius;
        glm::vec4 camera_hiz_valid;
        u32 first_object_index;
        u32 instance_count;
        u32 indirect_command_byte_offset;
        u32 compacted_indices_first_slot;
        u32 hiz_extent[2];
        u32 hiz_mip_count;
        u32 pad;
    };
    static_assert(sizeof(Push) == 128);

    struct Program {
        rhi::ShaderModuleHandle module{};
    };

    constexpr u32 kInstances = 5000;
    constexpr u32 kFirstObject = 3; // the batch starts partway into the scene buffer
    constexpr u32 kCommandOffset = 32;
    constexpr u32 kFirstSlot = 17;

    struct Result {
        u32 count = 0;
        std::vector<u32> indices; // the slots the batch wrote, in slot order
        bool wrote_outside = false;
    };

    std::vector<u8> read_buffer(RHI::RhiDevice &device, RHI::BufferHandle source, u64 size) {
        auto readback = device.create_buffer(RHI::BufferDesc{.size = size, .usage = RHI::BufferUsage::TransferDst,
                                                              .memory = RHI::MemoryLocation::HostReadback, .label = "cull readback"});
        auto encoder = device.create_command_encoder(RHI::CommandEncoderDesc{.label = "cull readback"});
        if (!readback || !encoder) return {};
        (*encoder)->copy_buffer_to_buffer(source, *readback, RHI::BufferCopy{.src_offset = 0, .dst_offset = 0, .size = size});
        auto command_buffer = (*encoder)->finish();
        auto fence = device.create_fence(RHI::FenceDesc{.label = "cull fence"});
        if (!command_buffer || !fence) return {};
        const RHI::CommandBufferHandle buffers[1] = {*command_buffer};
        if (!device.submit(RHI::SubmitDesc{.command_buffers = std::span<const RHI::CommandBufferHandle>{buffers, 1}, .fence = *fence,
                                           .flags = RHI::SubmitFlags::OneShot, .label = "cull readback"})) {
            return {};
        }
        auto waited = device.wait_fences(std::span<const RHI::FenceHandle>{&*fence, 1}, true);
        std::vector<u8> bytes;
        if (waited && *waited) {
            if (auto mapped = device.map_buffer(*readback)) {
                bytes.assign(reinterpret_cast<const u8 *>(mapped->data()), reinterpret_cast<const u8 *>(mapped->data()) + size);
                device.unmap_buffer(*readback);
            }
        }
        device.destroy_fence(*fence);
        device.destroy_command_buffer(*command_buffer);
        device.destroy_buffer(*readback);
        return bytes;
    }
} // namespace

int main() {
    WindowManager::WindowManager window_manager;
    WindowManager::WindowConfig window_config{};
    window_config.title = "GpuInstanceCullGpuTest";
    window_config.extent = {64, 64};
    window_config.visible = false;
    window_config.graphics_api = WindowManager::WindowGraphicsApi::Vulkan;
    auto window_id = window_manager.spawn_window<WindowManager::SDL3::SDL3Window>(window_config);
    if (!window_id) {
        std::cout << "SKIP: could not create a window\n";
        return 0;
    }
    Renderer::Renderer renderer;
    std::string skip_reason;
    auto initialized = window_manager.with_window(*window_id, [&](WindowManager::Window &window) {
        Core::RendererCreateInfo info{};
        info.backend = RHI::BackendType::Vulkan;
        info.app_name = "GpuInstanceCullGpuTest";
        info.window = &window;
        auto surface = renderer.initialize(info);
        if (!surface) {
            skip_reason = surface.error().message;
            return false;
        }
        return true;
    });
    if (!initialized || !*initialized) {
        std::cout << "SKIP: no Vulkan device available (" << skip_reason << ")\n";
        return 0;
    }
    RHI::RhiDevice &device = *renderer.rhi_device();

    const auto shaders_dir = std::filesystem::path(__FILE__).parent_path().parent_path().parent_path() / "Shaders";
    const auto target = Renderer::shader_target_for_device(device);
    if (!target) {
        std::cout << "SKIP: no shader target\n";
        return 0;
    }

    // A scene of random spheres around a camera looking down -z, so a good share is in front of it and inside the frustum.
    std::mt19937 rng(1234);
    std::uniform_real_distribution<float> position(-60.0f, 60.0f);
    std::vector<SceneObject> objects(kFirstObject + kInstances);
    for (SceneObject &object : objects) {
        object.model = glm::translate(glm::mat4(1.0f), glm::vec3{position(rng), position(rng), position(rng)});
        object.previous_model = object.model;
        object.id_sort_visibility_flags = glm::vec4{0.0f};
    }
    const glm::mat4 view = glm::lookAt(glm::vec3{0.0f, 0.0f, 80.0f}, glm::vec3{0.0f}, glm::vec3{0.0f, 1.0f, 0.0f});
    const glm::mat4 projection = glm::perspective(glm::radians(60.0f), 1.0f, 0.1f, 200.0f);
    const glm::mat4 view_projection = projection * view;
    const float radius = 1.5f;

    Push push{};
    push.view_projection = view_projection;
    push.bounds_center_radius = glm::vec4{0.0f, 0.0f, 0.0f, radius};
    push.camera_hiz_valid = glm::vec4{0.0f, 0.0f, 80.0f, 0.0f}; // w = 0: no occlusion test, frustum only
    push.first_object_index = kFirstObject;
    push.instance_count = kInstances;
    push.indirect_command_byte_offset = kCommandOffset;
    push.compacted_indices_first_slot = kFirstSlot;
    push.hiz_extent[0] = 1;
    push.hiz_extent[1] = 1;
    push.hiz_mip_count = 1;

    const auto make_buffer = [&](u64 size, const char *label) {
        auto buffer = device.create_buffer(RHI::BufferDesc{
            .size = size, .usage = RHI::BufferUsage::Storage | RHI::BufferUsage::TransferSrc | RHI::BufferUsage::TransferDst,
            .memory = RHI::MemoryLocation::DeviceLocal, .label = label});
        return buffer ? *buffer : RHI::BufferHandle{};
    };
    const RHI::BufferHandle scene_buffer = make_buffer(objects.size() * sizeof(SceneObject), "cull scene");
    check(device.write_buffer(scene_buffer, 0, std::as_bytes(std::span{objects})).has_value(), "upload the scene");

    // A 1x1 stand-in for the Hi-Z pyramid (never read: hiZValid is 0).
    auto hiz_texture = device.create_texture(RHI::TextureDesc{
        .extent = {1, 1, 1}, .format = RHI::Format::R32Float, .usage = RHI::TextureUsage::Sampled | RHI::TextureUsage::TransferDst,
        .label = "cull hiz stand-in"});
    check(hiz_texture.has_value(), "create the stand-in texture");
    auto hiz_view = device.create_texture_view(RHI::TextureViewDesc{
        .texture = *hiz_texture, .view_type = RHI::TextureViewType::View2D, .format = RHI::Format::R32Float, .base_mip_level = 0,
        .mip_level_count = 1, .base_array_layer = 0, .array_layer_count = 1, .label = "cull hiz view"});
    check(hiz_view.has_value(), "create the stand-in view");
    if (!hiz_texture || !hiz_view) return 1;

    const auto run = [&](const std::vector<slang::ShaderMacro> &macros, Result &out, std::string &error, u32 instances = kInstances,
                         RHI::BufferHandle scene = {}, usize scene_objects = 0, int timed_repeats = 0, double *timed_ms = nullptr) -> bool {
        if (!scene.is_valid()) {
            scene = scene_buffer;
            scene_objects = objects.size();
        }
        Push local_push = push;
        local_push.instance_count = instances;
        const u32 index_slots = instances + kFirstSlot + 64;
        slang::ShaderCompileOptions options{};
        options.targets = {target->slang_target};
        options.entry_points = {slang::ShaderEntryPointRequest{.name = "cullMain", .stage = slang::ShaderStage::Compute}};
        options.search_paths = {shaders_dir.string()};
        options.macros = macros;
        slang::ShaderCompiler compiler;
        auto shader = compiler.compile(slang::ShaderSource::from_file((shaders_dir / "gpu_instance_cull.slang").string(), "gpu_instance_cull"), options);
        if (!shader) {
            error = "compile: " + shader.error().message + "\n" + shader.error().diagnostics;
            return false;
        }
        auto code = shader->entry_point_code(std::string_view{"cullMain"}, target->slang_target.format);
        if (!code) {
            error = "bytecode: " + code.error().message;
            return false;
        }
        auto module = device.create_shader_module(RHI::ShaderModuleDesc{
            .language = target->module_language, .code = std::span<const std::byte>{code->bytes.data(), code->bytes.size()}, .label = "cull"});
        if (!module) {
            error = "module: " + module.error().message;
            return false;
        }
        const slang::ShaderReflection &reflection = shader->reflection();
        const auto generated = Renderer::generate_bind_group_layouts(reflection, RHI::ShaderStage::Compute);
        if (generated.empty()) {
            error = "reflection produced no layout";
            return false;
        }
        const auto resources = Renderer::collect_resource_bindings(reflection);
        const auto push_ranges = Renderer::generate_push_constant_ranges(reflection, RHI::ShaderStage::Compute);
        auto bgl = device.create_bind_group_layout(RHI::BindGroupLayoutDesc{
            .entries = std::span<const RHI::BindGroupLayoutEntry>{generated.front().entries}, .label = "cull bgl"});
        if (!bgl) {
            error = "bgl: " + bgl.error().message;
            return false;
        }
        const RHI::BindGroupLayoutHandle layouts[] = {*bgl};
        auto layout = device.create_pipeline_layout(RHI::PipelineLayoutDesc{
            .bind_group_layouts = layouts, .push_constant_ranges = push_ranges, .label = "cull layout"});
        if (!layout) {
            error = "layout: " + layout.error().message;
            return false;
        }
        auto pipeline = device.create_compute_pipeline(RHI::ComputePipelineDesc{
            .layout = *layout,
            .compute = RHI::ShaderEntry{.module = *module, .entry_point = "cullMain", .stage = RHI::ShaderStage::Compute},
            .label = "cull pipeline"});
        if (!pipeline) {
            error = "pipeline: " + pipeline.error().message;
            return false;
        }

        // Fresh output buffers for this run: indices poisoned, the command's instanceCount zero.
        const u64 index_bytes = static_cast<u64>(index_slots) * sizeof(u32);
        const RHI::BufferHandle compacted = make_buffer(index_bytes, "cull compacted");
        const RHI::BufferHandle commands = make_buffer(256, "cull commands");
        std::vector<u32> poison(index_slots, 0xDEADBEEFu);
        check(device.write_buffer(compacted, 0, std::as_bytes(std::span{poison})).has_value(), "poison the indices");
        std::vector<u32> zeros(64, 0u);
        check(device.write_buffer(commands, 0, std::as_bytes(std::span{zeros})).has_value(), "zero the commands");

        std::vector<RHI::BindGroupEntry> entries;
        for (const RHI::BindGroupLayoutEntry &entry : generated.front().entries) {
            RHI::BindGroupEntry bound{.binding = entry.binding};
            std::string name;
            for (const auto &resource : resources) {
                if (resource.binding == entry.binding) name = resource.name;
            }
            if (name == "sceneObjects") {
                bound.buffer = scene;
                bound.size = scene_objects * sizeof(SceneObject);
                bound.structure_stride = sizeof(SceneObject);
            } else if (name == "compactedIndices") {
                bound.buffer = compacted;
                bound.size = index_bytes;
                bound.structure_stride = sizeof(u32);
            } else if (name == "indirectCommands") {
                bound.buffer = commands;
                bound.size = 256;
            } else if (name == "hiZPyramid") {
                bound.texture_view = *hiz_view;
            }
            entries.push_back(bound);
        }
        auto group = device.create_bind_group(RHI::BindGroupDesc{.layout = *bgl, .entries = entries, .lifetime = RHI::BindGroupLifetime::Persistent, .label = "cull group"});
        if (!group) {
            error = "bind group: " + group.error().message;
            return false;
        }

        auto encoder = device.create_command_encoder(RHI::CommandEncoderDesc{.label = "cull"});
        if (!encoder) {
            error = "encoder";
            return false;
        }
        // The stand-in texture needs to be in a readable layout.
        const RHI::TextureBarrier to_read{.texture = *hiz_texture, .src_stage = RHI::PipelineStage::Transfer, .src_access = RHI::AccessFlags::None,
                                          .dst_stage = RHI::PipelineStage::ComputeShader, .dst_access = RHI::AccessFlags::ShaderRead,
                                          .old_layout = RHI::TextureLayout::Undefined, .new_layout = RHI::TextureLayout::ShaderReadOnly};
        (*encoder)->barrier({}, {}, std::span<const RHI::TextureBarrier>{&to_read, 1});
        const int repeats = std::max(timed_repeats, 1);
        for (int repeat = 0; repeat < repeats; ++repeat) {
            if (repeat > 0) {
                // Start the next repetition from a zero count again.
                (*encoder)->fill_buffer(commands, 0, 256, 0u);
                const RHI::BufferBarrier reset{.buffer = commands, .src_stage = RHI::PipelineStage::Transfer, .src_access = RHI::AccessFlags::TransferWrite,
                                               .dst_stage = RHI::PipelineStage::ComputeShader,
                                               .dst_access = RHI::AccessFlags::ShaderRead | RHI::AccessFlags::ShaderWrite, .offset = 0, .size = 256};
                (*encoder)->barrier({}, std::span<const RHI::BufferBarrier>{&reset, 1}, {});
            }
            auto pass = (*encoder)->begin_compute_pass(RHI::ComputePassDesc{.label = "cull"});
            if (!pass) {
                error = "compute pass";
                return false;
            }
            (*pass)->set_pipeline(*pipeline);
            (*pass)->set_bind_group(0, *group);
            (*pass)->set_push_constants(RHI::ShaderStage::Compute, 0, std::as_bytes(std::span{&local_push, 1}));
            (*pass)->dispatch((instances + 63u) / 64u, 1, 1);
            (*pass)->end();
            if (repeat + 1 < repeats) {
                const RHI::BufferBarrier again[] = {
                    {.buffer = commands, .src_stage = RHI::PipelineStage::ComputeShader, .src_access = RHI::AccessFlags::ShaderWrite,
                     .dst_stage = RHI::PipelineStage::Transfer, .dst_access = RHI::AccessFlags::TransferWrite, .offset = 0, .size = 256}};
                (*encoder)->barrier({}, std::span<const RHI::BufferBarrier>{again, 1}, {});
            }
        }
        const RHI::BufferBarrier barriers[] = {
            {.buffer = compacted, .src_stage = RHI::PipelineStage::ComputeShader, .src_access = RHI::AccessFlags::ShaderWrite,
             .dst_stage = RHI::PipelineStage::Transfer, .dst_access = RHI::AccessFlags::TransferRead, .offset = 0, .size = index_bytes},
            {.buffer = commands, .src_stage = RHI::PipelineStage::ComputeShader, .src_access = RHI::AccessFlags::ShaderWrite,
             .dst_stage = RHI::PipelineStage::Transfer, .dst_access = RHI::AccessFlags::TransferRead, .offset = 0, .size = 256}};
        (*encoder)->barrier({}, std::span<const RHI::BufferBarrier>{barriers, 2}, {});
        auto finished = (*encoder)->finish();
        auto fence = device.create_fence(RHI::FenceDesc{.label = "cull run"});
        if (!finished || !fence) {
            error = "finish";
            return false;
        }
        const RHI::CommandBufferHandle submitted[1] = {*finished};
        const auto timer_start = std::chrono::steady_clock::now();
        if (!device.submit(RHI::SubmitDesc{.command_buffers = std::span<const RHI::CommandBufferHandle>{submitted, 1}, .fence = *fence,
                                           .flags = RHI::SubmitFlags::OneShot, .label = "cull run"})) {
            error = "submit";
            return false;
        }
        auto waited = device.wait_fences(std::span<const RHI::FenceHandle>{&*fence, 1}, true);
        if (!waited || !*waited) {
            error = "wait";
            return false;
        }
        if (timed_ms != nullptr) {
            *timed_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - timer_start).count();
        }
        device.destroy_fence(*fence);
        device.destroy_command_buffer(*finished);

        const auto command_bytes = read_buffer(device, commands, 256);
        const auto index_data = read_buffer(device, compacted, index_bytes);
        if (command_bytes.size() != 256 || index_data.size() != index_bytes) {
            error = "readback";
            return false;
        }
        std::memcpy(&out.count, command_bytes.data() + kCommandOffset + 4, sizeof(u32));
        std::vector<u32> indices(index_slots);
        std::memcpy(indices.data(), index_data.data(), index_bytes);
        out.wrote_outside = false;
        for (u32 slot = 0; slot < index_slots; ++slot) {
            const bool inside = slot >= kFirstSlot && slot < kFirstSlot + out.count;
            if (!inside && indices[slot] != 0xDEADBEEFu) out.wrote_outside = true;
        }
        out.indices.assign(indices.begin() + kFirstSlot, indices.begin() + std::min<usize>(kFirstSlot + out.count, index_slots));
        device.destroy_buffer(compacted);
        device.destroy_buffer(commands);
        device.destroy_bind_group(*group);
        device.destroy_compute_pipeline(*pipeline);
        device.destroy_pipeline_layout(*layout);
        device.destroy_bind_group_layout(*bgl);
        device.destroy_shader_module(*module);
        return true;
    };

    // What the camera should see, judged on the CPU from the sphere centers with generous margins either side of the frustum edge, so the
    // shader's exact test is not re-implemented here but its gross behavior is held to account.
    std::set<u32> surely_inside;
    std::set<u32> surely_outside;
    for (u32 i = 0; i < kInstances; ++i) {
        const glm::vec3 center{objects[kFirstObject + i].model[3]};
        const glm::vec4 clip = view_projection * glm::vec4{center, 1.0f};
        if (clip.w > 1.0f) {
            const glm::vec3 ndc = glm::vec3{clip} / clip.w;
            if (std::abs(ndc.x) < 0.8f && std::abs(ndc.y) < 0.8f && ndc.z > 0.0f && ndc.z < 0.95f) surely_inside.insert(kFirstObject + i);
            if (std::abs(ndc.x) > 1.6f || std::abs(ndc.y) > 1.6f) surely_outside.insert(kFirstObject + i);
        } else if (clip.w < -1.0f) {
            surely_outside.insert(kFirstObject + i);
        }
    }

    Result scalar;
    std::string error;
    const bool scalar_ok = run({}, scalar, error);
    check(scalar_ok, "scalar variant runs: " + error);
    if (!scalar_ok) return 1;
    check(scalar.count > 200 && scalar.count < kInstances * 9 / 10, "culling is non-trivial (" + std::to_string(scalar.count) + " of 5000 kept)");
    check(scalar.indices.size() == scalar.count && !scalar.wrote_outside, "the scalar variant stays inside the batch's slots");
    {
        const std::set<u32> kept(scalar.indices.begin(), scalar.indices.end());
        check(kept.size() == scalar.indices.size(), "no instance is written twice");
        bool in_range = std::all_of(kept.begin(), kept.end(), [](u32 i) { return i >= kFirstObject && i < kFirstObject + kInstances; });
        check(in_range, "every kept index is one of the batch's objects");
        check(std::all_of(surely_inside.begin(), surely_inside.end(), [&](u32 i) { return kept.count(i) != 0; }), "instances well inside the frustum are kept");
        check(std::none_of(surely_outside.begin(), surely_outside.end(), [&](u32 i) { return kept.count(i) != 0; }), "instances well outside are culled");
    }

    device.wait_idle();
    device.destroy_buffer(scene_buffer);
    if (g_failures == 0) std::cout << "GpuInstanceCullGpuTest passed\n";
    return g_failures == 0 ? 0 : 1;
}
