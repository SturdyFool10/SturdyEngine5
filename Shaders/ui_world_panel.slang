// A UI texture placed in the 3D scene (Renderer/Graph/UiNodes.cpp, node `ui.world_panel`).
//
// The panel is a parallelogram in world space: `origin` is the UI's top-left corner, `uAxis` runs to the top-right corner and `vAxis` to the
// bottom-left (their lengths are the panel's width and height). Every pixel casts a ray from the camera through itself, finds where it meets the
// panel's plane, converts that point to (u, v) in the panel and, if it is inside, composites the UI texel over the scene color -- unless the scene
// is in front of the panel there (the scene depth is compared with the panel point's own depth), so walls, props and the player correctly hide a
// panel behind them.
//
// This is a compute kernel (no vertex pipeline), so a panel can use any transform, be viewed from any angle, and costs one pass over the frame.
import sturdy_common;
import sturdy_space;

struct PanelConstants {
    float4x4 inverseViewProjection;
    float4x4 viewProjection;
    // xyz camera position
    float4 cameraPosition;
    // xyz world position of the UI's top-left corner
    float4 origin;
    // xyz top-left -> top-right; w = opacity
    float4 uAxis;
    // xyz top-left -> bottom-left; w = depth bias (in NDC depth units, towards the camera)
    float4 vAxis;
    // x,y = frame extent; z = flags (bit 0: reversed-Z depth, bit 1: visible from the back too, bit 2: UI texture has premultiplied alpha);
    // w = the panel's curvature as float bits: the angle in radians its width spans around a vertical cylinder (0 = flat)
    uint4 extent;
    // rgb multiplier on the UI color; a = brightness scale (HDR: how bright the UI's white is relative to the scene's units)
    float4 tint;
};

ConstantBuffer<PanelConstants> panel;
Texture2D<float4> sceneColor;
DepthTexture2D sceneDepth;
Texture2D<float4> panelColor;
SamplerState linearSampler;
[format("rgba16f")]
WTexture2D<float4> colorOut;

