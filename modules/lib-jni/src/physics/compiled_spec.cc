#include "compiled_spec.h"

#include <cmath>
#include <exception>
#include <string_view>

#include "proto/baked/compiled_physics.proto.h"

namespace ysm::lib::physics_bridge {
namespace {
namespace pb = ysm::proto::baked::physics;

bool Finite(float value) { return std::isfinite(value); }

bool ReadVec3(const pb::CompiledVec3& src, physics::Float3& dst) {
    if (!Finite(src.x) || !Finite(src.y) || !Finite(src.z)) return false;
    dst = {src.x, src.y, src.z};
    return true;
}

bool ReadQuat(const pb::CompiledQuat& src, physics::Quaternion& dst) {
    if (!Finite(src.x) || !Finite(src.y) || !Finite(src.z) || !Finite(src.w)) return false;
    if (src.x == 0 && src.y == 0 && src.z == 0 && src.w == 0) return false;
    dst = {src.x, src.y, src.z, src.w};
    return true;
}
}  // namespace

absl::StatusOr<physics::AssetDesc> DecodeCompiledSpec(BufferViewR bytes, size_t dynamic_count) {
    pb::CompiledPhysicsSpec spec;
    try {
        spec.from_pb(std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()));
    } catch (const std::exception& error) {
        return absl::InvalidArgumentError(error.what());
    }

    const size_t bones = spec.bones.size();
    const size_t bodies = spec.bodies.size();
    const size_t joints = spec.joints.size();
    const size_t distance_joints = spec.distance_joints.size();
    if (spec.dynamic_bone_count != dynamic_count || dynamic_count > bones || bones > 65536 || bodies > 512 ||
        joints + distance_joints > 1024)
        return absl::InvalidArgumentError("Invalid physics descriptor counts");

    physics::AssetDesc desc;
    if (!ReadVec3(spec.gravity, desc.gravity))
        return absl::InvalidArgumentError("Invalid physics gravity");

    desc.bones.resize(bones);
    for (size_t i = 0; i < bones; ++i) {
        const auto& src = spec.bones[i];
        auto& bone = desc.bones[i];
        if (src.parent_index.has_value()) {
            if (*src.parent_index >= i)
                return absl::InvalidArgumentError("Invalid physics parent index");
            bone.parent_index = static_cast<int32_t>(*src.parent_index);
        } else {
            bone.parent_index = -1;
        }
        if (!ReadVec3(src.geom_pivot_px, bone.geom_pivot_px) || !ReadVec3(src.bind_pos_m, bone.bind_pos_m) ||
            !ReadQuat(src.bind_rot_quat, bone.bind_rot_quat))
            return absl::InvalidArgumentError("Invalid physics bone transform");
        bone.requires_uniform_scale = src.requires_uniform_scale;
    }

