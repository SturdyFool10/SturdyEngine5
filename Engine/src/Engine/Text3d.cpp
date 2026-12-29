#include <Engine/Text3d.hpp>

namespace SFT::Engine {

    std::shared_ptr<const Renderer::Text3dLayout> Text3d::lay_out(const Desc &desc) {
        const auto stack = Text::FontManager::global().build_stack(desc.font);
        if (stack == nullptr) {
            return nullptr;
        }
        return Renderer::make_text3d_layout(stack, desc.text.as_ustr(), desc.layout);
    }

    Text3d::Handle Text3d::add(const Desc &desc) {
        auto layout = lay_out(desc);
        if (layout == nullptr) {
            return 0;
        }
        auto state = state_.lock();
        const Handle handle = state->next++;
        state->entries.emplace(handle, Entry{.desc = desc, .layout = std::move(layout)});
        state->cached.reset();
        return handle;
    }

    void Text3d::remove(Handle handle) {
        auto state = state_.lock();
        if (state->entries.erase(handle) != 0) {
            state->cached.reset();
        }
    }

    void Text3d::clear() {
        auto state = state_.lock();
        state->entries.clear();
        state->cached.reset();
    }

    namespace {
        template <class State, class Handle, class Change>
        bool edit(State &state, Handle handle, Change &&change) {
            const auto found = state.entries.find(handle);
            if (found == state.entries.end()) {
                return false;
            }
            change(found->second);
            state.cached.reset();
            return true;
        }
    } // namespace

    bool Text3d::set_transform(Handle handle, const glm::mat4 &transform) {
        auto state = state_.lock();
        return edit(*state, handle, [&](Entry &entry) { entry.desc.transform = transform; });
    }

    bool Text3d::set_color(Handle handle, const glm::vec4 &color) {
        auto state = state_.lock();
        return edit(*state, handle, [&](Entry &entry) { entry.desc.color = color; });
    }

    bool Text3d::set_size(Handle handle, f32 size) {
        auto state = state_.lock();
        return edit(*state, handle, [&](Entry &entry) { entry.desc.size = size; });
    }

    bool Text3d::set_billboard(Handle handle, bool billboard) {
        auto state = state_.lock();
        return edit(*state, handle, [&](Entry &entry) { entry.desc.billboard = billboard; });
    }

    bool Text3d::set_text(Handle handle, const UString &text) {
        std::optional<Desc> desc = get(handle);
        if (!desc) {
            return false;
        }
        desc->text = text;
        auto layout = lay_out(*desc);
        if (layout == nullptr) {
            return false;
        }
        auto state = state_.lock();
        return edit(*state, handle, [&](Entry &entry) {
            entry.desc.text = text;
            entry.layout = std::move(layout);
        });
    }

    bool Text3d::set_font(Handle handle, const Text::StackRequest &font) {
        std::optional<Desc> desc = get(handle);
        if (!desc) {
            return false;
        }
        desc->font = font;
        auto layout = lay_out(*desc);
        if (layout == nullptr) {
            return false;
        }
        auto state = state_.lock();
        return edit(*state, handle, [&](Entry &entry) {
            entry.desc.font = font;
            entry.layout = std::move(layout);
        });
    }

    bool Text3d::set_layout(Handle handle, const Renderer::Text3dLayoutOptions &layout_options) {
        std::optional<Desc> desc = get(handle);
        if (!desc) {
            return false;
        }
        desc->layout = layout_options;
        auto layout = lay_out(*desc);
        if (layout == nullptr) {
            return false;
        }
        auto state = state_.lock();
        return edit(*state, handle, [&](Entry &entry) {
            entry.desc.layout = layout_options;
            entry.layout = std::move(layout);
        });
    }

    std::optional<Text3d::Desc> Text3d::get(Handle handle) const {
        auto state = state_.lock();
        const auto found = state->entries.find(handle);
        if (found == state->entries.end()) {
            return std::nullopt;
        }
        return found->second.desc;
    }

    std::shared_ptr<const Renderer::Text3dLayout> Text3d::layout_of(Handle handle) const {
        auto state = state_.lock();
        const auto found = state->entries.find(handle);
        return found == state->entries.end() ? nullptr : found->second.layout;
    }

    usize Text3d::count() const {
        auto state = state_.lock();
        return state->entries.size();
    }

    void Text3d::set_enabled(bool enabled) {
        auto state = state_.lock();
        state->enabled = enabled;
        state->cached.reset();
    }

    bool Text3d::enabled() const {
        auto state = state_.lock();
        return state->enabled;
    }

    void Text3d::set_settings(const Renderer::Text3dSettings &settings) {
        auto state = state_.lock();
        state->settings = settings;
    }

    Renderer::Text3dSettings Text3d::settings() const {
        auto state = state_.lock();
        return state->settings;
    }

    std::shared_ptr<const std::vector<Renderer::Text3dItem>> Text3d::snapshot() {
        auto state = state_.lock();
        if (!state->enabled || state->entries.empty()) {
            return nullptr;
        }
        if (state->cached == nullptr) {
            auto items = std::make_shared<std::vector<Renderer::Text3dItem>>();
            items->reserve(state->entries.size());
            for (const auto &[handle, entry] : state->entries) {
                items->push_back(Renderer::Text3dItem{
                    .layout = entry.layout,
                    .transform = entry.desc.transform,
                    .size = entry.desc.size,
                    .color = entry.desc.color,
                    .billboard = entry.desc.billboard,
                    .id = handle,
                });
            }
            state->cached = std::move(items);
        }
        return state->cached;
    }

} // namespace SFT::Engine
