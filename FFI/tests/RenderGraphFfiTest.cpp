/// Exercises the node render graph, frame graph and world UI C ABI against a headless `Engine`: no window or graphics device. The standalone graph is
/// built, configured, connected, described, saved, loaded and released (everything that does not need a device); executing it reports that it has none.
/// World UI panels are real ECS components, so they are checked end to end; the picking functions are checked with no panels present.

#include <cstdio>
#include <cstring>
#include <string>

#include <Async/Scheduler.hpp>
#include <Engine/Engine.hpp>

#include <FFI/AbiSupport.hpp>

namespace {

    int failures = 0;

    void check(bool condition, const char *description) {
        if (!condition) {
            (void)std::fprintf(stderr, "RenderGraphFfiTest: %s\n", description);
            ++failures;
        }
    }

    std::string text_of(SturdyResult (*fn)(SturdyRenderGraph, char *, size_t, size_t *), SturdyRenderGraph graph) {
        size_t length = 0;
        if (fn(graph, nullptr, 0, &length) != STURDY_OK || length == 0) return {};
        std::string text(length, '\0');
        if (fn(graph, text.data(), text.size(), &length) != STURDY_OK) return {};
        text.resize(length > 0 ? length - 1 : 0);
        return text;
    }

    bool contains(const std::string &text, const char *needle) { return text.find(needle) != std::string::npos; }

    /// A node type written "in another language": a texture in, a configurable number of texture outputs, and a top level structure out.
    struct EffectProbe {
        int describe_calls = 0;
        int released = 0;
        int last_outputs = -1;
        std::string last_label;
        SturdyBool saw_has = STURDY_FALSE;
    };

    void STURDY_ABI_CALL describe_effect(SturdyNodeDecl decl, SturdyNodeConfig config, void *user) {
        auto *probe = static_cast<EffectProbe *>(user);
        ++probe->describe_calls;
        (void)sturdy_node_decl_set_kind(decl, STURDY_NODE_KIND_GRAPHICS);
        (void)sturdy_node_decl_set_side_effect(decl, STURDY_FALSE);
        (void)sturdy_node_decl_add_sequence_pins(decl);
        int64_t outputs = 1;
        (void)sturdy_node_config_int(config, "outputs", 1, &outputs);
        probe->last_outputs = static_cast<int>(outputs);
        char label[32] = {};
        size_t length = 0;
        (void)sturdy_node_config_string(config, "label", label, sizeof(label), &length);
        probe->last_label = label;
        (void)sturdy_node_config_has(config, "outputs", &probe->saw_has);

        SturdyNodePinDesc input{};
        input.struct_size = sizeof(input);
        input.name = "color";
        input.direction = STURDY_NODE_PIN_INPUT;
        input.access = STURDY_NODE_ACCESS_SAMPLED_READ;
        input.optional = STURDY_TRUE;
        (void)sturdy_node_decl_add_pin(decl, &input);
        for (int64_t i = 0; i < outputs; ++i) {
            const std::string name = "out" + std::to_string(i);
            SturdyNodePinDesc out{};
            out.struct_size = sizeof(out);
            out.name = name.c_str();
            out.direction = STURDY_NODE_PIN_OUTPUT;
            out.access = STURDY_NODE_ACCESS_COLOR_ATTACHMENT_WRITE;
            out.resource_kind = STURDY_NODE_RESOURCE_TEXTURE;
            out.format = STURDY_FORMAT_RGBA8_UNORM;
            out.width = 64;
            out.height = 64;
            out.texture_usage = STURDY_TEXTURE_USAGE_SAMPLED | STURDY_TEXTURE_USAGE_COLOR_ATTACHMENT;
            (void)sturdy_node_decl_add_pin(decl, &out);
        }
        SturdyNodePinDesc structure{};
        structure.struct_size = sizeof(structure);
        structure.name = "scene";
        structure.direction = STURDY_NODE_PIN_OUTPUT;
        structure.access = STURDY_NODE_ACCESS_ACCELERATION_STRUCTURE_READ;
        structure.resource_kind = STURDY_NODE_RESOURCE_ACCELERATION_STRUCTURE;
        structure.top_level = STURDY_TRUE;
        structure.buffer_size = 4096;
        (void)sturdy_node_decl_add_pin(decl, &structure);
    }