    desc.bodies.resize(bodies);
    for (size_t i = 0; i < bodies; ++i) {
        const auto& src = spec.bodies[i];
        auto& body = desc.bodies[i];
        if (src.bone_index.has_value()) {
            if (*src.bone_index >= bones)
                return absl::InvalidArgumentError("Invalid physics body bone index");
            body.bone_index = static_cast<int32_t>(*src.bone_index);
        } else {
            body.bone_index = -1;
        }
        if (src.immobile_ref_bone_index.has_value()) {
            if (*src.immobile_ref_bone_index >= bones)
                return absl::InvalidArgumentError("Invalid physics immobile reference bone index");
            body.immobile_ref_bone_index = static_cast<int32_t>(*src.immobile_ref_bone_index);
        } else {
            body.immobile_ref_bone_index = -1;
        }
        if (src.mode > static_cast<uint32_t>(physics::BodyMode::kPhysicsBone) ||
            src.shape_type > static_cast<uint32_t>(physics::ShapeType::kCapsule) ||
            src.collision_group >= 16 || src.non_collision_mask > 0xffffu || src.non_collision_set > 0xffffu)
            return absl::InvalidArgumentError("Invalid physics body tag");
        body.mode = static_cast<physics::BodyMode>(src.mode);
        body.shape_type = static_cast<physics::ShapeType>(src.shape_type);
        body.collision_group = static_cast<uint8_t>(src.collision_group);
        body.non_collision_mask = static_cast<uint16_t>(src.non_collision_mask);
        body.non_collision_set = static_cast<uint16_t>(src.non_collision_set);
        if (!ReadVec3(src.shape_params, body.shape_params) || !ReadVec3(src.local_pos, body.local_pos) ||
            !ReadQuat(src.local_rot, body.local_rot) || !Finite(src.mass) || !Finite(src.linear_decay_rate) ||
            !Finite(src.angular_decay_rate) || !Finite(src.restitution) || !Finite(src.friction) ||
            !Finite(src.gravity_scale) || !Finite(src.gravity_falloff) || !Finite(src.immobile) ||
            (body.mode != physics::BodyMode::kBone && !(src.mass > 0)))
            return absl::InvalidArgumentError("Invalid physics body parameters");
        const bool valid_shape = [&] {
            switch (body.shape_type) {
                case physics::ShapeType::kNone: return true;
                case physics::ShapeType::kSphere: return body.shape_params[0] > 0;
                case physics::ShapeType::kBox:
                    return body.shape_params[0] > 0 && body.shape_params[1] > 0 && body.shape_params[2] > 0;
                case physics::ShapeType::kCapsule: return body.shape_params[0] > 0 && body.shape_params[1] >= 0;
            }
            return false;
        }();
        if (!valid_shape) return absl::InvalidArgumentError("Invalid physics shape parameters");
        body.mass = src.mass;
        body.linear_decay_rate = src.linear_decay_rate;
        body.angular_decay_rate = src.angular_decay_rate;
        body.restitution = src.restitution;
        body.friction = src.friction;
        body.gravity_scale = src.gravity_scale;
        body.gravity_falloff = src.gravity_falloff;
        body.immobile = src.immobile;
        body.disable_when_hidden = src.disable_when_hidden;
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
            src.rot_limit.size() != 6)
            return absl::InvalidArgumentError("Invalid physics joint reference or tag");
        joint.body_a = static_cast<uint16_t>(src.body_a);
        joint.body_b = static_cast<uint16_t>(src.body_b);
        joint.rot_limit_type = static_cast<physics::RotationLimit>(src.rot_limit_type);
        joint.spring_mode = static_cast<physics::SpringMode>(src.spring_mode);
        joint.target_pose = static_cast<physics::TargetPose>(src.target_pose);
        joint.disable_collisions = src.disable_collisions;
        if (!ReadVec3(src.local_anchor_a, joint.local_anchor_a) ||
            !ReadVec3(src.local_anchor_b, joint.local_anchor_b) ||
            !ReadQuat(src.local_frame_a, joint.local_frame_a) ||
            !ReadQuat(src.local_frame_b, joint.local_frame_b) ||
            !ReadVec3(src.trans_min, joint.trans_min) || !ReadVec3(src.trans_max, joint.trans_max) ||
            !ReadVec3(src.lin_spring_p1, joint.lin_spring_p1) || !ReadVec3(src.lin_spring_p2, joint.lin_spring_p2) ||
            !ReadVec3(src.ang_spring_p1, joint.ang_spring_p1) || !ReadVec3(src.ang_spring_p2, joint.ang_spring_p2))
            return absl::InvalidArgumentError("Invalid physics joint parameters");
        for (size_t k = 0; k < 6; ++k) {
            if (!Finite(src.rot_limit[k]))
                return absl::InvalidArgumentError("Invalid physics joint rotation limit");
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
            src.spring_mode > static_cast<uint32_t>(physics::SpringMode::kFrequency))
            return absl::InvalidArgumentError("Invalid physics distance joint reference or tag");
        joint.body_a = static_cast<uint16_t>(src.body_a);
        joint.body_b = static_cast<uint16_t>(src.body_b);
        joint.spring_mode = static_cast<physics::SpringMode>(src.spring_mode);
        joint.disable_collisions = src.disable_collisions;
        if (!ReadVec3(src.local_anchor_a, joint.local_anchor_a) ||
            !ReadVec3(src.local_anchor_b, joint.local_anchor_b) ||
            !Finite(src.min_distance) || !Finite(src.max_distance) || src.min_distance < 0 ||
            src.min_distance > src.max_distance || !Finite(src.spring_p1) || !Finite(src.spring_p2) ||
            src.spring_p1 < 0 || src.spring_p2 < 0)
            return absl::InvalidArgumentError("Invalid physics distance joint parameters");
        joint.min_distance = src.min_distance;
        joint.max_distance = src.max_distance;
        joint.spring_p1 = src.spring_p1;
        joint.spring_p2 = src.spring_p2;
    }
    return desc;
}
}  // namespace ysm::lib::physics_bridge
