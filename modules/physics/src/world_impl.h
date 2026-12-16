#pragma once

#include "asset.h"

#include <Jolt/Physics/Collision/ContactListener.h>
#include <Jolt/Physics/Constraints/DistanceConstraint.h>
#include <Jolt/Physics/Constraints/SixDOFConstraint.h>
#include <Jolt/Physics/PhysicsStepListener.h>
#include <Jolt/Physics/PhysicsSystem.h>

namespace ysm::physics {
// Only objects with bound slots need mutable storage in each world.
template <typename T>
struct Sampled {
    Sampled(const ParameterMap& map, std::span<const T> defaults) : slots(map), definitions(defaults) {
        values.reserve(map.groups.size());
        for (const auto& group : map.groups) values.push_back(defaults[group.index]);
    }

    bool Dynamic(size_t i) const { return !values.empty() && slots.row_by_index[i] >= 0; }
    const T& operator[](size_t i) const { return Dynamic(i) ? values[slots.row_by_index[i]] : definitions[i]; }

    const ParameterMap& slots;
    std::span<const T> definitions;
    std::vector<T> values;
};

struct BodyState {
    float current_scale = 1;
    float animation_scale = 1;
    BodyDisableReason disable_reason = BodyDisableReason::kNone;
    bool rescaled = false;
};

struct ReferenceHistory {
    RigidPose previous;
    JPH::Vec3 velocity = JPH::Vec3::sZero();
    JPH::Vec3 target_velocity = JPH::Vec3::sZero();
    float substep_decay = 1;
};

class ContactCapture final : public JPH::ContactListener {
   public:
    explicit ContactCapture(size_t bodies);
    void Begin();
    DebugContacts Snapshot() const;

    bool sampled = false;

   private:
    void OnContactAdded(const JPH::Body& a, const JPH::Body& b, const JPH::ContactManifold& manifold,
                        JPH::ContactSettings&) override;
    void OnContactPersisted(const JPH::Body& a, const JPH::Body& b, const JPH::ContactManifold& manifold,
                            JPH::ContactSettings&) override;
    void Record(const JPH::Body& a, const JPH::Body& b, const JPH::ContactManifold& manifold);

    size_t row_words_;
    std::vector<uint64_t> observed_, touching_;
};

class PhysicsWorld::Impl final : public JPH::PhysicsStepListener {
   public:
    Impl(std::shared_ptr<const PhysicsAsset> asset, const WorldConfig& config);
    StepResult Process(SampleAction action, const EntityRootTransform& root, double dt,
                       std::span<const float> attributes, std::span<float> output, std::span<const float> parameters);
    DebugSnapshot Snapshot(bool recording) const;

    float GravityFactor(const RigidBodyDesc& desc, const BoneFrame& frame) const;

    void SampleBones(std::span<const float> attributes);
    const BoneFrame& BodyFrame(size_t i) const;
    RigidPose AnimatedBody(size_t i, float scale) const;
    const RigidPose& Reference(size_t i) const;
    bool RescaleBody(size_t i, float scale, bool keep_pivot);
    void ApplyBodyParameters(std::span<const float> parameters);
    void ApplyJointParameters(size_t index, std::span<const float> parameters);
    void ApplyDistanceParameters(size_t index, std::span<const float> parameters);
    StepResult UpdateParts(bool reset, float dt, std::span<const float> parameters);
    bool PrepareStep(float dt, int substeps);
    void OnStep(const JPH::PhysicsStepListenerContext& context) override;
    bool Finish(std::span<const float> attributes, std::span<float> output);

    std::shared_ptr<const PhysicsAsset> owner;
    const PhysicsAsset::Data& asset;
    const AssetLayout& layout{*asset.layout};
    Sampled<RigidBodyDesc> body_values{layout.body_slots, asset.desc.bodies};
    Sampled<JointDesc> joint_values{layout.joint_slots, asset.desc.joints};
    Sampled<DistanceJointDesc> distance_values{layout.distance_slots, asset.desc.distance_joints};
    JPH::PhysicsSystem system;
    std::unique_ptr<ContactCapture> capture;
    // The system owns bodies and constraints; these views also preserve asset indices.
    JPH::Array<JPH::Body*> bodies;
    JPH::Array<JPH::Ref<JPH::SixDOFConstraint>> joints;
    JPH::Array<JPH::Ref<JPH::DistanceConstraint>> distance_joints;
    JPH::Array<BodyState> body_states;
    JPH::Array<std::array<JPH::Vec3, 2>> native_points;
    JPH::Array<std::array<JPH::Vec3, 2>> distance_native_points;
    JPH::Array<BoneFrame> frames;
    JPH::Array<RigidPose> finals;
    JPH::Array<ReferenceHistory> history;
    JPH::Array<uint16_t> followers;
    JPH::Array<float> staged;
    std::array<double, 3> origin{};
    BoneFrame root;
    JPH::Vec3 against_gravity;
    InputDiagnostic last_invalid_input{};
};
}  // namespace ysm::physics
