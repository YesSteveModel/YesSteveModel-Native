#include "compiled_spec.h"

#include <algorithm>
#include <cmath>
#include <exception>
#include <format>
#include <new>
#include <numbers>
#include <string_view>

#include <c_string_view.h>
#include <err.h>

#include "proto/baked/compiled_physics.proto.h"

namespace ysm::lib::physics_bridge {
namespace {
namespace pb = ysm::proto::baked::physics;

bool Finite(float value) { return std::isfinite(value); }

bool ReadVec3(const pb::CompiledVec3& src, physics::Float3& dst) {
    if (!Finite(src.x) || !Finite(src.y) || !Finite(src.z)) [[unlikely]] {
        return false;
    }
    dst = {src.x, src.y, src.z};
    return true;
}

bool ReadQuat(const pb::CompiledQuat& src, physics::Quaternion& dst) {
    if (!Finite(src.x) || !Finite(src.y) || !Finite(src.z) || !Finite(src.w)) [[unlikely]] {
        return false;
    }
    if (src.x == 0 && src.y == 0 && src.z == 0 && src.w == 0) [[unlikely]] {
        return false;
    }
    dst = {src.x, src.y, src.z, src.w};
    return true;
}

absl::Status ReadInitialSlots(const pb::CompiledPhysicsSpec& spec, physics::AssetDesc& desc) {
    using enum physics::InitialField;
    // The first three fields have up to three components. Rotation is last and uses six.
    constexpr auto bit = [](physics::InitialField field, uint32_t axis = 0) {
        return 1u << (3 * static_cast<unsigned>(field) + axis);
    };
    constexpr std::array<unsigned, 4> kShapeWidths{0, 1, 3, 2};
    std::vector<uint16_t> seen;
    if (!spec.initial_slots.empty()) {
        seen.resize(std::max(desc.bodies.size(), desc.joints.size()));
    }
    for (const auto& src : spec.initial_slots) {
        const auto invalid = [&] {
            return absl::InvalidArgumentError(
                std::format("Invalid initial physics slot[{}] (field {}, index {}, axis {})"_sv,
                            desc.initial_slots.size(), static_cast<int>(src.field), src.index, src.axis));
        };
        if (src.field < pb::CompiledInitialField::kShapeParameter ||
            src.field > pb::CompiledInitialField::kRotationLimit) [[unlikely]] {
            return invalid();
        }
        const auto field = static_cast<physics::InitialField>(src.field);
        const auto index = src.index;
        if (field == kRotationLimit) {
            if (index >= desc.joints.size()) return invalid();
            const auto& joint = desc.joints[index];
            // A cone's third component is reserved for the sample phase.
            if (src.axis >= (joint.rot_limit_type == physics::RotationLimit::kCone ? 2u : 6u) ||
                joint.rot_limit[src.axis] != 0) return invalid();
        } else {
            if (index >= desc.bodies.size()) return invalid();
            const auto& body = desc.bodies[index];
            if (field == kShapeParameter) {
                if (src.axis >= kShapeWidths[static_cast<unsigned>(body.shape_type)] ||
                    body.shape_params[src.axis] != 0) return invalid();
            } else if (field == kLocalPosition) {
                if (body.mode != physics::BodyMode::kBone || body.shape_type == physics::ShapeType::kNone ||
                    src.axis >= 3 || body.local_pos[src.axis] != 0) return invalid();
            } else if (body.mode == physics::BodyMode::kBone || src.axis != 0 || body.mass != 0) {
                return invalid();
            }
        }
        const auto mask = bit(field, src.axis);
        if (seen[index] & mask) return invalid();
        seen[index] |= mask;
        desc.initial_slots.push_back({field, static_cast<uint16_t>(index), static_cast<uint8_t>(src.axis)});
    }
    for (size_t i = 0; i < desc.bodies.size(); ++i) {
        const auto& body = desc.bodies[i];
        const auto mask = seen.empty() ? 0u : seen[i];
        if (body.mode != physics::BodyMode::kBone && !(body.mass > 0 || (mask & bit(kMass)))) {
            return absl::InvalidArgumentError(std::format("Invalid mass for physics body[{}]"_sv, i));
        }
        for (unsigned axis = 0; axis < kShapeWidths[static_cast<unsigned>(body.shape_type)]; ++axis) {
            if (mask & bit(kShapeParameter, axis)) continue;
            const bool height = body.shape_type == physics::ShapeType::kCapsule && axis == 1;
            if (height ? body.shape_params[axis] < 0 : body.shape_params[axis] <= 0) {
                return absl::InvalidArgumentError(std::format("Invalid shape dimensions for physics body[{}]"_sv, i));
            }
        }
    }
    for (size_t i = 0; i < desc.joints.size(); ++i) {
        const auto& joint = desc.joints[i];
        const bool cone = joint.rot_limit_type == physics::RotationLimit::kCone;
        const auto mask = seen.empty() ? 0u : seen[i];
        for (unsigned axis = 0; axis < (cone ? 2u : 6u); axis += 2) {
            const auto pair = bit(kRotationLimit, axis) | bit(kRotationLimit, axis + 1);
            if (!(mask & pair) && joint.rot_limit[axis] > joint.rot_limit[axis + 1]) {
                return absl::InvalidArgumentError(std::format("Reversed angle for physics joint[{}]"_sv, i));
            }
        }
    }
    return absl::OkStatus();
}

absl::Status ReadSlots(const pb::CompiledPhysicsSpec& spec, physics::AssetDesc& desc) {
    using enum physics::ParameterField;
    // Fields already distinguish tables, so equal indices can share a mask.
    constexpr auto bit = [](physics::ParameterField field, uint32_t axis = 0) {
        return uint64_t{1} << (3 * static_cast<unsigned>(field) + axis);
    };
    static_assert(3 * static_cast<unsigned>(kDistanceSpringP2) + 2 < 64);
    std::vector<uint64_t> seen;
    if (!spec.slots.empty()) {
        seen.resize(std::max({size_t{1}, desc.bodies.size(), desc.joints.size(), desc.distance_joints.size()}));
    }
    desc.slots.reserve(spec.slots.size());
    for (const auto& src : spec.slots) {
        const auto invalid = [&] {
            return absl::InvalidArgumentError(
                std::format("Invalid physics slot[{}] (field {}, index {}, axis {})"_sv, desc.slots.size(),
                            static_cast<int>(src.field), src.index, src.axis));
        };
        if (src.field < pb::CompiledParameterField::kGravity ||
            src.field > pb::CompiledParameterField::kDistanceSpringP2) [[unlikely]] {
            return invalid();
        }
        const auto field = static_cast<physics::ParameterField>(src.field);
        const auto index = src.index;
        const bool vector = field == kGravity || (field >= kLinearSpringP1 && field <= kAngularSpringP2);
        if (src.axis >= (vector ? 3u : 1u)) [[unlikely]] {
            return invalid();
        }
        if (field == kGravity) {
            if (index != 0) [[unlikely]] {
                return invalid();
            }
        } else if (field < kJointActive) {
            if (index >= desc.bodies.size()) [[unlikely]] {
                return invalid();
            }
            const auto& body = desc.bodies[index];
            if (field == kFriction || field == kRestitution) {
                if (body.shape_type == physics::ShapeType::kNone) [[unlikely]] {
                    return invalid();
                }
            } else if (field != kBodyActive && body.mode == physics::BodyMode::kBone) [[unlikely]] {
                return invalid();
            }
        } else if (field < kDistanceActive) {
            if (index >= desc.joints.size()) [[unlikely]] {
                return invalid();
            }
            const auto& joint = desc.joints[index];
            if (field == kConeHalfAngle &&
                joint.rot_limit_type != physics::RotationLimit::kCone) [[unlikely]] {
                return invalid();
            }
            if (field == kTargetPose && (desc.bodies[joint.body_a].bone_index < 0 ||
                                         desc.bodies[joint.body_b].bone_index < 0)) [[unlikely]] {
                return invalid();
            }
        } else if (index >= desc.distance_joints.size()) [[unlikely]] {
            return invalid();
        }
        const auto mask = bit(field, src.axis);
        if (seen[index] & mask) [[unlikely]] {
            return invalid();
        }
        seen[index] |= mask;
        desc.slots.push_back({field, static_cast<uint16_t>(index), static_cast<uint8_t>(src.axis)});
    }
    constexpr auto gravity = bit(kGravity, 0) | bit(kGravity, 1) | bit(kGravity, 2);
    if (!seen.empty() && (seen[0] & gravity) && (seen[0] & gravity) != gravity) [[unlikely]] {
        return absl::InvalidArgumentError("Dynamic gravity requires slots for all three axes"_sv);
    }

    for (size_t i = 0; i < desc.joints.size(); ++i) {
        const auto& joint = desc.joints[i];
        if (joint.limit_pose != physics::TargetPose::kAnimation) continue;
        if (joint.trans_min != physics::Float3{} || joint.trans_max != physics::Float3{} ||
            desc.bodies[joint.body_a].bone_index < 0 || desc.bodies[joint.body_b].bone_index < 0 ||
            (joint.target_pose != physics::TargetPose::kAnimation && (seen.empty() || !(seen[i] & bit(kTargetPose))))) {
            return absl::InvalidArgumentError(std::format("Invalid moving angle frame for physics joint[{}]"_sv, i));
        }
    }
    // Dynamic endpoints are placeholders until the first complete sample.
    for (size_t i = 0; i < desc.distance_joints.size(); ++i) {
        const auto& joint = desc.distance_joints[i];
        if (joint.min_distance > joint.max_distance &&
            (seen.empty() || !(seen[i] & (bit(kMinDistance) | bit(kMaxDistance))))) [[unlikely]] {
            return absl::InvalidArgumentError(
                std::format("Minimum exceeds maximum for physics distance joint[{}]"_sv, i));
        }
    }
    return absl::OkStatus();
}
}  // namespace

absl::StatusOr<physics::AssetDesc> DecodeCompiledSpec(BufferViewR bytes, size_t dynamic_count) {
    pb::CompiledPhysicsSpec spec;
    try {
        spec.from_pb(std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()));
    } catch (const std::bad_alloc&) {
        throw;
    } catch (const std::exception& error) {
        return absl::InvalidArgumentError(
            std::format("Invalid physics descriptor protobuf: {}"_sv, error.what()));
    }
    const size_t bones = spec.bones.size();
    const size_t bodies = spec.bodies.size();
    const size_t joints = spec.joints.size();
    const size_t distance_joints = spec.distance_joints.size();
    if (spec.dynamic_bone_count != dynamic_count || dynamic_count > bones || bones > 65536 || bodies > 512 ||
        joints + distance_joints > 1024) [[unlikely]] {
        return absl::InvalidArgumentError(std::format(
            "Invalid physics descriptor counts: bones {}, dynamic bones {} (expected {}), "
            "bodies {}, joints {}, distance joints {}"_sv,
            bones, spec.dynamic_bone_count, dynamic_count, bodies, joints, distance_joints));
    }

