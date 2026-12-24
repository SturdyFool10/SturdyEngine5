#include <Renderer/Graph/Serialize.hpp>

#include <charconv>
#include <cmath>
#include <cstdio>
#include <format>
#include <set>
#include <sstream>

namespace SFT::Renderer::Graph {

    namespace {

        // ---- a small JSON document model ---------------------------------------------------------------------------------------------

        struct Json {
            enum class Type : u8 { Null, Bool, Int, Float, String, Array, Object };
            Type type = Type::Null;
            bool b = false;
            i64 i = 0;
            f64 f = 0.0;
            std::string s;
            std::vector<Json> array;
            // A named member; declared after Json (std::pair<std::string, Json> would need Json complete inside its own definition).
            struct Member;
            std::vector<Member> object;

            [[nodiscard]] const Json *find(std::string_view key) const;
            [[nodiscard]] f64 number() const { return type == Type::Int ? static_cast<f64>(i) : f; }
        };
        struct Json::Member {
            std::string first;
            Json second;
        };
        inline const Json *Json::find(std::string_view key) const {
            for (const auto &[k, v] : object) {
                if (k == key) return &v;
            }
            return nullptr;
        }

        class Parser {
          public:
            explicit Parser(std::string_view text) : text_(text) {}
            [[nodiscard]] std::expected<Json, std::string> parse() {
                Json value;
                if (!parse_value(value, 0)) return std::unexpected(error_);
                skip();
                if (pos_ != text_.size()) return std::unexpected(fail("unexpected trailing text"));
                return value;
            }

          private:
            std::string fail(std::string message) {
                error_ = "JSON error at offset " + std::to_string(pos_) + ": " + std::move(message);
                return error_;
            }
            void skip() {
                while (pos_ < text_.size() && (text_[pos_] == ' ' || text_[pos_] == '\n' || text_[pos_] == '\t' || text_[pos_] == '\r')) ++pos_;
            }
            bool literal(std::string_view word) {
                if (text_.substr(pos_, word.size()) == word) {
                    pos_ += word.size();
                    return true;
                }
                return false;
            }
            bool parse_string(std::string &out) {
                if (pos_ >= text_.size() || text_[pos_] != '"') return fail("expected a string"), false;
                ++pos_;
                while (pos_ < text_.size() && text_[pos_] != '"') {
                    char c = text_[pos_++];
                    if (c == '\\') {
                        if (pos_ >= text_.size()) return fail("bad escape"), false;
                        const char e = text_[pos_++];
                        switch (e) {
                            case '"': c = '"'; break;
                            case '\\': c = '\\'; break;
                            case '/': c = '/'; break;
                            case 'n': c = '\n'; break;
                            case 't': c = '\t'; break;
                            case 'r': c = '\r'; break;
                            case 'b': c = '\b'; break;
                            case 'f': c = '\f'; break;
                            case 'u': {
                                if (pos_ + 4 > text_.size()) return fail("bad \\u escape"), false;
                                unsigned code = 0;
                                for (int k = 0; k < 4; ++k) {
                                    const char h = text_[pos_++];
                                    code = code * 16 + static_cast<unsigned>(h >= '0' && h <= '9' ? h - '0' : (h | 32) - 'a' + 10);
                                }
                                // UTF-8 encode (BMP only; surrogate pairs are not produced by our writer).
                                if (code < 0x80) out += static_cast<char>(code);
                                else if (code < 0x800) { out += static_cast<char>(0xC0 | (code >> 6)); out += static_cast<char>(0x80 | (code & 63)); }
                                else { out += static_cast<char>(0xE0 | (code >> 12)); out += static_cast<char>(0x80 | ((code >> 6) & 63)); out += static_cast<char>(0x80 | (code & 63)); }
                                continue;
                            }
                            default: return fail("bad escape"), false;
                        }
                    }
                    out += c;
                }
                if (pos_ >= text_.size()) return fail("unterminated string"), false;
                ++pos_;
                return true;
            }
            bool parse_value(Json &out, int depth) {
                if (depth > 64) return fail("nested too deeply"), false;
                skip();
                if (pos_ >= text_.size()) return fail("unexpected end"), false;
                const char c = text_[pos_];
                if (c == '{') {
                    ++pos_;
                    out.type = Json::Type::Object;
                    skip();
                    if (pos_ < text_.size() && text_[pos_] == '}') { ++pos_; return true; }
                    for (;;) {
                        skip();
                        std::string key;
                        if (!parse_string(key)) return false;
                        skip();
                        if (pos_ >= text_.size() || text_[pos_++] != ':') return fail("expected ':'"), false;
                        Json value;
                        if (!parse_value(value, depth + 1)) return false;
                        out.object.push_back(Json::Member{std::move(key), std::move(value)});
                        skip();
                        if (pos_ < text_.size() && text_[pos_] == ',') { ++pos_; continue; }
                        if (pos_ < text_.size() && text_[pos_] == '}') { ++pos_; return true; }
                        return fail("expected ',' or '}'"), false;
                    }
                }
                if (c == '[') {
                    ++pos_;
                    out.type = Json::Type::Array;
                    skip();
                    if (pos_ < text_.size() && text_[pos_] == ']') { ++pos_; return true; }
                    for (;;) {
                        Json value;
                        if (!parse_value(value, depth + 1)) return false;
                        out.array.push_back(std::move(value));
                        skip();
                        if (pos_ < text_.size() && text_[pos_] == ',') { ++pos_; continue; }
                        if (pos_ < text_.size() && text_[pos_] == ']') { ++pos_; return true; }
                        return fail("expected ',' or ']'"), false;
                    }
                }
                if (c == '"') {
                    out.type = Json::Type::String;
                    return parse_string(out.s);
                }
                if (literal("true")) { out.type = Json::Type::Bool; out.b = true; return true; }
                if (literal("false")) { out.type = Json::Type::Bool; out.b = false; return true; }
                if (literal("null")) { out.type = Json::Type::Null; return true; }
                // number
                const usize start = pos_;
                bool is_float = false;
                if (pos_ < text_.size() && (text_[pos_] == '-' || text_[pos_] == '+')) ++pos_;
                while (pos_ < text_.size()) {
                    const char d = text_[pos_];
                    if (d >= '0' && d <= '9') { ++pos_; continue; }
                    if (d == '.' || d == 'e' || d == 'E' || d == '-' || d == '+') { is_float = true; ++pos_; continue; }
                    break;
                }
                if (pos_ == start) return fail("unexpected character"), false;
                const std::string token(text_.substr(start, pos_ - start));
                if (is_float) {
                    out.type = Json::Type::Float;
                    out.f = std::strtod(token.c_str(), nullptr);
                } else {
                    out.type = Json::Type::Int;
                    const auto result = std::from_chars(token.data(), token.data() + token.size(), out.i);
                    if (result.ec != std::errc{}) return fail("bad integer"), false;
                }
                return true;
            }

