#include <Audio/Introspect.hpp>

#include <charconv>
#include <cmath>
#include <concepts>
#include <cstdio>

namespace SFT::Audio {

    const char *role_name(ChannelRole role) noexcept {
        switch (role) {
            case ChannelRole::FrontLeft: return "front_left";
            case ChannelRole::FrontRight: return "front_right";
            case ChannelRole::Center: return "center";
            case ChannelRole::Lfe: return "lfe";
            case ChannelRole::FrontLeftWide: return "front_left_wide";
            case ChannelRole::FrontRightWide: return "front_right_wide";
            case ChannelRole::SideLeft: return "side_left";
            case ChannelRole::SideRight: return "side_right";
            case ChannelRole::RearLeft: return "rear_left";
            case ChannelRole::RearRight: return "rear_right";
            case ChannelRole::TopFrontLeft: return "top_front_left";
            case ChannelRole::TopFrontRight: return "top_front_right";
            case ChannelRole::TopMiddleLeft: return "top_middle_left";
            case ChannelRole::TopMiddleRight: return "top_middle_right";
            case ChannelRole::TopRearLeft: return "top_rear_left";
            case ChannelRole::TopRearRight: return "top_rear_right";
            case ChannelRole::Mono: return "mono";
            case ChannelRole::BackCenter: return "back_center";
            case ChannelRole::TopCenter: return "top_center";
            case ChannelRole::TopFrontCenter: return "top_front_center";
            case ChannelRole::TopRearCenter: return "top_rear_center";
            case ChannelRole::BottomFrontCenter: return "bottom_front_center";
            case ChannelRole::BottomFrontLeft: return "bottom_front_left";
            case ChannelRole::BottomFrontRight: return "bottom_front_right";
            case ChannelRole::Lfe2: return "lfe2";
            case ChannelRole::Count: break;
        }
        return "unknown";
    }

    LayoutInfo describe_layout(const SpeakerLayout &layout) {
        LayoutInfo info;
        info.kind = "speakers";
        info.name = layout.name.empty() ? UString{std::format("{} speakers", layout.channel_count())} : layout.name;
        info.channels = layout.channel_count();
        for (const Speaker &s : layout.speakers) {
            info.speakers.push_back(ChannelDescription{UString{role_name(s.role)}, s.azimuth_degrees, s.elevation_degrees});
        }
        return info;
    }

    LayoutInfo describe_layout(const ChannelLayoutInfo &layout) {
        LayoutInfo info;
        switch (layout.kind) {
            case ChannelKind::Speakers: info = describe_layout(layout.speakers); break;
            case ChannelKind::Ambisonic: info.kind = "ambisonic"; break;
            case ChannelKind::Discrete: info.kind = "discrete"; break;
        }
        info.name = layout.describe();
        info.channels = layout.channels;
        info.ambisonic_order = layout.ambisonic_order;
        return info;
    }

    // ---- JSON ---------------------------------------------------------------------------------------------------------------

    namespace {

        /// Just enough JSON to write these descriptions: objects and arrays built in order, strings escaped, non-finite numbers as null.
        class Json {
          public:
            Json &begin_object() { return open('{'); }
            Json &end_object() { return close('}'); }
            Json &begin_array() { return open('['); }
            Json &end_array() { return close(']'); }

            Json &key(std::string_view name) {
                separate();
                string(name);
                out_ += ':';
                fresh_ = true; // the value that follows is not preceded by a comma
                return *this;
            }

            Json &value(std::string_view text) {
                separate();
                string(text);
                return *this;
            }
            Json &value(const UString &text) { return value(text.cpp_string_view()); }
            Json &value(const char *text) { return value(std::string_view{text}); }
            Json &value(bool flag) {
                separate();
                out_ += flag ? "true" : "false";
                return *this;
            }
            Json &value(f64 number) {
                separate();
                if (!std::isfinite(number)) {
                    out_ += "null";
                } else {
                    char buffer[40];
                    const auto result = std::to_chars(buffer, buffer + sizeof(buffer), number);
                    out_.append(buffer, result.ptr);
                }
                return *this;
            }
            Json &value(f32 number) { return value(static_cast<f64>(number)); }
            template <std::integral T>
                requires(!std::same_as<T, bool>)
            Json &value(T number) {
                separate();
                out_ += std::to_string(number);
                return *this;
            }
            Json &null() {
                separate();
                out_ += "null";
                return *this;
            }

            template <class T>
            Json &field(std::string_view name, const T &v) {
                key(name);
                return value(v);
            }

            Json &raw(const std::string &json) {
                separate();
                out_ += json;
                return *this;
            }

