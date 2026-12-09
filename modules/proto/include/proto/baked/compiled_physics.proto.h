#pragma once
#include <cstdint>
#include <optional>
#include <vector>
#include <ylt/struct_pb.hpp>

namespace ysm::proto::baked::physics {

struct CompiledVec3 : public iguana::base_impl<CompiledVec3> {
    float x = 0;
    float y = 0;
    float z = 0;
};
YLT_REFL(CompiledVec3, x, y, z);

struct CompiledQuat : public iguana::base_impl<CompiledQuat> {
    float x = 0;
    float y = 0;
    float z = 0;
    float w = 0;
};
YLT_REFL(CompiledQuat, x, y, z, w);

struct CompiledBone : public iguana::base_impl<CompiledBone> {
    std::optional<uint32_t> parent_index;
    CompiledVec3 geom_pivot_px{};
    CompiledVec3 bind_pos_m{};
    CompiledQuat bind_rot_quat{};
    bool requires_uniform_scale = false;
};
YLT_REFL(CompiledBone, parent_index, geom_pivot_px, bind_pos_m, bind_rot_quat, requires_uniform_scale);

struct CompiledRigidBody : public iguana::base_impl<CompiledRigidBody> {
    std::optional<uint32_t> bone_index;
    std::optional<uint32_t> immobile_ref_bone_index;
    uint32_t mode = 0;
    uint32_t shape_type = 0;
    uint32_t collision_group = 0;
    uint32_t non_collision_mask = 0;
    uint32_t non_collision_set = 0;
    CompiledVec3 shape_params{};
    CompiledVec3 local_pos{};
    CompiledQuat local_rot{};
    float mass = 0;
    float linear_decay_rate = 0;
    float angular_decay_rate = 0;
    float restitution = 0;
    float friction = 0;
    float gravity_scale = 0;
    float gravity_falloff = 0;
    float immobile = 0;
    bool disable_when_hidden = false;
};
YLT_REFL(CompiledRigidBody, bone_index, immobile_ref_bone_index, mode, shape_type, collision_group, non_collision_mask,
         non_collision_set, shape_params, local_pos, local_rot, mass, linear_decay_rate, angular_decay_rate,
         restitution, friction, gravity_scale, gravity_falloff, immobile, disable_when_hidden);

struct CompiledJoint : public iguana::base_impl<CompiledJoint> {
    uint32_t body_a = 0;
    uint32_t body_b = 0;
    uint32_t rot_limit_type = 0;
    uint32_t spring_mode = 0;
    uint32_t target_pose = 0;
    bool disable_collisions = false;
    CompiledVec3 local_anchor_a{};
    CompiledVec3 local_anchor_b{};
    CompiledQuat local_frame_a{};
    CompiledQuat local_frame_b{};
    CompiledVec3 trans_min{};
    CompiledVec3 trans_max{};
    std::vector<float> rot_limit;
    CompiledVec3 lin_spring_p1{};
    CompiledVec3 lin_spring_p2{};
    CompiledVec3 ang_spring_p1{};
    CompiledVec3 ang_spring_p2{};
};
YLT_REFL(CompiledJoint, body_a, body_b, rot_limit_type, spring_mode, target_pose, disable_collisions, local_anchor_a,
         local_anchor_b, local_frame_a, local_frame_b, trans_min, trans_max, rot_limit, lin_spring_p1, lin_spring_p2,
         ang_spring_p1, ang_spring_p2);

struct CompiledDistanceJoint : public iguana::base_impl<CompiledDistanceJoint> {
    uint32_t body_a = 0;
    uint32_t body_b = 0;
    uint32_t spring_mode = 0;
    bool disable_collisions = false;
    CompiledVec3 local_anchor_a{};
    CompiledVec3 local_anchor_b{};
    float min_distance = 0;
    float max_distance = 0;
    float spring_p1 = 0;
    float spring_p2 = 0;
};
YLT_REFL(CompiledDistanceJoint, body_a, body_b, spring_mode, disable_collisions, local_anchor_a, local_anchor_b,
         min_distance, max_distance, spring_p1, spring_p2);

struct CompiledPhysicsSpec : public iguana::base_impl<CompiledPhysicsSpec> {
    uint32_t dynamic_bone_count = 0;
    CompiledVec3 gravity{};
    std::vector<CompiledBone> bones;
    std::vector<CompiledRigidBody> bodies;
    std::vector<CompiledJoint> joints;
    std::vector<CompiledDistanceJoint> distance_joints;
};
YLT_REFL(CompiledPhysicsSpec, dynamic_bone_count, gravity, bones, bodies, joints, distance_joints);

}  // namespace ysm::proto::baked::physics
