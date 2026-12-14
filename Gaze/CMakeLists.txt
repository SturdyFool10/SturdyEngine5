# Sturdy.Gaze — where the user is looking, from any source, as one API. A headset's eye tracker (OpenXR, vendor APIs), a tracker on a flat display, or
# a simulated/bridged source all produce the same `GazeSample`; `GazeService` picks the best live source, smooths it, classifies fixations and saccades,
# and `Foveation` turns the result into per-tile shading rates for foveated rendering. Nothing here knows about OpenXR, a graphics API or a window
# system, so all of it is tested on the CPU (plans/vr-support.md).
sturdy_add_package(Gaze
    PUBLIC_DEPS
        Sturdy::Foundation
        Sturdy::GLM
        Sturdy::Async
)

sturdy_add_tests(Gaze TIMEOUT 30)
