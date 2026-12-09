#pragma once

#include "world_impl.h"

namespace ysm::physics {
struct WorldAccess {
    static JPH::PhysicsSystem& System(PhysicsWorld& world) { return world.impl_->system; }
    static JPH::Body& BodyAt(PhysicsWorld& world, size_t i) { return *world.impl_->bodies[i]; }
    static JPH::SixDOFConstraint& JointAt(PhysicsWorld& world, size_t i) { return *world.impl_->joints[i]; }
    static bool Finish(PhysicsWorld& world, std::span<float> output) { return world.impl_->Finish(output); }
    static bool SampleAndUpdateParts(PhysicsWorld& world, std::span<const float> attributes) {
        auto& impl = *world.impl_;
        if (!impl.ValidateBoneScales(attributes)) return false;
        impl.SampleBones(attributes);
        return impl.UpdateParts(false);
    }
};
}  // namespace ysm::physics