    physics::AssetDesc desc;
    if (!ReadVec3(spec.gravity, desc.gravity)) [[unlikely]] {
        return absl::InvalidArgumentError("Invalid physics gravity"_sv);
    }

    desc.bones.resize(bones);
    for (size_t i = 0; i < bones; ++i) {
        const auto& src = spec.bones[i];
        auto& bone = desc.bones[i];
        if (src.parent_index.has_value()) {
            if (*src.parent_index >= i) [[unlikely]] {
                return absl::InvalidArgumentError(std::format(
                    "Physics bone[{}] must follow its parent (parent index {})."_sv, i, *src.parent_index));
            }
            bone.parent_index = static_cast<int32_t>(*src.parent_index);
        } else {
            bone.parent_index = -1;
        }
        if (!ReadVec3(src.geom_pivot_px, bone.geom_pivot_px) || !ReadVec3(src.bind_pos_m, bone.bind_pos_m) ||
            !ReadQuat(src.bind_rot_quat, bone.bind_rot_quat)) [[unlikely]] {
            return absl::InvalidArgumentError(std::format("Invalid transform for physics bone[{}]"_sv, i));
        }
        bone.requires_uniform_scale = src.requires_uniform_scale;
    }

    size_t writebacks = 0;
    desc.bodies.resize(bodies);
    for (size_t i = 0; i < bodies; ++i) {
        const auto& src = spec.bodies[i];
        auto& body = desc.bodies[i];
        if (src.bone_index.has_value()) {
            if (*src.bone_index >= bones) [[unlikely]] {
                return absl::InvalidArgumentError(
                    std::format("Physics body[{}] references missing bone[{}]"_sv, i, *src.bone_index));
            }
            body.bone_index = static_cast<int32_t>(*src.bone_index);
        } else {
            body.bone_index = -1;
        }
        if (src.immobile_ref_bone_index.has_value()) {
            if (*src.immobile_ref_bone_index >= bones) [[unlikely]] {
                return absl::InvalidArgumentError(
                    std::format("Physics body[{}] references missing immobile bone[{}]"_sv, i,
                                *src.immobile_ref_bone_index));
            }
            body.immobile_ref_bone_index = static_cast<int32_t>(*src.immobile_ref_bone_index);
        } else {
            body.immobile_ref_bone_index = -1;
        }
        if (src.mode > static_cast<uint32_t>(physics::BodyMode::kPhysicsBone) ||
            src.shape_type > static_cast<uint32_t>(physics::ShapeType::kCapsule) ||
            src.collision_group >= 16 || src.non_collision_mask > 0xffffu ||
            src.non_collision_set > 0xffffu) [[unlikely]] {
            return absl::InvalidArgumentError(std::format("Invalid tag for physics body[{}]"_sv, i));
        }
        body.mode = static_cast<physics::BodyMode>(src.mode);
        body.shape_type = static_cast<physics::ShapeType>(src.shape_type);
        if (body.mode != physics::BodyMode::kBone && body.bone_index >= 0) ++writebacks;
        body.collision_group = static_cast<uint8_t>(src.collision_group);
        body.non_collision_mask = static_cast<uint16_t>(src.non_collision_mask);
        body.non_collision_set = static_cast<uint16_t>(src.non_collision_set);
        if (!ReadVec3(src.shape_params, body.shape_params) || !ReadVec3(src.local_pos, body.local_pos) ||
            !ReadQuat(src.local_rot, body.local_rot) || !Finite(src.mass) || !Finite(src.linear_decay_rate) ||
            !Finite(src.angular_decay_rate) || !Finite(src.restitution) || !Finite(src.friction) ||
            !Finite(src.gravity_scale) || !Finite(src.gravity_falloff) || !Finite(src.immobile) ||
            (body.mode != physics::BodyMode::kPhysics && body.bone_index < 0) ||
            (body.shape_type == physics::ShapeType::kNone && body.mode != physics::BodyMode::kBone)) [[unlikely]] {
            return absl::InvalidArgumentError(std::format("Invalid parameters for physics body[{}]"_sv, i));
        }
        if (src.additional_inertia) {
            if (!Finite(*src.additional_inertia) || *src.additional_inertia < 0 ||
                body.bone_index < 0 || body.mode == physics::BodyMode::kBone ||
                (body.shape_type != physics::ShapeType::kCapsule && body.shape_type != physics::ShapeType::kSphere)) {
                return absl::InvalidArgumentError(std::format("Invalid additional inertia for physics body[{}]"_sv, i));
            }
            body.additional_inertia = *src.additional_inertia;
        }
        body.mass = src.mass;
        body.linear_decay_rate = src.linear_decay_rate;
        body.angular_decay_rate = src.angular_decay_rate;
        body.restitution = src.restitution;
        body.friction = src.friction;
        body.gravity_scale = src.gravity_scale;
        body.gravity_falloff = src.gravity_falloff;
        body.immobile = src.immobile;
        body.disable_when_hidden = src.disable_when_hidden;
        body.active = !src.disabled;
    }

