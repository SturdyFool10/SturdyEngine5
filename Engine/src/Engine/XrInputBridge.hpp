#pragma once

#include <Foundation/Foundation.hpp>

#include <Engine/InputEvents.hpp>
#include <XR/Hands.hpp>
#include <XR/Input.hpp>
#include <XR/Session.hpp>

#include <string>
#include <unordered_map>
#include <vector>

#include <glm/mat4x4.hpp>

namespace SFT::Engine {

    /// What one declared OpenXR action becomes on the input bus.
    struct XrControlMapping {
        enum class Kind : u8 {
            /// A boolean action: `XrButtonDown` / `XrButtonUp` on its edges.
            Button,
            /// A float action (trigger, grip squeeze): `XrAxis` as it changes, plus button edges when it crosses `press_threshold` / `release_threshold`.
            Trigger,
            /// A 2D action (thumbstick, trackpad): `XrAxis` for `control` (x) and `control + 1` (y).
            Stick,
        };
        XR::ActionId action;
        /// The action's subaction path (`/user/hand/left`), or empty for all.
        std::string subaction;
        Kind kind = Kind::Button;
        /// The control number listeners see (their own numbering: 0 select, 1 grip, ...).
        u32 control = 0;
        /// The bus device the events come from (see `XrInputPublisher::add_device`).
        u32 device_id = 0;
        f32 press_threshold = 0.6f;
        f32 release_threshold = 0.4f;
    };

    /// Feeds the input bus from an OpenXR session: controllers and hands become devices, declared actions become buttons and axes, poses and hand
    /// joints become `XrPose` / `XrHandJoints`, tracking changes become `XrTrackingLost` / `XrTrackingRecovered`, and a pointing ray becomes a
    /// pointer (`PointerType::XrRay`) that the UI and `route_rays_to_world_ui` understand. Nothing here is specific to a headset: an application
    /// declares its actions with `XR::InputBuilder`, maps them here and calls `publish*` once per frame after `Input::sync`.
    ///
    /// The bus does the cleanup: a device removed, or tracking lost, releases what the device held.
    class XrInputPublisher {
      public:
        explicit XrInputPublisher(InputEvents &bus) noexcept : bus_(bus) {}

        /// A controller, hand or headset. `hand` is 0 left, 1 right, 2 neither. Sends `XrDeviceConnected`.
        void add_device(u32 id, InputDeviceKind kind, u8 hand);
        /// Sends `XrDeviceDisconnected` (which releases its buttons and cancels its pointer).
        void remove_device(u32 id);
        void add(XrControlMapping mapping) { mappings_.push_back(std::move(mapping)); }

        /// Reads every mapped action and sends what changed. Call after `XR::Input::sync`.
        void publish_actions(const XR::Input &input);
        /// A device's pose in world space (`tracking_to_world` carries the headset's tracking space into the scene). Also reports tracking changes.
        void publish_pose(u32 id, const XR::SpaceLocation &location, const glm::mat4 &tracking_to_world = glm::mat4{1.0f}, glm::vec3 linear_velocity = {},
                          glm::vec3 angular_velocity = {});
        /// A hand's joints (world space), with each joint's validity; also a `Pinch` gesture (`XrHandGesture`, control 0, value 0..1) when the
        /// thumb and index close or open.
        void publish_hand(u32 id, const XR::HandState &hand, const glm::mat4 &tracking_to_world = glm::mat4{1.0f});
        /// Aims a pointer along a ray (world space) for device `id`; `down` is the select button. The pointer is `PointerType::XrRay` with
        /// `has_ray` set; its id is `ray_pointer_id(id)`.
        void publish_ray(u32 id, glm::vec3 origin, glm::vec3 direction, bool down);
        /// The pointer ray of a controller pose: out of the pose's -Z (OpenXR's forward).
        void publish_ray_from_pose(u32 id, const XR::SpaceLocation &location, const glm::mat4 &tracking_to_world, bool down);
        /// Ends the device's pointer (the ray left the surface, the hand was lowered).
        void clear_ray(u32 id);

        [[nodiscard]] static u32 ray_pointer_id(u32 device_id) noexcept { return 1000 + device_id; }

      private:
        struct Device {
            InputDeviceKind kind = InputDeviceKind::XrController;
            u8 hand = 2;
            bool tracked = true;
            bool pinching = false;
            bool ray_active = false;
            bool ray_down = false;
        };
        struct Held {
            bool down = false;
            f32 value = 0.0f;
        };
        [[nodiscard]] InputDevice device_of(u32 id) const;
        void send(InputEvent event);

        InputEvents &bus_;
        std::unordered_map<u32, Device> devices_;
        std::vector<XrControlMapping> mappings_;
        std::unordered_map<u64, Held> held_;
    };

} // namespace SFT::Engine