            [[nodiscard]] std::string take() { return std::move(out_); }

          private:
            Json &open(char c) {
                separate();
                out_ += c;
                fresh_ = true;
                return *this;
            }
            Json &close(char c) {
                out_ += c;
                fresh_ = false;
                return *this;
            }
            void separate() {
                if (!fresh_) {
                    out_ += ',';
                }
                fresh_ = false;
            }
            void string(std::string_view text) {
                out_ += '"';
                for (const unsigned char c : text) {
                    switch (c) {
                        case '"': out_ += "\\\""; break;
                        case '\\': out_ += "\\\\"; break;
                        case '\n': out_ += "\\n"; break;
                        case '\r': out_ += "\\r"; break;
                        case '\t': out_ += "\\t"; break;
                        default:
                            if (c < 0x20) {
                                char buffer[8];
                                std::snprintf(buffer, sizeof(buffer), "\\u%04x", c);
                                out_ += buffer;
                            } else {
                                out_ += static_cast<char>(c);
                            }
                    }
                }
                out_ += '"';
            }

            std::string out_;
            bool fresh_ = true;
        };

        template <class T, class Fn>
        void array_of(Json &j, std::string_view name, const std::vector<T> &items, Fn &&write) {
            j.key(name).begin_array();
            for (const T &item : items) write(item);
            j.end_array();
        }

        void write_vec3(Json &j, std::string_view name, const std::array<f32, 3> &v) {
            j.key(name).begin_array().value(v[0]).value(v[1]).value(v[2]).end_array();
        }

    } // namespace

    std::string json_quote(std::string_view text) {
        Json j;
        j.value(text);
        return j.take();
    }

    std::string to_json(const Property &p) {
        Json j;
        j.begin_object().field("name", p.name);
        j.key("value");
        std::visit([&](const auto &v) {
            using V = std::decay_t<decltype(v)>;
            if constexpr (std::is_same_v<V, bool>) j.value(v);
            else if constexpr (std::is_same_v<V, i64>) j.value(v);
            else if constexpr (std::is_same_v<V, f64>) j.value(v);
            else j.value(v);
        }, p.value);
        if (!p.unit.empty()) j.field("unit", p.unit);
        return j.end_object().take();
    }

    std::string to_json(const LayoutInfo &l) {
        Json j;
        j.begin_object().field("kind", l.kind).field("name", l.name).field("channels", l.channels).field("ambisonic_order", l.ambisonic_order);
        array_of(j, "speakers", l.speakers, [&](const ChannelDescription &c) {
            j.begin_object().field("role", c.role).field("azimuth_degrees", c.azimuth_degrees).field("elevation_degrees", c.elevation_degrees).end_object();
        });
        return j.end_object().take();
    }

    std::string to_json(const SourceInfo &s) {
        Json j;
        j.begin_object()
            .field("kind", s.kind)
            .field("channels", s.channels)
            .field("sample_rate", s.sample_rate)
            .field("native_rate", s.native_rate);
        j.key("layout").raw(to_json(s.layout));
        j.field("seekable", s.seekable)
            .field("live", s.live)
            .field("supports_rate", s.supports_rate)
            .field("finished", s.finished)
            .field("position_frames", s.position_frames)
            .field("length_frames", s.length_frames)
            .field("position_seconds", s.position_seconds)
            .field("duration_seconds", s.duration_seconds);
        array_of(j, "details", s.details, [&](const Property &p) { j.raw(to_json(p)); });
        array_of(j, "inputs", s.inputs, [&](const SourceInfo &i) { j.raw(to_json(i)); });
        return j.end_object().take();
    }

    std::string to_json(const ParameterState &p) {
        Json j;
        j.begin_object()
            .field("index", p.index)
            .field("name", p.name)
            .field("unit", p.unit)
            .field("minimum", p.minimum)
            .field("maximum", p.maximum)
            .field("default", p.default_value)
            .field("value", p.value)
            .field("logarithmic", p.logarithmic);
        array_of(j, "choices", p.choices, [&](const UString &c) { j.value(c); });
        return j.end_object().take();
    }

    std::string to_json(const EffectInfo &e) {
        Json j;
        j.begin_object()
            .field("index", e.index)
            .field("name", e.name)
            .field("kind", e.kind)
            .field("sample_rate", e.sample_rate)
            .field("channels", e.channels)
            .field("max_block_frames", e.max_block_frames)
            .field("latency_frames", e.latency_frames)
            .field("latency_seconds", e.latency_seconds)
            .field("tail_frames", e.tail_frames)
            .field("tail_seconds", e.tail_seconds);
        array_of(j, "parameters", e.parameters, [&](const ParameterState &p) { j.raw(to_json(p)); });
        array_of(j, "meters", e.meters, [&](const Property &p) { j.raw(to_json(p)); });
        return j.end_object().take();
    }

