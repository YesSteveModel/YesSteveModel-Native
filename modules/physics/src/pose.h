#pragma once

#include "physics/physics.h"

#include <Jolt/Jolt.h>
#include <Jolt/Math/Quat.h>

namespace ysm::physics {
inline JPH::Vec3 ToVec(const Float3& v) { return {v[0], v[1], v[2]}; }
inline JPH::Quat ToQuat(const Quaternion& q) { return {q[0], q[1], q[2], q[3]}; }
inline Float3 ToArray(JPH::Vec3Arg v) { return {v.GetX(), v.GetY(), v.GetZ()}; }
inline Quaternion ToArray(JPH::QuatArg q) { return {q.GetX(), q.GetY(), q.GetZ(), q.GetW()}; }

struct RigidPose {
    JPH::Vec3 pos = JPH::Vec3::sZero();
    JPH::Quat rot = JPH::Quat::sIdentity();
};
}  // namespace ysm::physics
