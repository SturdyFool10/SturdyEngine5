#pragma once

#include <Foundation/Foundation.hpp>

#include <memory>
#include <unordered_map>
#include <vector>

#include <glm/mat4x4.hpp>
#include <glm/vec4.hpp>

#include <Async/Async.hpp>
#include <Renderer/Text/FontManager.hpp>
#include <Renderer/Text3D.hpp>

namespace SFT::Engine {

    /// Text that lives in the 3D scene: world-space glyphs drawn from the same signed-distance-field atlas as the UI, so it stays sharp at any
    /// distance. Each glyph picks the single-channel (SDF) or multi-channel (MSDF) field from how big it appears on screen, so a sign read from
    /// across a room and the same sign an arm's length away both keep clean edges and corners.
    ///
    /// The font is described like any other (`Text::StackRequest`): family or role, weight, OpenType features of any tag, variable-font axes,
    /// language. Text is placed by a transform -- its local x is the reading direction, y is up, and it lies in the xy plane -- or turned to face
    /// the camera with `billboard`. Drawn over the finished frame with a depth test against the scene (no lighting, no bloom).
    ///
    /// All methods are thread-safe.
    class Text3d {
      public:
        using Handle = u32;

        struct Desc {
            UString text;
            Text::StackRequest font;
            Renderer::Text3dLayoutOptions layout;
            /// Text space -> world; the anchor point of the text (see `layout.anchor`) lands on its translation.
            glm::mat4 transform{1.0f};
            /// World units per em.
            f32 size = 1.0f;
            glm::vec4 color{1.0f};
            bool billboard = false;
        };

        /// Adds a text; returns its handle, or 0 when its font or layout could not be made.
        [[nodiscard]] Handle add(const Desc &desc);
        void remove(Handle handle);
        void clear();

        // Cheap changes: no re-layout.
        bool set_transform(Handle handle, const glm::mat4 &transform);
        bool set_color(Handle handle, const glm::vec4 &color);
        bool set_size(Handle handle, f32 size);
        bool set_billboard(Handle handle, bool billboard);
        // Changes that lay the text out again.
        bool set_text(Handle handle, const UString &text);
        bool set_font(Handle handle, const Text::StackRequest &font);
        bool set_layout(Handle handle, const Renderer::Text3dLayoutOptions &layout);

        /// The description a handle was made with (kept current by the setters).
        [[nodiscard]] std::optional<Desc> get(Handle handle) const;
        /// The laid-out text, e.g. to read its size in ems or to feed `Text::text_vector_shape`'s sibling tools.
        [[nodiscard]] std::shared_ptr<const Renderer::Text3dLayout> layout_of(Handle handle) const;
        [[nodiscard]] usize count() const;

        void set_enabled(bool enabled);
        [[nodiscard]] bool enabled() const;
        void set_settings(const Renderer::Text3dSettings &settings);
        [[nodiscard]] Renderer::Text3dSettings settings() const;

        /// The items to draw this frame (taken on the game thread when the frame is prepared). Null when there are none.
        [[nodiscard]] std::shared_ptr<const std::vector<Renderer::Text3dItem>> snapshot();

      private:
        struct Entry {
            Desc desc;
            std::shared_ptr<const Renderer::Text3dLayout> layout;
        };
        struct State {
            std::unordered_map<Handle, Entry> entries;
            Handle next = 1;
            bool enabled = true;
            Renderer::Text3dSettings settings{};
            std::shared_ptr<const std::vector<Renderer::Text3dItem>> cached;
        };

        [[nodiscard]] static std::shared_ptr<const Renderer::Text3dLayout> lay_out(const Desc &desc);

        mutable Async::Mutex<State> state_;
    };

} // namespace SFT::Engine