            std::string_view text_;
            usize pos_ = 0;
            std::string error_;
        };

        // ---- writer ------------------------------------------------------------------------------------------------------------------

        class Writer {
          public:
            explicit Writer(bool pretty) : pretty_(pretty) {}
            std::string take() { return std::move(out_); }
            void raw(std::string_view s) { out_ += s; }
            void newline() {
                if (!pretty_) return;
                out_ += '\n';
                out_.append(static_cast<usize>(indent_) * 2, ' ');
            }
            void open(char c) { out_ += c; ++indent_; first_ = true; }
            void close(char c) { --indent_; if (!first_) newline(); out_ += c; first_ = false; }
            void item() {
                if (!first_) out_ += ',';
                newline();
                first_ = false;
            }
            template <std::same_as<UString> T>
            void string(const T &s) { string(s.cpp_string_view()); }
            void string(std::string_view s) {
                out_ += '"';
                for (const char c : s) {
                    switch (c) {
                        case '"': out_ += "\\\""; break;
                        case '\\': out_ += "\\\\"; break;
                        case '\n': out_ += "\\n"; break;
                        case '\t': out_ += "\\t"; break;
                        case '\r': out_ += "\\r"; break;
                        default:
                            if (static_cast<unsigned char>(c) < 0x20) {
                                char buf[8];
                                std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                                out_ += buf;
                            } else {
                                out_ += c;
                            }
                    }
                }
                out_ += '"';
            }
            template <std::same_as<UString> T>
            void key(const T &k) { key(k.cpp_string_view()); }
            void key(std::string_view k) {
                item();
                string(k);
                out_ += pretty_ ? ": " : ":";
                first_ = true; // the value follows without a comma
            }
            void number(f64 v) {
                char buf[48];
                std::snprintf(buf, sizeof(buf), "%.17g", v);
                std::string s = buf;
                if (s.find_first_of(".eEn") == std::string::npos) s += ".0"; // keep it a float on re-read
                out_ += s;
            }
            void value_done() { first_ = false; }

          private:
            bool pretty_;
            std::string out_;
            int indent_ = 0;
            bool first_ = true;
        };