    if (writebacks != dynamic_count) {
        return absl::InvalidArgumentError("Inconsistent dynamic bone count"_sv);
    }
    desc.joints.resize(joints);
    for (size_t i = 0; i < joints; ++i) {
        const auto& src = spec.joints[i];
        auto& joint = desc.joints[i];
        if (src.body_a >= bodies || src.body_b >= bodies || src.body_a == src.body_b ||
            (desc.bodies[src.body_a].mode == physics::BodyMode::kBone &&
             desc.bodies[src.body_b].mode == physics::BodyMode::kBone) ||
            src.rot_limit_type > static_cast<uint32_t>(physics::RotationLimit::kCone) ||
            src.spring_mode > static_cast<uint32_t>(physics::SpringMode::kFrequency) ||
            src.target_pose > static_cast<uint32_t>(physics::TargetPose::kAnimation) ||
            src.limit_pose > static_cast<uint32_t>(physics::TargetPose::kAnimation) ||
            src.rot_limit.size() != 6) [[unlikely]] {
            return absl::InvalidArgumentError(
                std::format("Invalid reference or tag for physics joint[{}] (bodies {}, {})"_sv, i,
                            src.body_a, src.body_b));
        }
        joint.body_a = static_cast<uint16_t>(src.body_a);
        joint.body_b = static_cast<uint16_t>(src.body_b);
        joint.rot_limit_type = static_cast<physics::RotationLimit>(src.rot_limit_type);
        joint.spring_mode = static_cast<physics::SpringMode>(src.spring_mode);
        joint.target_pose = static_cast<physics::TargetPose>(src.target_pose);
        joint.limit_pose = static_cast<physics::TargetPose>(src.limit_pose);
        joint.active = !src.disabled;
        joint.disable_collisions = src.disable_collisions;
        if (!ReadVec3(src.local_anchor_a, joint.local_anchor_a) ||
            !ReadVec3(src.local_anchor_b, joint.local_anchor_b) ||
            !ReadQuat(src.local_frame_a, joint.local_frame_a) ||
            !ReadQuat(src.local_frame_b, joint.local_frame_b) || !ReadVec3(src.trans_min, joint.trans_min) ||
            !ReadVec3(src.trans_max, joint.trans_max) || !ReadVec3(src.lin_spring_p1, joint.lin_spring_p1) ||
            !ReadVec3(src.lin_spring_p2, joint.lin_spring_p2) ||
            !ReadVec3(src.ang_spring_p1, joint.ang_spring_p1) ||
            !ReadVec3(src.ang_spring_p2, joint.ang_spring_p2)) [[unlikely]] {
            return absl::InvalidArgumentError(std::format("Invalid parameters for physics joint[{}]"_sv, i));
        }
        for (size_t k = 0; k < 6; ++k) {
            if (!Finite(src.rot_limit[k]) || std::abs(src.rot_limit[k]) > std::numbers::pi_v<float> ||
                (joint.rot_limit_type == physics::RotationLimit::kCone && k == 2 && src.rot_limit[k] < 0)) [[unlikely]] {
                return absl::InvalidArgumentError(
                    std::format("Invalid rotation limit[{}] for physics joint[{}]"_sv, k, i));
            }
            joint.rot_limit[k] = src.rot_limit[k];
        }
    }

