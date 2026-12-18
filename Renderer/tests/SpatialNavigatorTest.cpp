/// SpatialNavigator picks the control in the pushed direction by where controls are.

#include <Renderer/UI/SpatialNavigator.hpp>

#include <iostream>
#include <vector>

namespace {
    using namespace SFT;
    int failures = 0;
    void check(bool condition, const char *message) {
        if (!condition) {
            std::cerr << "FAILED: " << message << '\n';
            ++failures;
        }
    }
    UI::InteractionTarget box(u32 key, f32 x, f32 y, f32 w = 40.0f, f32 h = 20.0f) { return {key, {{x, y}, {w, h}}}; }
} // namespace

int main() {
    // A 2x2 grid with an odd one out far to the right: 1 2 / 3 4, and 5 at the right of row 1.
    const std::vector<UI::InteractionTarget> targets{box(1, 0, 0), box(2, 60, 0), box(3, 0, 40), box(4, 60, 40), box(5, 200, 2)};
    UI::SpatialNavigator nav;
    const auto pick = [&](u32 current, UI::NavDirection direction) {
        return nav.pick(UI::NavQuery{.targets = targets, .current = current, .from = {0, 0}, .direction = direction});
    };
    check(pick(1, UI::NavDirection::Right) == 2u, "right goes to the next control in the row, not the diagonal one");
    check(pick(1, UI::NavDirection::Down) == 3u, "down goes to the control below");
    check(pick(2, UI::NavDirection::Right) == 5u, "right skips to the next control further along the row");
    check(pick(4, UI::NavDirection::Up) == 2u, "up goes to the control above");
    check(!pick(1, UI::NavDirection::Left), "left of the first control stays put");
    check(!pick(1, UI::NavDirection::Up), "above the top stays put");
    nav.config().wrap = true;
    check(pick(1, UI::NavDirection::Left) == 5u, "with wrap, the far edge is the opposite side's last control");
    nav.config().wrap = false;
    check(nav.pick(UI::NavQuery{.targets = targets, .from = {190, 5}, .direction = UI::NavDirection::Down}) == 5u, "with no current control, the nearest one to the pointer is chosen");
    nav.config().override_move = [](const UI::NavQuery &) { return std::optional<UI::NavChoice>{UI::NavChoice{3u}}; };
    check(pick(1, UI::NavDirection::Right) == 3u, "an override decides");
    nav.config().override_move = [](const UI::NavQuery &) { return std::optional<UI::NavChoice>{UI::NavChoice{}}; };
    check(!pick(1, UI::NavDirection::Right), "an override can say stay");
    return failures == 0 ? 0 : 1;
}