        void write_property(Writer &w, const PropertyValue &value) {
            std::visit(
                [&](const auto &v) {
                    using T = std::decay_t<decltype(v)>;
                    if constexpr (std::is_same_v<T, bool>) w.raw(v ? "true" : "false");
                    else if constexpr (std::is_same_v<T, i64>) w.raw(std::to_string(v));
                    else if constexpr (std::is_same_v<T, f64>) w.number(v);
                    else if constexpr (std::is_same_v<T, UString>) w.string(v);
                    else {
                        w.raw("[");
                        for (usize i = 0; i < v.size(); ++i) {
                            if (i != 0) w.raw(",");
                            w.number(v[i]);
                        }
                        w.raw("]");
                    }
                },
                value);
            w.value_done();
        }

        void write_definition(Writer &w, const GraphDefinition &definition);

        void write_exposures(Writer &w, const std::vector<SubgraphExposure> &exposures) {
            w.open('[');
            for (const SubgraphExposure &e : exposures) {
                w.item();
                w.open('{');
                w.key("pin"); w.string(e.outer_pin); w.value_done();
                w.key("direction"); w.string(e.direction == PinDirection::Input ? "input" : "output"); w.value_done();
                w.key("node"); w.string(e.inner_node); w.value_done();
                w.key("inner"); w.string(e.inner_pin); w.value_done();
                w.close('}');
            }
            w.close(']');
        }

        void write_definition(Writer &w, const GraphDefinition &definition) {
            const GraphView view = definition.view();
            w.open('{');
            w.key("format"); w.string("sturdy.render-graph"); w.value_done();
            w.key("version"); w.raw(std::to_string(graph_format_version)); w.value_done();
            w.key("nodes");
            w.open('[');
            for (const NodeInfo &n : view.nodes) {
                w.item();
                w.open('{');
                w.key("name"); w.string(n.name); w.value_done();
                if (n.subgraph) {
                    w.key("subgraph");
                    write_definition(w, *n.subgraph);
                    w.key("exposures");
                    write_exposures(w, n.exposures);
                } else {
                    w.key("type"); w.string(n.type); w.value_done();
                    w.key("config");
                    w.open('{');
                    for (const auto &[k, v] : n.config->values()) {
                        w.key(k);
                        write_property(w, v);
                    }
                    w.close('}');
                }
                if (n.root) { w.key("root"); w.raw("true"); w.value_done(); }
                if (n.one_shot) { w.key("one_shot"); w.raw("true"); w.value_done(); }
                if (!n.metadata.empty()) {
                    w.key("metadata");
                    w.open('{');
                    for (const auto &[k, v] : n.metadata) {
                        w.key(k);
                        w.string(v);
                        w.value_done();
                    }
                    w.close('}');
                }
                w.close('}');
            }
            w.close(']');
            w.key("edges");
            w.open('[');
            std::map<u32, std::string> names;
            for (const NodeInfo &n : view.nodes) names[n.id.index] = n.name;
            for (const EdgeInfo &e : view.edges) {
                w.item();
                w.open('{');
                w.key("from"); w.string(names[e.from.index]); w.value_done();
                w.key("from_pin"); w.string(e.from_pin); w.value_done();
                w.key("to"); w.string(names[e.to.index]); w.value_done();
                w.key("to_pin"); w.string(e.to_pin); w.value_done();
                if (e.temporal_frames != 0) { w.key("temporal"); w.raw(std::to_string(e.temporal_frames)); w.value_done(); }
                w.close('}');
            }
            w.close(']');
            w.close('}');
        }

        // ---- reader ------------------------------------------------------------------------------------------------------------------

        [[nodiscard]] GraphError bad(std::string message) { return GraphError{GraphError::Code::InvalidArgument, std::move(message)}; }

        [[nodiscard]] std::expected<std::vector<SubgraphExposure>, GraphError> read_exposures(const Json *json) {
            std::vector<SubgraphExposure> out;
            if (json == nullptr) return out;
            if (json->type != Json::Type::Array) return std::unexpected(bad("exposures must be an array"));
            for (const Json &e : json->array) {
                const Json *pin = e.find("pin"), *dir = e.find("direction"), *node = e.find("node"), *inner = e.find("inner");
                if (pin == nullptr || dir == nullptr || node == nullptr || inner == nullptr) return std::unexpected(bad("an exposure needs pin, direction, node and inner"));
                out.push_back(SubgraphExposure{pin->s, dir->s == "input" ? PinDirection::Input : PinDirection::Output, node->s, inner->s});
            }
            return out;
        }

