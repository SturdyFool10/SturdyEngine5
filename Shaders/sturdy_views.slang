// Per-view data for stereo (VR) and multi-view rendering.
//
// Usage from any shader under project_root/Shaders/*:
//     import sturdy_views;
//
// A frame has 1..STURDY_MAX_VIEWS views (Renderer::ViewSet packs them: Renderer/src/Renderer/Views/ViewSet.hpp). A pass relates to them in one of three ways:
//   * multiview pass (VK_KHR_multiview): the pass runs once, the GPU repeats every draw once per view, and a shader asks which view it is in with SV_ViewID
//     (`sturdyView(viewId)` returns that view's data and `viewId` also selects the layer of an array render target);
//   * per-view pass: the pass runs once per view with a block whose `count` is 1 and whose view 0 is that view, so it calls `sturdyView(0)` (or the helpers below
//     with 0) and samples ordinary 2D textures;
//   * shared pass: ignores this module.
// The same shader code therefore serves a desktop window (count 1) and a headset (count 2): nothing is conditional on stereo.
//
// The block is a global parameter named `sturdyViewBlock`: the renderer binds it by that name.

static const uint STURDY_MAX_VIEWS = 4;

struct SturdyViewData {
    float4x4 view;
    float4x4 projection;
    float4x4 view_projection;
    float4x4 inverse_view_projection;
    float4x4 previous_view_projection;
    // xyz = world-space position of the view, w = near plane.
    float4 position_near;
    // x = far plane, y = the view's index.
    float4 far_index;
};

struct SturdyViewBlock {
    uint count;
    uint3 reserved;
    SturdyViewData views[STURDY_MAX_VIEWS];
};

ConstantBuffer<SturdyViewBlock> sturdyViewBlock;

// The data of view `view_id` (SV_ViewID, or 0 in a per-view pass). An id past the last view reads the last view rather than out of bounds.
SturdyViewData sturdyView(uint view_id) {
    return sturdyViewBlock.views[min(view_id, max(sturdyViewBlock.count, 1u) - 1u)];
}

float4 sturdyWorldToClip(float3 world_position, uint view_id) {
    return mul(sturdyView(view_id).view_projection, float4(world_position, 1.0));
}

// Where the previous frame had this point, for motion vectors and temporal reprojection.
float4 sturdyWorldToPreviousClip(float3 world_position, uint view_id) {
    return mul(sturdyView(view_id).previous_view_projection, float4(world_position, 1.0));
}

float3 sturdyViewWorldPosition(uint view_id) {
    return sturdyView(view_id).position_near.xyz;
}

// World-space point for a pixel's clip-space position and depth (0..1, the RHI's convention) in a view.
float3 sturdyClipToWorld(float2 ndc_xy, float depth, uint view_id) {
    const float4 world = mul(sturdyView(view_id).inverse_view_projection, float4(ndc_xy, depth, 1.0));
    return world.xyz / world.w;
}
