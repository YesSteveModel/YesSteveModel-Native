#include "world_impl.h"

#include <utility>

#include "joints.h"

namespace ysm::physics {
using enum ParameterField;

void PhysicsWorld::Impl::ApplyBodyParameters(std::span<const float> parameters) {
    if (!layout.gravity_slots.empty()) {
        Float3 gravity{};
        for (const auto source : layout.gravity_slots) gravity[layout.slots[source].axis] = parameters[source];
        system.SetGravity(ToVec(gravity));
        against_gravity = -ToVec(gravity).NormalizedOr(JPH::Vec3::sZero());
    }
    for (size_t row = 0; row < body_values.values.size(); ++row) {
        const auto& group = layout.body_slots.groups[row];
        auto& desc = body_values.values[row];
        auto& body = *bodies[group.index];
        for (const auto source : group.sources) {
            const float value = parameters[source];
            switch (layout.slots[source].field) {
                case kBodyActive: desc.active = value != 0; break;
                case kGravityScale: desc.gravity_scale = value; break;
                case kGravityFalloff: desc.gravity_falloff = value; break;
                case kImmobile: desc.immobile = value; break;
                case kFriction: body.SetFriction(desc.friction = value); break;
                case kRestitution: body.SetRestitution(desc.restitution = value); break;
                case kLinearDecayRate:
                    desc.linear_decay_rate = value;
                    if (!layout.follows[group.index]) body.GetMotionProperties()->SetLinearDamping(value);
                    break;
                case kAngularDecayRate:
                    desc.angular_decay_rate = value;
                    body.GetMotionProperties()->SetAngularDamping(value);
                    break;
                default: std::unreachable();
            }
        }
    }
}

void PhysicsWorld::Impl::ApplyJointParameters(size_t index, std::span<const float> parameters) {
    const auto row = layout.joint_slots.row_by_index[index];
    auto& desc = joint_values.values[row];
    auto& joint = *joints[index];
    bool drives_changed = false;
    for (const auto source : layout.joint_slots.groups[row].sources) {
        const auto& slot = layout.slots[source];
        const float value = parameters[source];
        const auto set = [&](float& field) { drives_changed |= std::exchange(field, value) != value; };
        switch (slot.field) {
            case kJointActive: desc.active = value != 0; break;
            case kTargetPose: desc.target_pose = value != 0 ? TargetPose::kAnimation : TargetPose::kRest; break;
            case kConeHalfAngle: set(desc.rot_limit[2]); break;
            case kLinearSpringP1: set(desc.lin_spring_p1[slot.axis]); break;
            case kLinearSpringP2: set(desc.lin_spring_p2[slot.axis]); break;
            case kAngularSpringP1: set(desc.ang_spring_p1[slot.axis]); break;
            case kAngularSpringP2: set(desc.ang_spring_p2[slot.axis]); break;
            default: std::unreachable();
        }
    }
    if (drives_changed) UpdateJointDrives(joint, desc);
}

void PhysicsWorld::Impl::ApplyDistanceParameters(size_t index, std::span<const float> parameters) {
    const auto row = layout.distance_slots.row_by_index[index];
    auto& desc = distance_values.values[row];
    for (const auto source : layout.distance_slots.groups[row].sources) {
        const float value = parameters[source];
        switch (layout.slots[source].field) {
            case kDistanceActive: desc.active = value != 0; break;
            case kMinDistance: desc.min_distance = value; break;
            case kMaxDistance: desc.max_distance = value; break;
            case kDistanceSpringP1: desc.spring_p1 = value; break;
            case kDistanceSpringP2: desc.spring_p2 = value; break;
            default: std::unreachable();
        }
    }
    UpdateDistanceSpring(*distance_joints[index], desc);
}
}  // namespace ysm::physics
