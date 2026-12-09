#pragma once

#include "asset.h"

#include <Jolt/Core/JobSystemSingleThreaded.h>
#include <Jolt/Physics/Collision/ContactListener.h>
#include <Jolt/Physics/Constraints/DistanceConstraint.h>
#include <Jolt/Physics/Constraints/SixDOFConstraint.h>
#include <Jolt/Physics/PhysicsStepListener.h>
#include <Jolt/Physics/PhysicsSystem.h>

namespace ysm::physics {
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

struct PhysicsWorld::Impl final : JPH::PhysicsStepListener {
    Impl(std::shared_ptr<const PhysicsAsset> asset, const WorldConfig& config);
    StepResult Process(SampleAction action, const EntityRootTransform& root, double dt,
                       std::span<const float> attributes, std::span<float> output);
    DebugSnapshot Snapshot() const;

    bool ValidateBoneScales(std::span<const float> attributes);
    void SampleBones(std::span<const float> attributes);
    const BoneFrame& BodyFrame(size_t i) const;
    RigidPose AnimatedBody(size_t i, float scale) const;
    const RigidPose& Reference(size_t i) const;
    bool RescaleBody(size_t i, float scale, bool keep_pivot);
    bool UpdateParts(bool reset);
    bool PrepareStep(float dt, int substeps);
    void OnStep(const JPH::PhysicsStepListenerContext& context) override;
    bool Finish(std::span<float> output);

    std::shared_ptr<const PhysicsAsset> owner;
    const PhysicsAsset::Data& asset;
    JPH::JobSystemSingleThreaded jobs{JPH::cMaxPhysicsJobs};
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
