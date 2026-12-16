#pragma once

#include <Jolt/Jolt.h>
#include <Jolt/Physics/Constraints/DistanceConstraint.h>
#include <Jolt/Physics/Constraints/SixDOFConstraint.h>

#include "physics/physics.h"

namespace ysm::physics {
struct RigidPose;
JPH::Ref<JPH::SixDOFConstraint> CreateJoint(const JointDesc& joint, JPH::Body& a, JPH::Body& b);
JPH::Ref<JPH::DistanceConstraint> CreateDistanceJoint(const DistanceJointDesc& joint, JPH::Body& a, JPH::Body& b);
void UpdateJointDrives(JPH::SixDOFConstraint& constraint, const JointDesc& joint);
void UpdateDistanceSpring(JPH::DistanceConstraint& constraint, const DistanceJointDesc& joint);

RigidPose AnimationJointTarget(const JointDesc& joint, const RigidPose& animated_body_a,
                               const RigidPose& animated_body_b,
                               const std::array<JPH::Vec3, 2>& native_points);
}  // namespace ysm::physics
