#pragma once

#include "pose.h"

#include <Jolt/Jolt.h>
#include <Jolt/Physics/Body/MassProperties.h>
#include <Jolt/Physics/Collision/GroupFilterTable.h>
#include <Jolt/Physics/Collision/Shape/Shape.h>

namespace ysm::physics {
struct ParameterGroup {
    uint16_t index;
    std::vector<size_t> sources;
};

struct ParameterMap {
    void Bind(size_t count, uint16_t index, size_t source);

    std::vector<int32_t> row_by_index;
    std::vector<ParameterGroup> groups;
};

struct BoneFrame {
    RigidPose pose;
    JPH::Mat44 linear = JPH::Mat44::sIdentity();
    JPH::Vec3 local_pos;
    JPH::Quat local_rot;
    float scale = 1;
    float min_scale = 1;
    float max_scale = 1;
    bool zero_scale = false;
    bool uniform_scale = true;
    bool negative_scale = false;
    int32_t negative_source = -1;
    int32_t nonuniform_source = -1;
    int32_t range_source = -1;
    bool hidden = false;
    bool hides_children = false;
};

struct AssetLayout {
    explicit AssetLayout(AssetDesc& admitted);

    InputDiagnostic ValidateInput(std::span<const RigidBodyDesc> bodies, const EntityRootTransform& sample,
                                  double dt, std::span<const float> attributes, std::span<BoneFrame> frames) const;

    std::vector<BoneBindDesc> bones;
    std::vector<ParameterSlot> slots;
    std::vector<size_t> gravity_slots;
    ParameterMap body_slots, joint_slots, distance_slots;
    std::vector<bool> follows;
    JPH::Ref<JPH::GroupFilterTable> filter;
    std::vector<uint16_t> dynamic_bones;
    std::vector<int32_t> dynamic_body_by_bone;
    std::vector<bool> dynamic_lineage;
    std::vector<int32_t> hard_limit_children;
    std::vector<uint16_t> pose_bones, writeback_bones;
};

struct PhysicsAsset::Data {
    explicit Data(AssetDesc admitted);
    void BuildShape(size_t i);
    void FinishMass(size_t i);

    std::shared_ptr<const AssetLayout> layout;
    struct {
        Float3 gravity;
        std::vector<RigidBodyDesc> bodies;
        std::vector<JointDesc> joints;
        std::vector<DistanceJointDesc> distance_joints;
    } desc;
    JPH::Array<JPH::ShapeRefC> shapes;
    JPH::Array<JPH::MassProperties> mass_properties;
    JPH::Array<JPH::Vec3> base_inverse_inertia;
};
}  // namespace ysm::physics