        [[nodiscard]] std::expected<std::shared_ptr<GraphDefinition>, GraphError> read_definition(const Json &root, const std::shared_ptr<NodeRegistry> &registry) {
            if (root.type != Json::Type::Object) return std::unexpected(bad("a graph is a JSON object"));
            const Json *format = root.find("format");
            if (format == nullptr || format->s != "sturdy.render-graph") return std::unexpected(bad("not a sturdy.render-graph document"));
            const Json *version = root.find("version");
            if (version == nullptr || version->type != Json::Type::Int || version->i < 1) return std::unexpected(bad("missing format version"));
            if (version->i > graph_format_version) {
                return std::unexpected(bad("the graph was saved by a newer version (" + std::to_string(version->i) + " > " + std::to_string(graph_format_version) + ")"));
            }
            auto graph = std::make_shared<GraphDefinition>(registry);
            const Json *nodes = root.find("nodes");
            if (nodes != nullptr) {
                for (const Json &n : nodes->array) {
                    const Json *name = n.find("name");
                    if (name == nullptr || name->type != Json::Type::String) return std::unexpected(bad("a node needs a name"));
                    std::expected<NodeId, GraphError> id = std::unexpected(bad("unreachable"));
                    if (const Json *sub = n.find("subgraph"); sub != nullptr) {
                        auto inner = read_definition(*sub, registry);
                        if (!inner) return std::unexpected(inner.error());
                        auto exposures = read_exposures(n.find("exposures"));
                        if (!exposures) return std::unexpected(exposures.error());
                        id = graph->add_subgraph(name->s, *inner, std::move(*exposures));
                    } else {
                        const Json *type = n.find("type");
                        if (type == nullptr) return std::unexpected(bad("node '" + name->s + "' has no type"));
                        PropertyBag config;
                        if (const Json *cfg = n.find("config"); cfg != nullptr) {
                            for (const auto &[k, v] : cfg->object) {
                                switch (v.type) {
                                    case Json::Type::Bool: config.set(k, v.b); break;
                                    case Json::Type::Int: config.set(k, v.i); break;
                                    case Json::Type::Float: config.set(k, v.f); break;
                                    case Json::Type::String: config.set(k, v.s); break;
                                    case Json::Type::Array: {
                                        std::vector<f64> values;
                                        for (const Json &x : v.array) values.push_back(x.number());
                                        config.set(k, std::move(values));
                                        break;
                                    }
                                    default: break;
                                }
                            }
                        }
                        id = graph->add_node(type->s, name->s, std::move(config));
                    }
                    if (!id) return std::unexpected(id.error());
                    if (const Json *r = n.find("root"); r != nullptr && r->b) graph->set_root(*id);
                    if (const Json *o = n.find("one_shot"); o != nullptr && o->b) graph->set_one_shot(*id);
                    if (const Json *m = n.find("metadata"); m != nullptr) {
                        for (const auto &[k, v] : m->object) graph->set_metadata(*id, k, v.s);
                    }
                }
            }
            if (const Json *edges = root.find("edges"); edges != nullptr) {
                for (const Json &e : edges->array) {
                    const Json *from = e.find("from"), *from_pin = e.find("from_pin"), *to = e.find("to"), *to_pin = e.find("to_pin");
                    if (from == nullptr || from_pin == nullptr || to == nullptr || to_pin == nullptr) return std::unexpected(bad("an edge needs from, from_pin, to and to_pin"));
                    const auto a = graph->find_node(from->s);
                    const auto b = graph->find_node(to->s);
                    if (!a || !b) return std::unexpected(GraphError{GraphError::Code::UnknownNode, "an edge names a node that is not in the graph: " + from->s + " -> " + to->s});
                    ConnectOptions options;
                    if (const Json *t = e.find("temporal"); t != nullptr) options.temporal_frames = static_cast<u32>(t->i);
                    auto made = graph->connect(*a, from_pin->s, *b, to_pin->s, options);
                    if (!made) return std::unexpected(made.error());
                }
            }
            return graph;
        }

    } // namespace

    UString to_json(const GraphDefinition &definition, bool pretty) {
        Writer w(pretty);
        write_definition(w, definition);
        return w.take();
    }

    std::expected<std::shared_ptr<GraphDefinition>, GraphError> from_json(const ustr &text, std::shared_ptr<NodeRegistry> registry) {
        auto parsed = Parser(text.cpp_string_view()).parse();
        if (!parsed) return std::unexpected(bad(parsed.error()));
        return read_definition(*parsed, registry);
    }