    desc.distance_joints.resize(distance_joints);
    for (size_t i = 0; i < distance_joints; ++i) {
        const auto& src = spec.distance_joints[i];
        auto& joint = desc.distance_joints[i];
        if (src.body_a >= bodies || src.body_b >= bodies || src.body_a == src.body_b ||
            (desc.bodies[src.body_a].mode == physics::BodyMode::kBone &&
             desc.bodies[src.body_b].mode == physics::BodyMode::kBone) ||
            src.spring_mode > static_cast<uint32_t>(physics::SpringMode::kFrequency)) [[unlikely]] {
            return absl::InvalidArgumentError(
                std::format("Invalid reference or tag for physics distance joint[{}] (bodies {}, {})"_sv, i,
                            src.body_a, src.body_b));
        }
        joint.body_a = static_cast<uint16_t>(src.body_a);
        joint.body_b = static_cast<uint16_t>(src.body_b);
        joint.spring_mode = static_cast<physics::SpringMode>(src.spring_mode);
        joint.disable_collisions = src.disable_collisions;
        joint.active = !src.disabled;
        if (!ReadVec3(src.local_anchor_a, joint.local_anchor_a) ||
            !ReadVec3(src.local_anchor_b, joint.local_anchor_b) || !Finite(src.min_distance) ||
            !Finite(src.max_distance) || src.min_distance < 0 || src.max_distance < 0 ||
            !Finite(src.spring_p1) || !Finite(src.spring_p2) ||
            src.spring_p1 < 0 || src.spring_p2 < 0) [[unlikely]] {
            return absl::InvalidArgumentError(
                std::format("Invalid parameters for physics distance joint[{}]"_sv, i));
        }
        joint.min_distance = src.min_distance;
        joint.max_distance = src.max_distance;
        joint.spring_p1 = src.spring_p1;
        joint.spring_p2 = src.spring_p2;
    }
    YSM_RETURN_IF_ERROR(ReadSlots(spec, desc));
    YSM_RETURN_IF_ERROR(ReadInitialSlots(spec, desc));
    return desc;
}
}  // namespace ysm::lib::physics_bridge
