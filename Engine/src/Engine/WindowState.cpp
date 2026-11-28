#include <Engine/WindowState.hpp>

#include <algorithm>


namespace SFT::Engine {

    /// Performs the sync operation for `Engine` using the supplied arguments.
    ///
    /// @param windows Window used or affected by the operation.
    /// @param primary `primary` value used by the operation.
    ///
    /// @return Returns an engaged optional containing the result on success; returns `std::nullopt` when no result can be produced.
    /// @note This function does not throw exceptions.
    void WindowState::sync(std::vector<WindowSnapshot> windows, std::optional<WindowManager::WindowId> primary) noexcept {
        windows_ = std::move(windows);
        primary_ = primary;
    }

    /// Returns the current or globally available windows value.
    ///
    /// @return Returns a non-owning view of the underlying data; the view remains valid only while that storage is not invalidated.
    /// @note This function does not throw exceptions.
    std::span<const WindowSnapshot> WindowState::windows() const noexcept { return windows_; }

    void WindowState::set_displays(std::vector<WindowManager::DisplayInfo> displays) noexcept { displays_ = std::move(displays); }

    std::span<const WindowManager::DisplayInfo> WindowState::displays() const noexcept { return displays_; }

    const WindowManager::DisplayInfo *WindowState::display_at(WindowManager::WindowRect rect) const noexcept {
        if (displays_.empty()) {
            return nullptr;
        }
        const i32 center_x = rect.x + rect.width / 2;
        const i32 center_y = rect.y + rect.height / 2;
        const WindowManager::DisplayInfo *best = nullptr;
        i64 best_overlap = -1;
        for (const WindowManager::DisplayInfo &display : displays_) {
            if (display.bounds.contains(center_x, center_y)) {
                return &display;
            }
            const i64 overlap_w = std::max<i64>(0, std::min<i64>(rect.x + rect.width, display.bounds.x + display.bounds.width) - std::max<i64>(rect.x, display.bounds.x));
            const i64 overlap_h = std::max<i64>(0, std::min<i64>(rect.y + rect.height, display.bounds.y + display.bounds.height) - std::max<i64>(rect.y, display.bounds.y));
            if (overlap_w * overlap_h > best_overlap) {
                best_overlap = overlap_w * overlap_h;
                best = &display;
            }
        }
        if (best != nullptr && best_overlap > 0) {
            return best;
        }
        for (const WindowManager::DisplayInfo &display : displays_) {
            if (display.primary) {
                return &display;
            }
        }
        return &displays_.front();
    }

    f32 WindowState::display_scale_at(WindowManager::WindowRect rect) const noexcept {
        const WindowManager::DisplayInfo *display = display_at(rect);
        return display != nullptr && display->content_scale > 0.0f ? display->content_scale : 1.0f;
    }

    /// Finds the requested entry in the available state.
    ///
    /// @param id Identifier of the target object or resource.
    ///
    /// @return Returns a pointer to the requested object/resource, or `nullptr` when it is unavailable.
    /// @note Absence is represented by a null pointer rather than an exception.
    /// @note This function does not throw exceptions.
    const WindowSnapshot *WindowState::find(WindowManager::WindowId id) const noexcept {
        for (const WindowSnapshot &snapshot : windows_) {
            if (snapshot.id == id) {
                return &snapshot;
            }
        }
        return nullptr;
    }

    /// Returns the current or globally available primary value.
    ///
    /// @return Returns a pointer to the requested object/resource, or `nullptr` when it is unavailable.
    /// @note This function does not throw exceptions.
    const WindowSnapshot *WindowState::primary() const noexcept {
        return primary_ ? find(*primary_) : nullptr;
    }

} // namespace SFT::Engine