    GraphDiff compare(const GraphDefinition &before, const GraphDefinition &after) {
        GraphDiff diff;
        const GraphView a = before.view(), b = after.view();
        std::map<UString, const NodeInfo *> an, bn;
        for (const NodeInfo &n : a.nodes) an[n.name] = &n;
        for (const NodeInfo &n : b.nodes) bn[n.name] = &n;
        for (const auto &[name, node] : bn) {
            const auto it = an.find(name);
            if (it == an.end()) {
                diff.added_nodes.push_back(name);
                continue;
            }
            const NodeInfo &x = *it->second;
            const bool same = x.type == node->type && *x.config == *node->config && x.root == node->root && x.one_shot == node->one_shot && x.metadata == node->metadata &&
                              x.subgraph.get() == node->subgraph.get() && x.exposures.size() == node->exposures.size();
            if (!same) diff.changed_nodes.push_back(name);
        }
        for (const auto &[name, node] : an) {
            if (!bn.contains(name)) diff.removed_nodes.push_back(name);
        }
        const auto edge_set = [](const GraphView &v) {
            std::map<u32, UString> names;
            for (const NodeInfo &n : v.nodes) names[n.id.index] = n.name;
            std::set<UString> out;
            for (const EdgeInfo &e : v.edges) {
                out.insert(std::format("{}.{}->{}.{}{}", names[e.from.index], e.from_pin, names[e.to.index], e.to_pin, e.temporal_frames != 0 ? "@" + std::to_string(e.temporal_frames) : std::string{}));
            }
            return out;
        };
        const auto ea = edge_set(a), eb = edge_set(b);
        for (const UString &e : eb) {
            if (!ea.contains(e)) diff.added_edges.push_back(e);
        }
        for (const UString &e : ea) {
            if (!eb.contains(e)) diff.removed_edges.push_back(e);
        }
        return diff;
    }

    // ---- subgraph library ------------------------------------------------------------------------------------------------------------

    void SubgraphLibrary::add(UString name, std::shared_ptr<const GraphDefinition> graph, std::vector<SubgraphExposure> exposures) {
        templates_[std::move(name)] = Template{std::move(graph), std::move(exposures)};
    }

    std::vector<UString> SubgraphLibrary::names() const {
        std::vector<UString> out;
        for (const auto &[name, t] : templates_) out.push_back(name);
        return out;
    }

    std::expected<NodeId, GraphError> SubgraphLibrary::instantiate(GraphDefinition &target, const ustr &template_name, UString instance_name) const {
        const auto it = templates_.find(UString{template_name});
        if (it == templates_.end()) return std::unexpected(GraphError{GraphError::Code::UnknownNode, std::format("no subgraph template named '{}'", template_name)});
        return target.add_subgraph(std::move(instance_name), it->second.graph, it->second.exposures);
    }

    UString SubgraphLibrary::to_json() const {
        Writer w(true);
        w.open('{');
        w.key("format"); w.string("sturdy.render-graph-library"); w.value_done();
        w.key("version"); w.raw(std::to_string(graph_format_version)); w.value_done();
        w.key("templates");
        w.open('{');
        for (const auto &[name, t] : templates_) {
            w.key(name);
            w.open('{');
            w.key("graph");
            write_definition(w, *t.graph);
            w.key("exposures");
            write_exposures(w, t.exposures);
            w.close('}');
        }
        w.close('}');
        w.close('}');
        return w.take();
    }

    std::expected<SubgraphLibrary, GraphError> SubgraphLibrary::from_json(const ustr &text, const std::shared_ptr<NodeRegistry> &registry) {
        auto parsed = Parser(text.cpp_string_view()).parse();
        if (!parsed) return std::unexpected(bad(parsed.error()));
        const Json *format = parsed->find("format");
        if (format == nullptr || format->s != "sturdy.render-graph-library") return std::unexpected(bad("not a sturdy.render-graph-library document"));
        SubgraphLibrary library;
        if (const Json *templates = parsed->find("templates"); templates != nullptr) {
            for (const auto &[name, t] : templates->object) {
                const Json *graph = t.find("graph");
                if (graph == nullptr) return std::unexpected(bad("template '" + name + "' has no graph"));
                auto definition = read_definition(*graph, registry);
                if (!definition) return std::unexpected(definition.error());
                auto exposures = read_exposures(t.find("exposures"));
                if (!exposures) return std::unexpected(exposures.error());
                library.add(name, *definition, std::move(*exposures));
            }
        }
        return library;
    }

} // namespace SFT::Renderer::Graph
