#include <Engine/XrInputBridge.hpp>

#include <cmath>

#include <glm/geometric.hpp>

namespace SFT::Engine {

    namespace {
        SpatialPose to_spatial(const XR::SpaceLocation &location, const glm::mat4 &to_world, glm::vec3 linear, glm::vec3 angular) {
            SpatialPose pose;
            pose.position = glm::vec3(to_world * glm::vec4(location.pose.position, 1.0f));
            pose.orientation = glm::quat_cast(to_world) * location.pose.orientation;
            pose.linear_velocity = glm::vec3(to_world * glm::vec4(linear, 0.0f));
            pose.angular_velocity = glm::vec3(to_world * glm::vec4(angular, 0.0f));
            pose.position_valid = location.position_valid;
            pose.orientation_valid = location.orientation_valid;
            pose.tracked = location.position_tracked || location.orientation_tracked;
            // OpenXR reports tracked/valid flags, not a confidence number: tracked is full, valid-but-predicted is half.
            pose.confidence = pose.tracked ? 1.0f : (location.position_valid || location.orientation_valid ? 0.5f : 0.0f);
            return pose;
        }
    } // namespace

    InputDevice XrInputPublisher::device_of(u32 id) const {
        const auto found = devices_.find(id);
        return InputDevice{found != devices_.end() ? found->second.kind : InputDeviceKind::XrController, id};
    }

    void XrInputPublisher::send(InputEvent event) { bus_.dispatch(std::move(event)); }

    void XrInputPublisher::add_device(u32 id, InputDeviceKind kind, u8 hand) {
        devices_[id] = Device{.kind = kind, .hand = hand};
        InputEvent event;
        event.type = InputEventType::XrDeviceConnected;
        event.device = {kind, id};
        event.hand = hand;
        send(std::move(event));
    }

    void XrInputPublisher::remove_device(u32 id) {
        const auto found = devices_.find(id);
        if (found == devices_.end()) return;
        InputEvent event;
        event.type = InputEventType::XrDeviceDisconnected;
        event.device = {found->second.kind, id};
        event.hand = found->second.hand;
        devices_.erase(found);
        std::erase_if(held_, [&](const auto &entry) { return static_cast<u32>(entry.first >> 32) == id; });
        send(std::move(event));
    }

    void XrInputPublisher::publish_actions(const XR::Input &input) {
        for (const XrControlMapping &mapping : mappings_) {
            const InputDevice device = device_of(mapping.device_id);
            const u8 hand = devices_.contains(mapping.device_id) ? devices_[mapping.device_id].hand : u8{2};
            const auto key = [&](u32 slot) { return (static_cast<u64>(mapping.device_id) << 32) | (mapping.control + slot); };
            const auto edge = [&](bool down, f32 value) {
                Held &held = held_[key(0)];
                if (held.down == down) return;
                held.down = down;
                InputEvent event;
                event.type = down ? InputEventType::XrButtonDown : InputEventType::XrButtonUp;
                event.device = device;
                event.hand = hand;
                event.control = mapping.control;
                event.value = event.raw_value = value;
                send(std::move(event));
            };
            const auto axis = [&](u32 slot, f32 value) {
                Held &held = held_[key(slot) | (1ULL << 31)];
                if (std::abs(held.value - value) < 0.002f) return;
                held.value = value;
                InputEvent event;
                event.type = InputEventType::XrAxis;
                event.device = device;
                event.hand = hand;
                event.control = mapping.control + slot;
                event.value = event.raw_value = value;
                send(std::move(event));
            };
            switch (mapping.kind) {
                case XrControlMapping::Kind::Button: {
                    const auto state = input.get_boolean(mapping.action, mapping.subaction);
                    if (state && state->active) edge(state->value, state->value ? 1.0f : 0.0f);
                    break;
                }
                case XrControlMapping::Kind::Trigger: {
                    const auto state = input.get_float(mapping.action, mapping.subaction);
                    if (!state || !state->active) break;
                    axis(0, state->value);
                    const bool was = held_[key(0)].down;
                    if (!was && state->value >= mapping.press_threshold) edge(true, state->value);
                    else if (was && state->value <= mapping.release_threshold) edge(false, state->value);
                    break;
                }
                case XrControlMapping::Kind::Stick: {
                    const auto state = input.get_vector2(mapping.action, mapping.subaction);
                    if (!state || !state->active) break;
                    axis(0, state->value.x);
                    axis(1, state->value.y);
                    break;
                }
            }
        }
    }

    void XrInputPublisher::publish_pose(u32 id, const XR::SpaceLocation &location, const glm::mat4 &tracking_to_world, glm::vec3 linear_velocity,
                                        glm::vec3 angular_velocity) {
        Device &device = devices_[id];
        const InputDevice who{device.kind, id};
        const SpatialPose pose = to_spatial(location, tracking_to_world, linear_velocity, angular_velocity);
        // Tracking changes first, so a listener sees "lost" before the last (invalid) pose and "recovered" before the first good one.
        if (device.tracked && !pose.tracked && !pose.position_valid) {
            device.tracked = false;
            InputEvent lost;
            lost.type = InputEventType::XrTrackingLost;
            lost.device = who;
            lost.hand = device.hand;
            send(std::move(lost));
        } else if (!device.tracked && pose.tracked) {
            device.tracked = true;
            InputEvent recovered;
            recovered.type = InputEventType::XrTrackingRecovered;
            recovered.device = who;
            recovered.hand = device.hand;
            send(std::move(recovered));
        }
        InputEvent event;
        event.type = InputEventType::XrPose;
        event.device = who;
        event.hand = device.hand;
        event.pose = pose;
        send(std::move(event));
    }

