#pragma once

#include "pose.h"

#include <Jolt/Jolt.h>
#include <Jolt/Physics/Collision/GroupFilterTable.h>
#include <Jolt/Physics/Collision/Shape/Shape.h>

namespace ysm::physics {
struct PhysicsAsset::Data {
    explicit Data(AssetDesc admitted);

    AssetDesc desc;
    JPH::Array<JPH::ShapeRefC> shapes;
    JPH::Array<JPH::Vec3> base_inverse_inertia;
    JPH::Ref<JPH::GroupFilterTable> filter;
    std::vector<uint16_t> dynamic_bones;
    std::vector<int32_t> dynamic_body_by_bone;
    std::vector<bool> dynamic_lineage;
    std::vector<int32_t> hard_limit_children;
    std::vector<uint16_t> pose_bones, writeback_bones;
};
}  // namespace ysm::physics