    /// Declares nothing about ordering: the frame graph adds the sequence pins for it.
    void STURDY_ABI_CALL describe_plain(SturdyNodeDecl decl, SturdyNodeConfig, void *) {
        (void)sturdy_node_decl_set_kind(decl, STURDY_NODE_KIND_CPU);
        (void)sturdy_node_decl_set_side_effect(decl, STURDY_TRUE);
    }

    SturdyResult STURDY_ABI_CALL execute_effect(SturdyNodeContext, void *) { return STURDY_OK; }

    void STURDY_ABI_CALL release_effect(void *user) { ++static_cast<EffectProbe *>(user)->released; }

} // namespace

int main() {
    using SFT::Ffi::HandleKind;
    using SFT::Ffi::ScopedHandle;

    SFT::Engine::Engine engine_object;
    const ScopedHandle engine_handle{HandleKind::Engine, &engine_object};
    const SturdyEngine engine{engine_handle.token()};

    // ---- a standalone graph on an engine with no device ----
    SturdyRenderGraphOptions options{};
    check(sturdy_render_graph_options_init(&options) == STURDY_OK && options.struct_size == sizeof(SturdyRenderGraphOptions) && options.max_in_flight == 2, "options start at the defaults");
    check(sturdy_render_graph_options_init(nullptr) == STURDY_ERROR_INVALID_ARGUMENT, "null options are refused");
    SturdyRenderGraphOptions small{};
    small.struct_size = 4;
    SturdyRenderGraph graph{};
    check(sturdy_render_graph_create(engine, &small, &graph) == STURDY_ERROR_UNSUPPORTED_STRUCT_SIZE, "a too small options struct is refused");
    check(sturdy_render_graph_create(engine, nullptr, nullptr) == STURDY_ERROR_INVALID_ARGUMENT, "a null output is refused");
    check(sturdy_render_graph_create(SturdyEngine{0}, nullptr, &graph) != STURDY_OK, "a null engine handle is refused");
    check(sturdy_render_graph_create(engine, nullptr, &graph) == STURDY_OK && graph.token != 0, "a graph is created on an engine with no device");

    const std::string types = text_of(sturdy_render_graph_node_types_json, graph);
    check(contains(types, "\"rt.blas_build\"") && contains(types, "\"rt.tlas_build\"") && contains(types, "\"rt.ray_query\"") && contains(types, "\"rt.trace_rays\""), "the ray tracing node types are registered");

    SturdyRenderGraphNode blas{}, tlas{}, query{}, found{};
    check(sturdy_render_graph_add_node(graph, "rt.blas_build", "tri.blas", &blas) == STURDY_OK, "a node can be added");
    check(sturdy_render_graph_add_node(graph, "rt.tlas_build", "tri.tlas", &tlas) == STURDY_OK, "a second node can be added");
    check(sturdy_render_graph_add_node(graph, "rt.ray_query", "tri.query", &query) == STURDY_OK, "a third node can be added");
    check(sturdy_render_graph_add_node(graph, "rt.tlas_build", "tri.tlas", &found) == STURDY_ERROR_INVALID_ARGUMENT, "a duplicate name is refused");
    check(sturdy_render_graph_add_node(graph, "no.such.type", "x", &found) == STURDY_ERROR_NOT_AVAILABLE, "an unknown node type is reported");
    check(sturdy_render_graph_add_node(graph, "", "x", &found) == STURDY_ERROR_INVALID_ARGUMENT, "an empty type is refused");
    check(sturdy_render_graph_add_node(graph, "rt.blas_build", nullptr, &found) == STURDY_ERROR_INVALID_ARGUMENT, "a null name is refused");
    check(sturdy_render_graph_find_node(graph, "tri.tlas", &found) == STURDY_OK && found.index == tlas.index && found.generation == tlas.generation, "a node is found by name");
    check(sturdy_render_graph_find_node(graph, "missing", &found) == STURDY_ERROR_NOT_AVAILABLE, "a missing name is reported");

    SturdyRenderGraphEdge edge{}, edge2{};
    check(sturdy_render_graph_connect(graph, blas, "blas", tlas, "blas", 0, &edge) == STURDY_OK, "a structure output connects to a structure input");
    check(sturdy_render_graph_connect(graph, tlas, "tlas", query, "tlas", 0, &edge2) == STURDY_OK, "the top level structure connects to the query");
    check(sturdy_render_graph_connect(graph, blas, "nonexistent", tlas, "blas", 0, nullptr) == STURDY_ERROR_NOT_AVAILABLE, "an unknown pin is reported");
    check(sturdy_render_graph_connect(graph, tlas, "tlas", blas, "vertices", 0, nullptr) != STURDY_OK, "a mismatched connection is refused");
    check(sturdy_render_graph_connect(graph, blas, nullptr, tlas, "blas", 0, nullptr) == STURDY_ERROR_INVALID_ARGUMENT, "a null pin name is refused");

    check(sturdy_render_graph_set_property_int(graph, blas, "triangle_count", 1) == STURDY_OK, "an integer property is set");
    check(sturdy_render_graph_set_property_bool(graph, blas, "indexed", STURDY_FALSE) == STURDY_OK, "a boolean property is set");
    check(sturdy_render_graph_set_property_double(graph, blas, "scale", 0.5) == STURDY_OK, "a floating point property is set");
    check(sturdy_render_graph_set_property_string(graph, query, "module_name", "probe \"quoted\"") == STURDY_OK, "a string property is set");
    const double transforms[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
    check(sturdy_render_graph_set_property_doubles(graph, tlas, "transforms", transforms, 12) == STURDY_OK, "a number list property is set");
    check(sturdy_render_graph_set_property_doubles(graph, tlas, "transforms", nullptr, 3) == STURDY_ERROR_INVALID_ARGUMENT, "a null list with a count is refused");
    check(sturdy_render_graph_set_property_string(graph, query, "module_name", nullptr) == STURDY_ERROR_INVALID_ARGUMENT, "a null string is refused");
    check(sturdy_render_graph_set_property_int(graph, SturdyRenderGraphNode{999, 1}, "k", 1) == STURDY_ERROR_NOT_AVAILABLE, "a property on a missing node is reported");
    check(sturdy_render_graph_set_root(graph, query, STURDY_TRUE) == STURDY_OK && sturdy_render_graph_set_one_shot(graph, query, STURDY_FALSE) == STURDY_OK, "root and one-shot flags are set");

    const std::string described = text_of(sturdy_render_graph_describe_json, graph);
    check(contains(described, "\"name\":\"tri.blas\"") && contains(described, "\"type\":\"rt.tlas_build\""), "the description lists the nodes");
    check(contains(described, "\"triangle_count\":1") && contains(described, "\"indexed\":false") && contains(described, "\"scale\":0.5"), "the description carries the properties");
    check(contains(described, "probe \\\"quoted\\\""), "string values are escaped");
    check(contains(described, "\"from\":\"tri.blas\"") && contains(described, "\"to\":\"tri.query\"") && contains(described, "\"root\":true"), "the description lists the connections and flags");

    // Save, change, load: the saved graph comes back.
    const std::string saved = text_of(sturdy_render_graph_save_json, graph);
    check(!saved.empty() && contains(saved, "tri.blas"), "the graph saves");
    check(sturdy_render_graph_disconnect(graph, edge2) == STURDY_OK, "an edge is disconnected");
    check(sturdy_render_graph_remove_node(graph, blas) == STURDY_OK, "a node is removed");
    check(sturdy_render_graph_remove_node(graph, blas) != STURDY_OK, "removing it again is refused (stale id)");
    check(!contains(text_of(sturdy_render_graph_describe_json, graph), "tri.blas"), "the removed node is gone from the description");
    check(sturdy_render_graph_load_json(graph, saved.c_str()) == STURDY_OK, "a saved graph loads");
    const std::string reloaded = text_of(sturdy_render_graph_describe_json, graph);
    check(contains(reloaded, "tri.blas") && contains(reloaded, "\"triangle_count\":1") && contains(reloaded, "\"from\":\"tri.tlas\""), "the loaded graph matches what was saved");
    check(sturdy_render_graph_load_json(graph, "{ not a graph") != STURDY_OK, "garbage does not load");
    check(sturdy_render_graph_load_json(graph, "") == STURDY_ERROR_INVALID_ARGUMENT, "empty text is refused");
    check(contains(text_of(sturdy_render_graph_describe_json, graph), "tri.blas"), "a failed load leaves the graph as it was");

    // ---- a node type written in the "foreign" language (here: C callbacks) ----
    EffectProbe probe;
    SturdyNodeTypeDesc type{};
    type.struct_size = sizeof(type);
    type.name = "mygame.effect";
    type.describe = describe_effect;
    type.execute = execute_effect;
    type.user = &probe;
    type.release = release_effect;
    SturdyNodeTypeDesc refused = type;
    refused.name = "";
    check(sturdy_render_graph_register_node_type(graph, &refused) == STURDY_ERROR_INVALID_ARGUMENT && probe.released == 0, "a refused registration does not release the caller's data");
    check(sturdy_render_graph_register_node_type(graph, &type) == STURDY_OK, "a node type written in another language is registered");
    check(contains(text_of(sturdy_render_graph_node_types_json, graph), "\"mygame.effect\""), "the new type is listed with the built-in ones");
    SturdyNodeTypeDesc bad_type = type;
    bad_type.name = "";
    check(sturdy_render_graph_register_node_type(graph, &bad_type) == STURDY_ERROR_INVALID_ARGUMENT, "a type without a name is refused");
    bad_type = type;
    bad_type.describe = nullptr;
    bad_type.execute = nullptr;
    check(sturdy_render_graph_register_node_type(graph, &bad_type) == STURDY_ERROR_INVALID_ARGUMENT, "a type with no callbacks is refused");
    bad_type = type;
    bad_type.struct_size = 4;
    check(sturdy_render_graph_register_node_type(graph, &bad_type) == STURDY_ERROR_UNSUPPORTED_STRUCT_SIZE, "a too small type struct is refused");

    SturdyRenderGraphNode effect{};
    const int calls_before = probe.describe_calls;
    check(sturdy_render_graph_add_node(graph, "mygame.effect", "fx", &effect) == STURDY_OK, "a node of the foreign type is added");
    check(probe.describe_calls > calls_before && probe.last_outputs == 1 && probe.saw_has == STURDY_FALSE, "the describe callback ran and saw the default configuration");
    SturdyRenderGraphEdge fx_edge{};
    check(sturdy_render_graph_connect(graph, effect, "scene", query, "tlas", 0, &fx_edge) == STURDY_ERROR_INVALID_ARGUMENT, "an input takes one connection: the query's top level structure is already fed by the tlas node");
    check(sturdy_render_graph_connect(graph, effect, "out0", effect, "color", 0, nullptr) != STURDY_OK, "a node cannot feed itself");
    SturdyRenderGraphNode second_effect{};
    check(sturdy_render_graph_add_node(graph, "mygame.effect", "fx2", &second_effect) == STURDY_OK, "a second node of the type is added");
    check(sturdy_render_graph_connect(graph, effect, "out0", second_effect, "color", 0, &fx_edge) == STURDY_OK, "the foreign node's output connects to another foreign node's input");
    check(sturdy_render_graph_connect(graph, effect, "out1", second_effect, "color", 0, nullptr) != STURDY_OK, "a pin that is not declared yet does not exist");
    check(sturdy_render_graph_set_property_int(graph, effect, "outputs", 3) == STURDY_OK, "a property of a foreign node is set");
    check(probe.last_outputs == 3 && probe.saw_has == STURDY_TRUE, "the describe callback ran again and read the new property");
    check(sturdy_render_graph_connect(graph, effect, "out2", second_effect, "color", 0, nullptr) != STURDY_OK, "the second node's input is taken; the new output pin exists though");
    check(sturdy_render_graph_set_property_string(graph, effect, "label", "hello") == STURDY_OK && probe.last_label == "hello", "a string property reaches the callback");
    check(contains(text_of(sturdy_render_graph_describe_json, graph), "\"type\":\"mygame.effect\"") && contains(text_of(sturdy_render_graph_describe_json, graph), "\"outputs\":3"),
          "the description lists the foreign nodes and their properties");
    // A top level structure from a foreign node feeds a built-in ray query node.
    SturdyRenderGraphNode second_query{};
    check(sturdy_render_graph_add_node(graph, "rt.ray_query", "fx.query", &second_query) == STURDY_OK, "a built-in query node is added");
    check(sturdy_render_graph_connect(graph, effect, "scene", second_query, "tlas", 0, nullptr) == STURDY_OK, "an acceleration structure pin declared in another language connects to a built-in node");
    // Pin declarations are validated.
    const std::string saved_foreign = text_of(sturdy_render_graph_save_json, graph);
    check(contains(saved_foreign, "mygame.effect"), "a graph with foreign nodes saves");
    check(sturdy_node_decl_set_kind(SturdyNodeDecl{0}, STURDY_NODE_KIND_COMPUTE) != STURDY_OK, "a declaration handle is only valid inside a describe callback");
    check(sturdy_node_config_has(SturdyNodeConfig{0}, "k", &probe.saw_has) != STURDY_OK, "a configuration handle is only valid inside a callback");
    check(sturdy_node_pin_connected(SturdyNodeContext{0}, "p", &probe.saw_has) != STURDY_OK, "an execute context is only valid inside an execute callback");
    SturdyNodeTexture none{};
    check(sturdy_node_pin_texture(SturdyNodeContext{0}, "p", &none) != STURDY_OK, "a pin cannot be resolved outside an execute callback");
    check(sturdy_node_record_texture(SturdyNodeRecord{0}, SturdyNodeTexture{0}, nullptr, nullptr) != STURDY_OK, "a record handle is only valid inside a record callback");

    // Without a device nothing can run, and each function that needs one says so.
    SturdyRenderGraphResult result{};
    check(sturdy_render_graph_execute(graph, 100, &result) == STURDY_ERROR_NOT_AVAILABLE, "executing with no device is reported");
    check(sturdy_render_graph_import_buffer(graph, "v", SturdyBuffer{1}, 36) == STURDY_ERROR_NOT_AVAILABLE, "importing a buffer with no device is reported");
    SturdyTexture texture{};
    uint32_t width = 0, height = 0;
    check(sturdy_render_graph_exported_texture(graph, "tri.query.result", &texture, &width, &height) == STURDY_ERROR_NOT_AVAILABLE, "an export with no device is reported");
    SturdyBool ready = STURDY_FALSE;
    check(sturdy_render_graph_wait_pipelines(graph, 10, &ready) == STURDY_ERROR_NOT_AVAILABLE, "waiting for pipelines with no device is reported");
    check(sturdy_render_graph_import_buffer(graph, "", SturdyBuffer{1}, 36) == STURDY_ERROR_INVALID_ARGUMENT, "an empty buffer name is refused");
    check(text_of(sturdy_render_graph_last_message, graph).empty() && contains(text_of(sturdy_render_graph_diagnostics_json, graph), "[]"), "there is no message or diagnostic before an execution");

    check(probe.released == 0, "the type's data is kept while the graph lives");
    check(sturdy_render_graph_release(graph) == STURDY_OK, "the graph is released");
    check(probe.released == 1, "the type's data is released exactly once when the graph goes");
    check(sturdy_render_graph_release(graph) != STURDY_OK, "releasing it twice is refused");
    check(sturdy_render_graph_describe_json(graph, nullptr, 0, nullptr) != STURDY_OK, "a released handle is refused");

    // ---- the engine's frame graph (CPU only) ----
    SturdyBool installed = STURDY_TRUE;
    check(sturdy_frame_graph_installed(engine, &installed) == STURDY_OK && installed == STURDY_FALSE, "the frame graph starts out not installed");
    check(sturdy_frame_graph_installed(engine, nullptr) == STURDY_ERROR_INVALID_ARGUMENT, "a null output is refused");
    check(sturdy_frame_graph_remove_feature(engine, nullptr) == STURDY_ERROR_INVALID_ARGUMENT, "a null feature name is refused");
    check(sturdy_frame_graph_remove_feature(engine, "no_such_feature") == STURDY_ERROR_NOT_AVAILABLE, "an unknown feature is reported");
    check(sturdy_frame_graph_set_property_bool(engine, "no_such_node", "enabled", STURDY_TRUE) == STURDY_ERROR_NOT_AVAILABLE, "a property on an unknown frame node is reported");
    check(sturdy_frame_graph_set_property_bool(engine, "", "enabled", STURDY_TRUE) == STURDY_ERROR_INVALID_ARGUMENT, "an empty node name is refused");
    size_t length = 0;
    check(sturdy_frame_graph_describe_json(engine, nullptr, 0, &length) == STURDY_OK && length > 0, "the frame graph describes itself");

    // Foreign node types in the frame graph: registered, inserted, connected, edited, replaced (CPU only, no frame is rendered).
    EffectProbe frame_probe;
    SturdyNodeTypeDesc frame_type{};
    frame_type.struct_size = sizeof(frame_type);
    frame_type.name = "mygame.frame_effect";
    frame_type.describe = describe_effect;
    frame_type.execute = execute_effect;
    frame_type.user = &frame_probe;
    check(sturdy_frame_graph_register_node_type(engine, &frame_type) == STURDY_OK, "a node type is registered with the frame graph");
    size_t types_length = 0;
    check(sturdy_frame_graph_node_types_json(engine, nullptr, 0, &types_length) == STURDY_OK && types_length > 2, "the frame graph lists its node types");
    check(sturdy_frame_graph_register_node_type(engine, nullptr) == STURDY_ERROR_INVALID_ARGUMENT, "a null type is refused");
    check(sturdy_frame_graph_install(engine) == STURDY_OK, "the frame graph installs on a headless engine");
    check(sturdy_frame_graph_installed(engine, &installed) == STURDY_OK && installed == STURDY_TRUE, "it reports installed");
    length = 0;
    check(sturdy_frame_graph_describe_json(engine, nullptr, 0, &length) == STURDY_OK, "the installed frame graph describes itself");
    std::string frame_graph_text(length, '\0');
    check(sturdy_frame_graph_describe_json(engine, frame_graph_text.data(), frame_graph_text.size(), &length) == STURDY_OK, "the description is read");
    const bool has_features = contains(frame_graph_text, "\"type\":\"engine.");
    std::printf("RenderGraphFfiTest: the installed frame graph %s engine feature nodes on a headless engine\n", has_features ? "has" : "has no");
    check(sturdy_frame_graph_insert_after(engine, "no_such_anchor", STURDY_FRAME_GRAPH_STAGE_POST, "mygame.frame_effect", "x") == STURDY_ERROR_NOT_AVAILABLE, "an unknown anchor is reported");
    check(sturdy_frame_graph_insert_after(engine, "", STURDY_FRAME_GRAPH_STAGE_POST, "mygame.frame_effect", "x") == STURDY_ERROR_INVALID_ARGUMENT, "an empty anchor is refused");
    check(sturdy_frame_graph_insert_after(engine, "a", STURDY_FRAME_GRAPH_STAGE_FORCE_U32, "mygame.frame_effect", "x") == STURDY_ERROR_INVALID_ARGUMENT, "an unknown stage is refused");
    check(sturdy_frame_graph_replace_feature(engine, "no_such_feature", &frame_type) == STURDY_ERROR_NOT_AVAILABLE, "replacing an unknown feature is reported");
    check(sturdy_frame_graph_replace_feature(engine, nullptr, &frame_type) == STURDY_ERROR_INVALID_ARGUMENT, "a null feature name is refused");
    check(sturdy_frame_graph_remove_node(engine, "no_such_node") == STURDY_ERROR_NOT_AVAILABLE, "removing an unknown node is reported");
    check(sturdy_frame_graph_connect(engine, "no_a", "p", "no_b", "q") == STURDY_ERROR_NOT_AVAILABLE, "connecting unknown nodes is reported");
    check(sturdy_frame_graph_disconnect_input(engine, "no_a", "p") == STURDY_ERROR_NOT_AVAILABLE, "disconnecting an unknown node is reported");
    if (has_features) {
        // Replace tone mapping with a foreign implementation, add a node after it, wire and edit it, then take both away.
        const int before = frame_probe.describe_calls;
        check(sturdy_frame_graph_replace_feature(engine, "tone_mapping", &frame_type) == STURDY_OK, "a built-in frame feature is replaced by a node type written in another language");
        check(frame_probe.describe_calls > before, "the replacement's describe callback ran");
        check(sturdy_frame_graph_insert_after(engine, "tone_mapping", STURDY_FRAME_GRAPH_STAGE_POST, "mygame.frame_effect", "after_tone_mapping") == STURDY_OK, "a node is inserted after it");
        check(sturdy_frame_graph_set_property_int(engine, "after_tone_mapping", "outputs", 2) == STURDY_OK && frame_probe.last_outputs == 2, "its properties are edited through the frame graph");
        check(sturdy_frame_graph_remove_node(engine, "after_tone_mapping") == STURDY_OK, "the inserted node is removed");
        // A type that does not declare its ordering pins still lands in the frame: the engine adds them.
        SturdyNodeTypeDesc plain_type{};
        plain_type.struct_size = sizeof(plain_type);
        plain_type.name = "mygame.plain";
        plain_type.describe = describe_plain;
        check(sturdy_frame_graph_register_node_type(engine, &plain_type) == STURDY_OK, "a type with no pins of its own is registered with the frame graph");
        check(sturdy_frame_graph_insert_after(engine, "bloom", STURDY_FRAME_GRAPH_STAGE_POST, "mygame.plain", "plain_after_bloom") == STURDY_OK,
              "a node whose type declared no ordering pins is inserted (the engine added them)");
        check(sturdy_frame_graph_remove_node(engine, "plain_after_bloom") == STURDY_OK, "and removed again");
        check(sturdy_frame_graph_remove_feature(engine, "tone_mapping") == STURDY_OK, "the replaced feature's node is removed");
    }
    check(sturdy_frame_graph_rebuild(engine) == STURDY_OK && sturdy_frame_graph_uninstall(engine) == STURDY_OK, "the frame graph is rebuilt and uninstalled");
    check(sturdy_frame_graph_installed(engine, &installed) == STURDY_OK && installed == STURDY_FALSE, "it reports not installed again");

    // ---- world UI panels are ECS components ----
    SturdyEntity entity{};
    check(sturdy_render_spawn(engine, &entity) == STURDY_OK, "an entity can be spawned");
    SturdyWorldUiPanel panel{};
    check(sturdy_world_ui_panel_init(&panel) == STURDY_OK && panel.struct_size == sizeof(SturdyWorldUiPanel) && panel.width > 0.0f && panel.visible && panel.interactive,
          "a panel starts at the engine's defaults");
    check(sturdy_world_ui_panel_init(nullptr) == STURDY_ERROR_INVALID_ARGUMENT, "a null panel is refused");
    SturdyWorldUiPanel read_back{};
    check(sturdy_world_ui_get_panel(engine, entity, &read_back) == STURDY_ERROR_COMPONENT_MISSING, "an entity starts without a panel");
    panel.width = 2.0f;
    panel.height = 1.0f;
    panel.curvature = 1.5f;
    panel.brightness = 3.0f;
    panel.double_sided = STURDY_TRUE;
    check(sturdy_world_ui_set_panel(engine, entity, &panel) == STURDY_OK, "a panel is attached");
    check(sturdy_world_ui_get_panel(engine, entity, &read_back) == STURDY_OK && read_back.width == 2.0f && read_back.height == 1.0f && read_back.curvature == 1.5f &&
              read_back.brightness == 3.0f && read_back.double_sided && read_back.visible,
          "the panel reads back what was set");
    panel.visible = STURDY_FALSE;
    check(sturdy_world_ui_set_panel(engine, entity, &panel) == STURDY_OK && sturdy_world_ui_get_panel(engine, entity, &read_back) == STURDY_OK && !read_back.visible,
          "setting a panel again replaces it");
    SturdyWorldUiPanel bad = panel;
    bad.width = 0.0f;
    check(sturdy_world_ui_set_panel(engine, entity, &bad) == STURDY_ERROR_INVALID_ARGUMENT, "a zero-sized panel is refused");
    bad = panel;
    bad.opacity = NAN;
    check(sturdy_world_ui_set_panel(engine, entity, &bad) == STURDY_ERROR_INVALID_ARGUMENT, "a NaN value is refused");
    bad = panel;
    bad.struct_size = 4;
    check(sturdy_world_ui_set_panel(engine, entity, &bad) == STURDY_ERROR_UNSUPPORTED_STRUCT_SIZE, "a too small panel struct is refused");
    check(sturdy_world_ui_set_panel(engine, SturdyEntity{12345, 7}, &panel) == STURDY_ERROR_ENTITY_NOT_ALIVE, "a dead entity is reported");

    // Picking with no panels in the scene finds nothing.
    const float origin[3] = {0.0f, 0.0f, 5.0f}, direction[3] = {0.0f, 0.0f, -1.0f};
    SturdyWorldUiHit hit{};
    SturdyBool hit_found = STURDY_TRUE;
    check(sturdy_world_ui_pick(engine, origin, direction, &hit, &hit_found) == STURDY_OK && hit_found == STURDY_FALSE, "a ray finds no panel when none is synced");
    check(sturdy_world_ui_point(engine, origin, direction, STURDY_FALSE, &hit, &hit_found) == STURDY_OK && hit_found == STURDY_FALSE, "pointing at nothing finds nothing");
    const float nan_origin[3] = {NAN, 0.0f, 0.0f};
    check(sturdy_world_ui_pick(engine, nan_origin, direction, &hit, &hit_found) == STURDY_ERROR_INVALID_ARGUMENT, "a NaN ray is refused");
    check(sturdy_world_ui_pick(engine, nullptr, direction, &hit, &hit_found) == STURDY_ERROR_INVALID_ARGUMENT, "a null ray origin is refused");
    const float identity[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    check(sturdy_world_ui_point_from_screen(engine, identity, origin, 10.0f, 10.0f, 100.0f, 100.0f, STURDY_FALSE, STURDY_FALSE, &hit, &hit_found) == STURDY_OK && hit_found == STURDY_FALSE,
          "a screen pointer finds no panel when none is synced");
    check(sturdy_world_ui_point_from_screen(engine, identity, origin, 10.0f, 10.0f, 0.0f, 100.0f, STURDY_FALSE, STURDY_FALSE, &hit, &hit_found) == STURDY_ERROR_INVALID_ARGUMENT,
          "a zero-sized frame is refused");
    uint32_t count = 99;
    check(sturdy_world_ui_panel_count(engine, &count) == STURDY_OK && count == 0, "no panels are in the scene before an update syncs them");

    check(sturdy_world_ui_remove_panel(engine, entity) == STURDY_OK, "the panel is removed");
    check(sturdy_world_ui_remove_panel(engine, entity) == STURDY_ERROR_COMPONENT_MISSING, "removing it again is reported");

    // ---- RHI heaps and queued views need a device: arguments are validated, the rest is reported ----
    SturdyMemoryHeap heap{};
    SturdyTextureDesc desc{};
    check(sturdy_rhi_texture_desc_init(&desc) == STURDY_OK, "a texture description starts at the defaults");
    check(sturdy_rhi_create_memory_heap(engine, nullptr, 1, "h", &heap) == STURDY_ERROR_INVALID_ARGUMENT, "a heap with no members is refused");
    check(sturdy_rhi_create_memory_heap(engine, &desc, 0, "h", &heap) == STURDY_ERROR_INVALID_ARGUMENT, "a heap with a zero member count is refused");
    check(sturdy_rhi_create_memory_heap(engine, &desc, 1, "h", nullptr) == STURDY_ERROR_INVALID_ARGUMENT, "a heap with no output is refused");
    check(sturdy_rhi_create_memory_heap(engine, &desc, 1, "h", &heap) == STURDY_ERROR_NOT_AVAILABLE, "a heap on an engine with no device is reported");
    SturdyTexture placed{};
    check(sturdy_rhi_create_placed_texture(engine, heap, nullptr, &placed) == STURDY_ERROR_INVALID_ARGUMENT, "a placed texture with no description is refused");
    check(sturdy_rhi_create_placed_texture(engine, heap, &desc, &placed) == STURDY_ERROR_NOT_AVAILABLE, "a placed texture with no device is reported");
    check(sturdy_rhi_destroy_memory_heap(engine, SturdyMemoryHeap{0}) == STURDY_ERROR_NOT_AVAILABLE, "destroying a heap with no device is reported");
    check(sturdy_rhi_command_encoder_set_ray_tracing_bind_group(SturdyCommandEncoder{0}, 0, SturdyBindGroup{1}, 0, nullptr) != STURDY_OK, "binding on a null encoder is refused");
    check(sturdy_rhi_command_encoder_set_ray_tracing_bind_group(SturdyCommandEncoder{0}, 0, SturdyBindGroup{1}, 2, nullptr) == STURDY_ERROR_INVALID_ARGUMENT,
          "offsets without a pointer are refused");
    check(sturdy_rhi_command_encoder_set_ray_tracing_push_constants(SturdyCommandEncoder{0}, STURDY_SHADER_STAGE_RAY_GENERATION, 0, nullptr, 4) == STURDY_ERROR_INVALID_ARGUMENT,
          "push constants without data are refused");
    check(sturdy_render_target_queue_view(engine, SturdyRenderTarget{1}, nullptr, nullptr) == STURDY_ERROR_INVALID_ARGUMENT, "queueing a view without a callback is refused");

    if (failures == 0) std::puts("RenderGraphFfiTest: ok");
    return failures == 0 ? 0 : 1;
}
