#include <Renderer/UI/TextBridge.hpp>


namespace SFT::UI {

    /// Invokes the callable behavior provided by `UI`.
    ///
    /// @param key Key used to identify the requested entry.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function does not throw exceptions.
    namespace {
        [[nodiscard]] usize shape_hash(usize seed, usize font_id, usize font_size, usize letter_spacing) noexcept {
            seed ^= (font_id << 1) + 0x9e3779b9 + (seed << 6) + (seed >> 2);
            seed ^= (font_size << 1) + 0x9e3779b9 + (seed << 6) + (seed >> 2);
            seed ^= (letter_spacing << 1) + 0x9e3779b9 + (seed << 6) + (seed >> 2);
            return seed;
        }
    } // namespace

    usize TextBridge::ShapeCacheKeyHash::operator()(const ShapeCacheKeyView &key) const noexcept {
        // std::hash<string> and std::hash<string_view> agree for equal text, so a view finds the entry its owning key was stored under.
        return shape_hash(std::hash<std::string_view>{}(key.content), static_cast<usize>(key.font_id), key.font_size, key.letter_spacing);
    }

    usize TextBridge::ShapeCacheKeyHash::operator()(const ShapeCacheKey &key) const noexcept {
        usize seed = std::hash<string>{}(key.content);
        seed ^= (static_cast<usize>(key.font_id) << 1) + 0x9e3779b9 + (seed << 6) + (seed >> 2);
        seed ^= (static_cast<usize>(key.font_size) << 1) + 0x9e3779b9 + (seed << 6) + (seed >> 2);
        seed ^= (static_cast<usize>(key.letter_spacing) << 1) + 0x9e3779b9 + (seed << 6) + (seed >> 2);
        return seed;
    }

} // namespace SFT::UI