[shader("compute")]
[numthreads(8, 8, 1)]
void panelMain(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= panel.extent.xy)) {
        return;
    }
    int2 pixel = int2(id.xy);
    float4 scene = sceneColor.Load(int3(pixel, 0));
    float4 result = scene;

    bool reversed = (panel.extent.z & 1u) != 0u;
    bool doubleSided = (panel.extent.z & 2u) != 0u;
    bool premultiplied = (panel.extent.z & 4u) != 0u;

    float2 uv = (float2(pixel) + 0.5) / float2(panel.extent.xy);
    float farDepth = reversed ? 0.0 : 1.0;
    float3 target = sturdySpaceClipToWorld(float4(uvToNdc(uv), farDepth, 1.0), panel.inverseViewProjection);
    float3 rayOrigin = panel.cameraPosition.xyz;
    float3 rayDir = normalize(target - rayOrigin);

    float3 u = panel.uAxis.xyz;
    float3 v = panel.vAxis.xyz;
    float3 n = cross(u, v);
    float denom = dot(n, rayDir);
    float curvature = asfloat(panel.extent.w);
    if (abs(curvature) > 1.0e-4) {
        // A curved panel: the width bends by `curvature` radians around a cylinder whose axis runs along v and whose centre lies on the front side
        // (like a wrap-around display). Intersect the ray with the cylinder in the plane perpendicular to the axis.
        float width = length(u);
        float height = length(v);
        float3 uHat = u / width;
        float3 vHat = v / height;
        float3 front = -normalize(n);
        float radius = width / abs(curvature);
        float3 mid = panel.origin.xyz + u * 0.5;
        float3 center = mid + front * (radius * cos(abs(curvature) * 0.5));
        float3 o = rayOrigin - center;
        o -= vHat * dot(o, vHat);
        float3 d = rayDir - vHat * dot(rayDir, vHat);
        float a = dot(d, d);
        if (a > 1.0e-10) {
            float b = dot(o, d);
            float c = dot(o, o) - radius * radius;
            float disc = b * b - a * c;
            if (disc >= 0.0) {
                float root = sqrt(disc);
                float t0 = (-b - root) / a;
                float t1 = (-b + root) / a;
                // Nearest valid hit on the arc (the viewer is normally inside the cylinder, so the far root).
                for (int k = 0; k < 2; ++k) {
                    float t = k == 0 ? t0 : t1;
                    if (t <= 0.0) {
                        continue;
                    }
                    float3 hit = rayOrigin + rayDir * t;
                    float3 p = hit - center;
                    p -= vHat * dot(p, vHat);
                    float phi = atan2(dot(p, uHat), dot(p, -front));
                    float s = phi / abs(curvature) + 0.5;
                    float vv = dot(hit - panel.origin.xyz, vHat) / height;
                    bool fromInside = dot(rayDir, p) > 0.0; // moving outward through the surface: seen from the concave (front) side
                    if (s < 0.0 || s > 1.0 || vv < 0.0 || vv > 1.0 || (!fromInside && !doubleSided)) {
                        continue;
                    }
                    float4 clip = sturdySpaceWorldToClip(hit, panel.viewProjection);
                    float panelDepth = clip.z / clip.w + (reversed ? panel.vAxis.w : -panel.vAxis.w);
                    float sceneDepthValue = sceneDepth.Load(int3(pixel, 0));
                    bool visible = reversed ? (panelDepth >= sceneDepthValue) : (panelDepth <= sceneDepthValue);
                    if (visible) {
                        float4 ui = panelColor.SampleLevel(linearSampler, float2(s, vv), 0.0);
                        float alpha = ui.a * panel.uAxis.w;
                        float3 color = premultiplied ? (ui.a > 0.0 ? ui.rgb / ui.a : float3(0.0, 0.0, 0.0)) : ui.rgb;
                        color *= panel.tint.rgb * panel.tint.a;
                        result = float4(lerp(scene.rgb, color, alpha), scene.a);
                    }
                    break;
                }
            }
        }
        colorOut.Store(pixel, result);
        return;
    }
    if (abs(denom) > 1.0e-8) {
        float t = dot(n, panel.origin.xyz - rayOrigin) / denom;
        // With u pointing right and v down, n = u x v points away from the viewer the panel faces, so the ray runs along n (denom > 0) when the front is seen.
        bool front = denom > 0.0;
        if (t > 0.0 && (front || doubleSided)) {
            float3 hit = rayOrigin + rayDir * t;
            float3 offset = hit - panel.origin.xyz;
            float uu = dot(u, u);
            float uvDot = dot(u, v);
            float vv = dot(v, v);
            float ou = dot(offset, u);
            float ov = dot(offset, v);
            float det = uu * vv - uvDot * uvDot;
            if (abs(det) > 1.0e-12) {
                float2 puv = float2((ou * vv - ov * uvDot) / det, (ov * uu - ou * uvDot) / det);
                if (all(puv >= float2(0.0, 0.0)) && all(puv <= float2(1.0, 1.0))) {
                    float4 clip = sturdySpaceWorldToClip(hit, panel.viewProjection);
                    float panelDepth = clip.z / clip.w;
                    panelDepth += reversed ? panel.vAxis.w : -panel.vAxis.w;
                    float sceneDepthValue = sceneDepth.Load(int3(pixel, 0));
                    bool visible = reversed ? (panelDepth >= sceneDepthValue) : (panelDepth <= sceneDepthValue);
                    if (visible) {
                        float4 ui = panelColor.SampleLevel(linearSampler, puv, 0.0);
                        float alpha = ui.a * panel.uAxis.w;
                        float3 color = premultiplied ? (ui.a > 0.0 ? ui.rgb / ui.a : float3(0.0, 0.0, 0.0)) : ui.rgb;
                        color *= panel.tint.rgb * panel.tint.a;
                        result = float4(lerp(scene.rgb, color, alpha), scene.a);
                    }
                }
            }
        }
    }
    colorOut.Store(pixel, result);
}
