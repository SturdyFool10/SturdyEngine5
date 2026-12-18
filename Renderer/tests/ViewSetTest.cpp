// The frame's views: counts and masks, the packed GPU block, history fallback, the visibility test across views, the centre view, and the refusals. Pure CPU.

#include <Renderer/Views/ViewSet.hpp>

#include <glm/gtc/matrix_transform.hpp>

#include <cmath>
#include <cstdio>
#include <string>

using namespace SFT;
using namespace SFT::Renderer;

namespace {

    int failures = 0;
    void check(bool ok, const char *what) {
        if (!ok) {
            std::fprintf(stderr, "FAILED: %s\n", what);
            ++failures;
        }
    }

    /// A camera at `position` looking down -Z, 90 degrees across, depth 0..1.
    ViewDesc camera_at(glm::vec3 position, f32 aspect = 1.0f) {
        ViewDesc v;
        v.view = glm::translate(glm::mat4(1.0f), -position);
        v.projection = glm::perspectiveRH_ZO(glm::radians(90.0f), aspect, 0.1f, 100.0f);
        return v;
    }

} // namespace

int main() {
    // ---- one view ----
    const ViewSet one = ViewSet::single(camera_at({0, 0, 0}));
    check(one.count() == 1 && !one.is_multi_view() && one.view_mask() == 1u, "a single view has mask 1");
    const ViewGpuBlock block1 = one.gpu_block();
    check(block1.count == 1 && block1.views[0].far_index.y == 0.0f && block1.views[0].far_index.x == 1000.0f, "the block records its count, index and far plane");
    check(std::abs(block1.views[0].view_projection[0][0] - 1.0f) < 1e-5f, "view_projection is projection * view");
    const glm::mat4 round_trip = block1.views[0].view_projection * block1.views[0].inverse_view_projection;
    check(std::abs(round_trip[0][0] - 1.0f) < 1e-4f && std::abs(round_trip[1][1] - 1.0f) < 1e-4f && std::abs(round_trip[3][3] - 1.0f) < 1e-4f, "the inverse really inverts");
    check(block1.views[0].previous_view_projection == block1.views[0].view_projection, "a view without history uses its current view-projection as the previous one");

    // ---- two views (eyes 64 mm apart) ----
    ViewDesc left = camera_at({-0.032f, 0, 0});
    ViewDesc right = camera_at({0.032f, 0, 0});
    right.previous_view_projection = glm::mat4(2.0f);
    right.has_previous = true;
    const ViewDesc eyes[2] = {left, right};
    auto stereo = ViewSet::create(eyes);
    check(stereo.has_value(), "two views are accepted");
    if (stereo) {
        check(stereo->count() == 2 && stereo->is_multi_view() && stereo->view_mask() == 0b11u, "two views have mask 0b11");
        const ViewGpuBlock block = stereo->gpu_block();
        check(block.count == 2 && block.views[1].far_index.y == 1.0f, "the second view is index 1");
        check(std::abs(block.views[0].position_near.x + 0.032f) < 1e-5f && std::abs(block.views[1].position_near.x - 0.032f) < 1e-5f, "positions come from the view matrices");
        check(block.views[1].previous_view_projection == glm::mat4(2.0f), "a view with history keeps it");
        const ViewGpuBlock per_view = stereo->gpu_block_for_view(1);
        check(per_view.count == 1 && std::abs(per_view.views[0].position_near.x - 0.032f) < 1e-5f && per_view.views[0].far_index.y == 1.0f, "a per-view block is count 1 with that view in slot 0");
        check(stereo->gpu_block_for_view(9).views[0].far_index.y == 0.0f, "an out-of-range view falls back to view 0 instead of reading past the array");

        // Visibility: a sphere far to the left of the left eye's frustum but inside the left one only is seen by the set.
        check(stereo->sphere_visible({0, 0, -5}, 0.5f), "something straight ahead is visible");
        check(!stereo->sphere_visible({0, 0, 5}, 0.5f), "something behind both eyes is not visible");
        check(!stereo->sphere_visible({0, 100, -5}, 0.5f), "something far above is not visible");
        // At depth 5 a 90 degree eye sees x within 5 of its own position: -5.02 is inside the left eye's frustum (left eye at -0.032) and outside the right eye's.
        const glm::vec3 only_left{-5.02f, 0, -5.0f};
        check(stereo->sphere_visible_in_view(0, only_left, 0.0f) && !stereo->sphere_visible_in_view(1, only_left, 0.0f), "a point only the left eye sees");
        check(stereo->sphere_visible(only_left, 0.0f), "the set sees what one eye sees");
        check(!stereo->sphere_visible({-5.2f, 0, -5.0f}, 0.0f), "and not what neither sees");

        // Everything either eye sees is seen by the centre view.
        const ViewSet centre = ViewSet::single(stereo->center_view());
        bool contains = true;
        for (f32 x = -30.0f; x <= 30.0f; x += 3.0f) {
            for (f32 y = -30.0f; y <= 30.0f; y += 3.0f) {
                const glm::vec3 p{x, y, -20.0f};
                if (stereo->sphere_visible(p, 0.0f) && !centre.sphere_visible(p, 0.05f)) contains = false;
            }
        }
        check(contains, "the centre view sees everything the eyes see (sampled on a lattice at depth 20)");
        check(std::abs(centre.position(0).x) < 1e-5f, "the centre view sits midway between the eyes");
    }

    // ---- four views ----
    ViewDesc quad[4] = {camera_at({0, 0, 0}), camera_at({0, 0, 0}), camera_at({0, 0, 0}), camera_at({0, 0, 0})};
    auto four = ViewSet::create(quad);
    check(four && four->view_mask() == 0b1111u, "four views have mask 0b1111");

    // ---- refusals ----
    check(!ViewSet::create({}).has_value() && ViewSet::create({}).error() == ViewSetError::BadCount, "no views is refused");
    const ViewDesc five[5] = {};
    check(!ViewSet::create(five).has_value() && ViewSet::create(five).error() == ViewSetError::BadCount, "more than max_views is refused");
    ViewDesc bad = camera_at({0, 0, 0});
    bad.view[3][0] = std::nanf("");
    check(!ViewSet::create(std::span<const ViewDesc>{&bad, 1}).has_value() && ViewSet::create(std::span<const ViewDesc>{&bad, 1}).error() == ViewSetError::BadMatrix, "a NaN matrix is refused");
    ViewDesc singular = camera_at({0, 0, 0});
    singular.projection = glm::mat4(0.0f);
    check(!ViewSet::create(std::span<const ViewDesc>{&singular, 1}).has_value(), "a singular projection is refused");
    check(!to_string(ViewSetError::BadCount).empty() && !to_string(ViewSetError::BadMatrix).empty(), "errors have messages");

    if (failures == 0) std::printf("ViewSetTest passed\n");
    return failures == 0 ? 0 : 1;
}
