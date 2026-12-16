#pragma once

#include "world_impl.h"

namespace ysm::physics {
struct WorldAccess {
    static JPH::PhysicsSystem& System(PhysicsWorld& world) { return world.Pimpl().system; }
    static JPH::Body& BodyAt(PhysicsWorld& world, size_t i) { return *world.Pimpl().bodies[i]; }
    static JPH::SixDOFConstraint& JointAt(PhysicsWorld& world, size_t i) { return *world.Pimpl().joints[i]; }
    static bool Finish(PhysicsWorld& world, std::span<const float> attributes, std::span<float> output) {
        return world.Pimpl().Finish(attributes, output);
    }
    static bool SampleAndUpdateParts(PhysicsWorld& world, std::span<const float> attributes) {
        auto& impl = world.Pimpl();
        const auto input = impl.layout.ValidateInput(impl.asset.desc.bodies, {}, 0, attributes, impl.frames);
        if (input.reason != InvalidInputReason::kNone) return false;
        impl.SampleBones(attributes);
        return impl.UpdateParts(false, 1.f / 60, {}) == StepResult::kOk;
    }
};
}  // namespace ysm::physics
