#include <Renderer/UI/UiInput.hpp>

#include <algorithm>
#include <utility>

namespace SFT::UI {

    void UiInput::move_pointer(glm::vec2 position) noexcept { pointer_.position = position; }

    void UiInput::set_pointer_down(bool down, f64 time_seconds) noexcept {
        if (down != pointer_.down) {
            pointer_.pressed = pointer_.pressed || down;
            pointer_.released = pointer_.released || !down;
            if (down) {
                if (time_seconds < 0.0) {
                    time_seconds = std::chrono::duration<f64>(std::chrono::steady_clock::now().time_since_epoch()).count();
                }
                const glm::vec2 offset = pointer_.position - last_press_position_;
                // A fingertip is not a pixel: a second tap lands a good way from the first.
                const f32 radius = pointer_.touch ? std::max(multi_click_radius_, 24.0f) : multi_click_radius_;
                const bool in_run = time_seconds - last_press_time_ <= multi_click_interval_ &&
                                    glm::dot(offset, offset) <= radius * radius;
                click_run_ = in_run ? static_cast<u8>(std::min<u32>(click_run_ + 1u, 255u)) : u8{1};
                last_press_time_ = time_seconds;
                last_press_position_ = pointer_.position;
                pointer_.press_position = pointer_.position;
                pointer_.click_count = click_run_;
            }
        }
        pointer_.down = down;
    }

    void UiInput::cancel_pointer() noexcept {
        pointer_.cancelled = true;
        pointer_.down = false;
    }

    void UiInput::set_touch(u64 id, glm::vec2 position, bool down, f32 pressure, bool cancelled) noexcept {
        auto found = std::ranges::find(touches_, id, &TouchState::id);
        if (found == touches_.end()) {
            if (!down) return;
            touches_.push_back(TouchState{.id = id, .position = position, .pressure = pressure, .down = true, .pressed = true});
            return;
        }
        found->delta += position - found->position;
        found->position = position;
        found->pressure = pressure;
        if (down != found->down) {
            found->pressed = found->pressed || down;
            found->released = found->released || !down;
        }
        found->down = down;
        found->cancelled = found->cancelled || cancelled;
    }

    void UiInput::add_pinch(f32 scale_delta, f32 scale, glm::vec2 center) noexcept {
        gesture_.pinch_scale_delta *= scale_delta;
        gesture_.pinch_scale = scale;
        gesture_.center = center;
        gesture_.fingers = 2;
    }
    void UiInput::add_rotation(f32 delta_radians, glm::vec2 center) noexcept {
        gesture_.rotation_delta += delta_radians;
        gesture_.center = center;
        gesture_.fingers = 2;
    }
    void UiInput::add_pan(glm::vec2 delta, glm::vec2 center) noexcept {
        gesture_.pan_delta += delta;
        gesture_.center = center;
        gesture_.fingers = std::max<u32>(gesture_.fingers, 1);
    }
    void UiInput::add_swipe(glm::vec2 velocity) noexcept { gesture_.swipe_velocity = velocity; }
    void UiInput::add_tap(u32 taps, glm::vec2 position, u32 fingers) noexcept {
        gesture_.taps = taps;
        gesture_.two_finger_tap = fingers >= 2;
        gesture_.center = position;
        gesture_.fingers = fingers;
    }
    void UiInput::add_long_press(glm::vec2 position) noexcept {
        gesture_.long_press = true;
        gesture_.center = position;
    }

    void UiInput::add_scroll(glm::vec2 delta) noexcept { pointer_.scroll_delta += delta; }

    void UiInput::add_text(std::string_view utf8) {
        typed_text_ += utf8;
        composing_ = false;
        composition_text_.clear();
    }

    void UiInput::set_composition(std::string_view utf8) {
        composition_text_ = utf8;
        composing_ = !composition_text_.empty();
    }

    void UiInput::press_key(EditKey key) { keys_.push_back(key); }

    TextEditInput UiInput::text_input(std::function<UString()> get_clipboard_text,
                                      std::function<void(const UString &)> set_clipboard_text) const {
        return TextEditInput{
            .typed_text = typed_text_,
            .keys = keys_,
            .shift_held = shift_held_,
            .word_modifier_held = word_modifier_held_,
            .composition_text = composition_text_,
            .composing = composing_,
            .get_clipboard_text = std::move(get_clipboard_text),
            .set_clipboard_text = std::move(set_clipboard_text),
        };
    }

    void UiInput::end_frame() noexcept {
        end_pointer_frame();
        end_text_frame();
    }

    void UiInput::end_pointer_frame() noexcept {
        pointer_.pressed = false;
        // `press_position` stays while the button is held: it is where a drag began, and a drag outlives the frame of its press. A press
        // and release inside one frame still hand the frame its press position; it goes with that frame.
        if (!pointer_.down) {
            pointer_.press_position.reset();
        }
        pointer_.click_count = 0;
        pointer_.released = false;
        pointer_.cancelled = false;
        pointer_.scroll_delta = glm::vec2{0.0f};
        // A finger that lifted was seen for this frame (with its `released` edge); now it goes. The others lose their edges and movement.
        std::erase_if(touches_, [](const TouchState &touch) { return !touch.down; });
        for (TouchState &touch : touches_) {
            touch.pressed = false;
            touch.released = false;
            touch.cancelled = false;
            touch.delta = glm::vec2{0.0f};
        }
        gesture_ = GestureState{};
    }

    void UiInput::end_text_frame() noexcept {
        typed_text_.clear();
        keys_.clear();
    }

} // namespace SFT::UI