    void XrInputPublisher::publish_hand(u32 id, const XR::HandState &hand, const glm::mat4 &tracking_to_world) {
        Device &device = devices_[id];
        const InputDevice who{device.kind == InputDeviceKind::XrController ? InputDeviceKind::XrHand : device.kind, id};
        if (!hand.active) {
            if (device.tracked) {
                device.tracked = false;
                device.pinching = false;
                InputEvent lost;
                lost.type = InputEventType::XrTrackingLost;
                lost.device = who;
                lost.hand = device.hand;
                send(std::move(lost));
            }
            return;
        }
        if (!device.tracked) {
            device.tracked = true;
            InputEvent recovered;
            recovered.type = InputEventType::XrTrackingRecovered;
            recovered.device = who;
            recovered.hand = device.hand;
            send(std::move(recovered));
        }
        InputEvent joints;
        joints.type = InputEventType::XrHandJoints;
        joints.device = who;
        joints.hand = device.hand;
        joints.joints.reserve(hand.joints.size());
        for (const XR::HandJointPose &joint : hand.joints) {
            XR::SpaceLocation location;
            location.pose = joint.pose;
            location.position_valid = joint.position_valid;
            location.orientation_valid = joint.orientation_valid;
            location.position_tracked = joint.position_tracked;
            location.orientation_tracked = joint.orientation_tracked;
            joints.joints.push_back(to_spatial(location, tracking_to_world, joint.velocity_valid ? joint.linear_velocity : glm::vec3{0.0f},
                                               joint.velocity_valid ? joint.angular_velocity : glm::vec3{0.0f}));
        }
        send(std::move(joints));

        // Pinch with hysteresis: closes under 2 cm, opens past 4 cm; the value is how closed it is.
        const f32 distance = hand.pinch_distance();
        if (distance >= 0.0f) {
            const bool closing = !device.pinching && distance < 0.02f;
            const bool opening = device.pinching && distance > 0.04f;
            if (closing || opening) {
                device.pinching = closing;
                InputEvent gesture;
                gesture.type = InputEventType::XrHandGesture;
                gesture.device = who;
                gesture.hand = device.hand;
                gesture.control = 0;
                gesture.value = gesture.raw_value = closing ? 1.0f : 0.0f;
                send(std::move(gesture));
            }
        }
    }

    void XrInputPublisher::publish_ray(u32 id, glm::vec3 origin, glm::vec3 direction, bool down) {
        Device &device = devices_[id];
        InputEvent event;
        event.device = {device.kind, id};
        event.hand = device.hand;
        event.pointer_id = ray_pointer_id(id);
        event.pointer_type = PointerType::XrRay;
        event.primary = true;
        event.has_ray = true;
        event.ray_origin = origin;
        event.ray_direction = glm::normalize(direction);
        event.button = WindowManager::MouseButton::Left;
        event.buttons = down ? 1u : 0u;
        if (!device.ray_active) {
            device.ray_active = true;
            InputEvent enter = event;
            enter.type = InputEventType::PointerEnter;
            send(std::move(enter));
        }
        InputEvent move = event;
        move.type = InputEventType::PointerMove;
        send(std::move(move));
        if (down && !device.ray_down) {
            device.ray_down = true;
            InputEvent press = event;
            press.type = InputEventType::PointerDown;
            send(std::move(press));
        } else if (!down && device.ray_down) {
            device.ray_down = false;
            InputEvent release = event;
            release.type = InputEventType::PointerUp;
            send(std::move(release));
        }
    }

    void XrInputPublisher::publish_ray_from_pose(u32 id, const XR::SpaceLocation &location, const glm::mat4 &tracking_to_world, bool down) {
        if (!location.usable()) {
            clear_ray(id);
            return;
        }
        const glm::vec3 origin = glm::vec3(tracking_to_world * glm::vec4(location.pose.position, 1.0f));
        const glm::vec3 forward = glm::vec3(tracking_to_world * glm::vec4(location.pose.orientation * glm::vec3{0.0f, 0.0f, -1.0f}, 0.0f));
        publish_ray(id, origin, forward, down);
    }

    void XrInputPublisher::clear_ray(u32 id) {
        const auto found = devices_.find(id);
        if (found == devices_.end() || !found->second.ray_active) return;
        Device &device = found->second;
        InputEvent event;
        event.device = {device.kind, id};
        event.pointer_id = ray_pointer_id(id);
        event.pointer_type = PointerType::XrRay;
        event.has_ray = true;
        if (device.ray_down) {
            event.type = InputEventType::PointerCancel;
            event.cancelled = true;
            send(event);
        }
        device.ray_down = false;
        device.ray_active = false;
        event.type = InputEventType::PointerLeave;
        send(std::move(event));
    }

} // namespace SFT::Engine