    std::string to_json(const BusInfo &b) {
        Json j;
        j.begin_object().field("id", b.id).field("name", b.name).field("output", b.output);
        j.key("parent");
        if (b.parent == 0xFFFFFFFFu) j.null(); else j.value(b.parent);
        j.field("depth", b.depth)
            .field("master", b.master)
            .field("volume", b.volume)
            .field("muted", b.muted)
            .field("peak", b.peak)
            .field("rms", b.rms)
            .field("channels", b.channels)
            .field("latency_frames", b.latency_frames);
        array_of(j, "children", b.children, [&](u32 c) { j.value(c); });
        array_of(j, "effects", b.effects, [&](const EffectInfo &e) { j.raw(to_json(e)); });
        return j.end_object().take();
    }

    std::string to_json(const VoiceInfo &v) {
        Json j;
        j.begin_object().field("id", v.id).field("state", v.state);
        j.key("source").raw(to_json(v.source));
        array_of(j, "buses", v.buses, [&](u32 b) { j.value(b); });
        j.field("volume", v.volume).field("pitch", v.pitch).field("spatial", v.spatial).field("space", v.space).field("panner", v.panner);
        write_vec3(j, "position", v.position);
        write_vec3(j, "velocity", v.velocity);
        j.field("rolloff", v.rolloff)
            .field("min_distance", v.min_distance)
            .field("max_distance", v.max_distance)
            .field("rolloff_factor", v.rolloff_factor)
            .field("spread", v.spread)
            .field("priority", v.priority)
            .field("doppler_factor", v.doppler_factor);
        j.key("aux_bus");
        if (v.aux_bus == 0xFFFFFFFFu) j.null(); else j.value(v.aux_bus);
        j.field("aux_send", v.aux_send)
            .field("use_acoustics", v.use_acoustics)
            .field("position_seconds", v.position_seconds_now)
            .field("duration_seconds", v.duration_seconds)
            .field("effective_gain", v.effective_gain)
            .field("distance", v.distance);
        write_vec3(j, "direction", v.direction);
        j.field("doppler_ratio", v.doppler_ratio)
            .field("occlusion_gain", v.occlusion_gain)
            .field("occlusion_cutoff_hz", v.occlusion_cutoff_hz)
            .field("reverb_send", v.reverb_send);
        array_of(j, "effects", v.effects, [&](const EffectInfo &e) { j.raw(to_json(e)); });
        return j.end_object().take();
    }

    std::string to_json(const OutputInfo &o) {
        Json j;
        j.begin_object().field("id", o.id).field("name", o.name).field("kind", o.kind).field("device", o.device);
        j.key("layout").raw(to_json(o.layout));
        j.field("master_bus", o.master_bus)
            .field("ambisonic_order", o.ambisonic_order)
            .field("max_objects", o.max_objects)
            .field("objects_consumed", o.objects_consumed)
            .field("peak", o.peak)
            .field("rms", o.rms);
        return j.end_object().take();
    }

    std::string to_json(const EngineInfo &e) {
        Json j;
        j.begin_object()
            .field("sample_rate", e.sample_rate)
            .field("block_frames", e.block_frames)
            .field("block_seconds", e.block_seconds)
            .field("max_voices", e.max_voices)
            .field("max_physical_voices", e.max_physical_voices)
            .field("mix_threads", e.mix_threads)
            .field("speed_of_sound", e.speed_of_sound)
            .field("acoustics_delay_seconds", e.acoustics_delay_seconds)
            .field("compute_backend", e.compute_backend)
            .field("simd", e.simd)
            .field("voices", e.voices)
            .field("physical_voices", e.physical_voices)
            .field("virtual_voices", e.virtual_voices)
            .field("compute_voices", e.compute_voices)
            .field("dropped_commands", e.dropped_commands)
            .field("master_peak", e.master_peak)
            .field("clock_seconds", e.clock_seconds);
        array_of(j, "outputs", e.outputs, [&](const OutputInfo &o) { j.raw(to_json(o)); });
        array_of(j, "buses", e.buses, [&](const BusInfo &b) { j.raw(to_json(b)); });
        return j.end_object().take();
    }

    std::string to_json(const ComponentInfo &c) {
        Json j;
        j.begin_object().field("kind", c.kind).field("name", c.name);
        array_of(j, "details", c.details, [&](const Property &p) { j.raw(to_json(p)); });
        return j.end_object().take();
    }

} // namespace SFT::Audio
