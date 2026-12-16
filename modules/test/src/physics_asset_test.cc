#include "physics_test_access.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>

#include <gtest/gtest.h>

namespace ysm::physics {
namespace {
using enum InitialField;

AssetDesc Spheres(size_t count) {
    InitializePhysics();
    AssetDesc desc;
    desc.gravity = {};
    desc.bones.resize(count);
    desc.bodies.resize(count);
    for (size_t i = 0; i < count; ++i) {
        desc.bones[i].requires_uniform_scale = true;
        auto& body = desc.bodies[i];
        body.bone_index = static_cast<int32_t>(i);
        body.non_collision_mask = 0xffff;
        body.shape_params[0] = .05f;
    }
    return desc;
}

std::vector<float> Pose(size_t count, float scale = 1) {
    std::vector<float> result(count * kBoneAttributeFloats);
    for (size_t i = 0; i < count; ++i) std::fill_n(&result[i * kBoneAttributeFloats + 6], 3, scale);
    return result;
}

TEST(PhysicsAssetTest, HoldAndPendingTemplateGiveTheSameFirstInvalidBone) {
    auto desc = Spheres(2);
    desc.bones[1].parent_index = 0;
    desc.bones.emplace_back();
    desc.bodies[0].mode = BodyMode::kBone;
    desc.bodies[1].shape_params[0] = 0;
    desc.initial_slots = {{kShapeParameter, 1}};
    PhysicsTemplate pending(std::move(desc));
    PhysicsWorld world(pending.Resolve(std::array{.025f}));
    using enum InvalidInputReason;
    const auto verify = [&](InputDiagnostic expected, const std::vector<float>& pose,
                            EntityRootTransform root = {}, double dt = 0) {
        const auto waiting = pending.ValidateInput(root, dt, pose);
        EXPECT_EQ(waiting.reason, expected.reason);
        EXPECT_EQ(waiting.bone_index, expected.bone_index);
        EXPECT_EQ(world.Process(SampleAction::kHold, root, dt, pose, {}),
                  expected.reason == kNone ? StepResult::kSkipped : StepResult::kInvalidInput);
        EXPECT_EQ(world.LastInvalidInput().reason, expected.reason);
        EXPECT_EQ(world.LastInvalidInput().bone_index, expected.bone_index);
    };

    auto pose = Pose(3);
    pose[7] = -1;
    verify({kNegativeScale, 0}, pose);
    pose[7] = 2;
    verify({kNonUniformScale, 0}, pose);
    pose[20] = 101;
    verify({kScaleOutOfRange, 1}, pose);
    pose[6] = 0;
    verify({}, pose);
    pose.back() = std::numeric_limits<float>::infinity();
    verify({kNonFiniteAttribute, 2}, pose);
    EntityRootTransform root;
    root.rotation[3] = std::numeric_limits<float>::quiet_NaN();
    verify({kNonFiniteRoot}, pose, root);
    verify({kNonFiniteDt}, pose, root, std::numeric_limits<double>::infinity());
    verify({}, Pose(3));
}

TEST(PhysicsAssetTest, ChangedCentersKeepBothJointKindsAnchoredToThePivot) {
    auto desc = Spheres(2);
    auto& collider = desc.bodies[0];
    collider.mode = BodyMode::kBone;
    collider.local_pos[1] = .04f;
    constexpr float kHalfRootTwo = .70710678f;
    collider.local_rot = {0, 0, kHalfRootTwo, kHalfRootTwo};
    auto& joint = desc.joints.emplace_back();
    joint.body_b = 1;
    // The collider's local X points along +Y. Its local -Y points along +X.
    joint.local_anchor_a = {0, -.3f, 0};
    joint.local_anchor_b = {.3f, 0, 0};
    joint.local_frame_a = {0, 0, -kHalfRootTwo, kHalfRootTwo};
    auto& distance = desc.distance_joints.emplace_back();
    distance.body_a = 1;
    distance.local_anchor_a = {.05f, 0, 0};
    distance.local_anchor_b = {.2f, 0, 0};
    distance.max_distance = .5f;
    desc.initial_slots = {{kRotationLimit, 0, 5}, {kLocalPosition, 0, 0}, {kRotationLimit, 0, 4}};
    desc.slots = {{ParameterField::kMinDistance, 0}};
    PhysicsTemplate pending(std::move(desc));
    for (const float x : {.1f, -.05f}) {
        PhysicsWorld world(pending.Resolve(std::array{.33f, x, -.12f}));
        world.SetDebugContactCapture(true);
        std::array<float, 7> delta{};
        for (const float scale : {1.f, 2.f, 1.f}) {
            ASSERT_EQ(world.Process(SampleAction::kReset, {}, 0, Pose(2, scale), delta, std::array{.1f}),
                      StepResult::kReset);
            const auto snapshot = world.ReadDebugSnapshot();
            EXPECT_NEAR(snapshot.bodies[0].position[0], scale * x, 1e-6f);
            EXPECT_NEAR(snapshot.bodies[0].position[1], scale * .04f, 1e-6f);
            const auto& angular = snapshot.joints[0];
            EXPECT_NEAR(angular.anchor_a[0], scale * .3f, 1e-6f);
            EXPECT_NEAR(angular.anchor_a[1], 0, 1e-6f);
            EXPECT_NEAR(angular.anchor_b[0], scale * .3f, 1e-6f);
            EXPECT_EQ(angular.rot_limit[4], -.12f);
            EXPECT_EQ(angular.rot_limit[5], .33f);
            const auto& link = snapshot.distance_joints[0];
            EXPECT_NEAR(link.anchor_a[0], scale * .05f, 1e-6f);
            EXPECT_NEAR(link.anchor_b[0], 0, 1e-6f);
            EXPECT_NEAR(link.anchor_b[1], scale * .2f, 1e-6f);
            EXPECT_NEAR(link.min_distance, scale * .1f, 1e-6f);
            EXPECT_NEAR(link.max_distance, scale * .5f, 1e-6f);
        }
    }
}

TEST(PhysicsAssetTest, InstalledDimensionsAndMassSetRealContactAndOffCenterResponse) {
    for (auto type : {ShapeType::kSphere, ShapeType::kBox, ShapeType::kCapsule}) {
        auto desc = Spheres(2);
        auto& body = desc.bodies[0];
        auto& probe = desc.bodies[1];
        probe.non_collision_mask = body.non_collision_mask = 0;
        probe.mode = BodyMode::kBone;
        probe.shape_params[0] = .03f;
        probe.local_pos[0] = .085f;
        body.shape_type = type;
        body.shape_params = {0, type == ShapeType::kSphere ? 0.f : .04f, type == ShapeType::kBox ? .03f : 0.f};
        body.mass = 0;
        desc.initial_slots = {{kMass, 0}, {kShapeParameter, 0}};
        PhysicsTemplate pending(desc);
        desc.initial_slots.clear();
        for (float width : {.02f, .065f}) {
            SCOPED_TRACE(testing::Message() << "shape=" << static_cast<int>(type) << " width=" << width);
            float previous_spin = 0;
            for (float mass : {.1f, .2f}) {
                body.mass = mass;
                body.shape_params[0] = width;
                PhysicsWorld fixed(std::make_shared<PhysicsAsset>(desc));
                PhysicsWorld resolved(pending.Resolve(std::array{mass, width}));
                std::array<float, 7> delta{};
                for (auto* world : {&fixed, &resolved}) world->SetDebugContactCapture(true);
                for (float s : {1.f, 2.f, 1.f}) {
                    const auto pose = Pose(2, s);
                    for (auto* world : {&fixed, &resolved}) {
                        ASSERT_EQ(world->Process(SampleAction::kReset, {}, 0, pose, delta), StepResult::kReset);
                        ASSERT_EQ(world->Process(SampleAction::kAdvance, {}, .016, pose, delta), StepResult::kOk);
                        const auto snapshot = world->ReadDebugSnapshot();
                        ASSERT_TRUE(snapshot.contacts->sampled);
                        // The probe starts .035 m clear or .010 m inside at unit scale.
                        const bool overlaps = width + .03f > .085f;
                        EXPECT_EQ((snapshot.contacts->touching[0] & 2) != 0, overlaps);
                        EXPECT_EQ(snapshot.bodies[0].position[0] < 0, overlaps);
                        EXPECT_NEAR(snapshot.bodies[0].shape_params[0], width * s, 1e-6f);
                    }
                    EXPECT_NEAR(WorldAccess::BodyAt(resolved, 0).GetPosition().GetX(),
                                WorldAccess::BodyAt(fixed, 0).GetPosition().GetX(), 1e-6f);
                }
                for (auto* world : {&fixed, &resolved}) {
                    ASSERT_EQ(world->Process(SampleAction::kReset, {}, 0, Pose(2), delta), StepResult::kReset);
                    auto& moving = WorldAccess::BodyAt(*world, 0);
                    moving.AddImpulse({0, .01f, 0}, {.01f, 0, 0});
                    EXPECT_NEAR(moving.GetLinearVelocity().GetY(), .01f / mass, 1e-6f);
                }
                const auto spin = WorldAccess::BodyAt(resolved, 0).GetAngularVelocity().GetZ();
                EXPECT_GT(spin, 0);
                EXPECT_NEAR(spin, WorldAccess::BodyAt(fixed, 0).GetAngularVelocity().GetZ(), 1e-6f);
                if (previous_spin > 0) EXPECT_NEAR(2 * spin, previous_spin, 1e-6f);
                previous_spin = spin;
            }
        }
    }
}

TEST(PhysicsAssetTest, LoadUsesDeclaredAxesAtCreationRescaleAndReactivation) {
    auto desc = Spheres(3);
    desc.bodies[0].shape_type = ShapeType::kCapsule;
    desc.bodies[2].shape_type = ShapeType::kBox;
    desc.bodies[2].shape_params = {.06f, .1f, 0};
    for (size_t i : {0, 1}) {
        desc.bodies[i].additional_inertia = .002f;
        desc.bodies[i].mass = .1f;
    }
    desc.initial_slots = {{kShapeParameter, 0, 1}, {kShapeParameter, 2, 2}, {kMass, 2},
                          {kShapeParameter, 0}, {kMass, 1}};
    desc.bodies[0].shape_params[0] = 0;
    desc.bodies[1].mass = desc.bodies[2].mass = 0;
    PhysicsTemplate pending(desc);
    auto installed = pending.Resolve(std::array{0.f, .03f, .25f, .05f, .1f});
    desc.initial_slots.clear();
    desc.bodies[0].shape_params[0] = .05f;
    desc.bodies[1].mass = .1f;
    desc.bodies[2].mass = .25f;
    desc.bodies[2].shape_params[2] = .03f;
    for (const auto& asset : {installed, std::make_shared<const PhysicsAsset>(std::move(desc))}) {
        PhysicsWorld world(asset);
        const auto check = [&](float scale) {
            constexpr float base = .4f * .1f * .05f * .05f;
            constexpr float box_y = .25f * (.06f * .06f + .03f * .03f) / 3.f;
            constexpr std::array expected{
                Float3{base + .002f, base + .0005f, base + .002f},
                Float3{base + .002f, base + .002f, base + .002f},
            };
            for (size_t i = 0; i < 3; ++i) {
                auto& body = WorldAccess::BodyAt(world, i);
                body.SetAngularVelocity(JPH::Vec3::sZero());
                constexpr float impulse = 1e-4f;
                body.AddAngularImpulse(JPH::Vec3::sReplicate(impulse));
                for (size_t axis = 0; axis < 3; ++axis) {
                    if (i == 2 && axis != 1) continue;
                    const auto inertia = i == 2 ? box_y : expected[i][axis];
                    EXPECT_NEAR(body.GetAngularVelocity()[axis], impulse / (inertia * scale * scale), 1e-6f);
                }
            }
        };
        check(1);
        std::array<float, 3 * kBoneDeltaFloats> delta{};
        for (const float s : {1.f, 2.f, 0.f, 1.f}) {
            ASSERT_EQ(world.Process(SampleAction::kReset, {}, 0, Pose(3, s), delta), StepResult::kReset);
            if (s > 0) check(s);
        }
    }
}

TEST(PhysicsAssetTest, BakedSlotsAndSharingSurviveOutOfOrderRelease) {
    auto desc = Spheres(3);
    desc.bones[1].geom_pivot_px[0] = 16;
    desc.bones[1].bind_pos_m[0] = 1;
    desc.bodies[0].bone_index = 2;
    desc.bodies[0].immobile_ref_bone_index = 1;
    desc.bodies[1].bone_index = -1;
    desc.bodies[2].bone_index = 0;
    desc.initial_slots = {{kMass, 2}, {kShapeParameter, 0}};
    desc.bodies[2].mass = desc.bodies[0].shape_params[0] = 0;
    auto pending = std::make_unique<PhysicsTemplate>(desc);
    desc.initial_slots.clear();
    desc.bodies[0].shape_params[0] = .08f;
    desc.bodies[2].mass = .2f;
    PhysicsAsset fixed(std::move(desc));
    const auto verify = [](const auto& source) {
        ASSERT_EQ(source.BoneCount(), 3);
        EXPECT_EQ(source.Bones()[1].geom_pivot_px[0], 16);
        ASSERT_EQ(source.Bodies().size(), 3);
        EXPECT_EQ(source.Bodies()[0].immobile_ref_bone_index, 1);
        EXPECT_EQ(source.Bodies()[1].bone_index, -1);
        ASSERT_EQ(source.DynamicBoneIndices().size(), 2);
        EXPECT_EQ(source.DynamicBoneIndices()[0], 0);
        EXPECT_EQ(source.DynamicBoneIndices()[1], 2);
    };
    auto first = pending->Resolve(std::array{.2f, .08f});
    auto second = pending->Resolve(std::array{.4f, .03f});
    verify(*pending);
    verify(fixed);
    EXPECT_EQ(first->Bones().data(), pending->Bones().data());
    EXPECT_EQ(second->Bones().data(), pending->Bones().data());
    pending.reset();
    verify(*first);
    verify(*second);
    std::weak_ptr<const PhysicsAsset> owner = first;
    PhysicsWorld other(std::move(second));
    {
        PhysicsWorld a(first), b(std::move(first));
        auto& shared = WorldAccess::BodyAt(a, 2);
        auto& independent = WorldAccess::BodyAt(other, 2);
        EXPECT_EQ(shared.GetCollisionGroup().GetGroupFilter(), independent.GetCollisionGroup().GetGroupFilter());
        EXPECT_EQ(shared.GetShape(), independent.GetShape());
        EXPECT_NE(WorldAccess::BodyAt(a, 0).GetShape(), WorldAccess::BodyAt(other, 0).GetShape());
        EXPECT_EQ(WorldAccess::BodyAt(a, 0).GetShape(), WorldAccess::BodyAt(b, 0).GetShape());
        shared.AddImpulse({.1f, 0, 0});
        independent.AddImpulse({.1f, 0, 0});
        EXPECT_NEAR(shared.GetLinearVelocity().GetX(), .5f, 1e-6f);
        EXPECT_NEAR(independent.GetLinearVelocity().GetX(), .25f, 1e-6f);
        EXPECT_EQ(WorldAccess::BodyAt(b, 2).GetLinearVelocity().GetX(), 0);
        EXPECT_FALSE(owner.expired());
    }
    EXPECT_TRUE(owner.expired());
    std::array<float, 2 * kBoneDeltaFloats> delta{};
    ASSERT_EQ(other.Process(SampleAction::kReset, {}, 0, Pose(3), delta), StepResult::kReset);
    WorldAccess::BodyAt(other, 0).SetLinearVelocity({1, 0, 0});
    ASSERT_EQ(other.Process(SampleAction::kAdvance, {}, .01, Pose(3), delta), StepResult::kOk);
    EXPECT_NEAR(delta[0], 0, 1e-6f);
    EXPECT_NEAR(delta[kBoneDeltaFloats], .01f, 1e-6f);
}

TEST(PhysicsAssetTest, UniqueParentIndicesAreKnownBeforeTheFirstSample) {
    auto desc = Spheres(3);
    desc.bodies[0].mode = BodyMode::kBone;
    desc.bones[1].parent_index = 0;
    desc.bones[2].parent_index = 1;
    desc.joints.resize(3);
    desc.joints[0].body_a = 1;
    desc.joints[1].body_a = desc.joints[2].body_a = 1;
    desc.joints[1].body_b = desc.joints[2].body_b = 2;
    PhysicsAsset fixed(desc);
    desc.bodies[1].mass = 0;
    desc.initial_slots = {{kMass, 1}};
    PhysicsTemplate pending(desc);
    auto resolved = pending.Resolve(std::array{1.f});
    for (const auto children : {fixed.HardLimitChildren(), pending.HardLimitChildren(),
                                resolved->HardLimitChildren()}) {
        ASSERT_EQ(children.size(), 3);
        EXPECT_EQ(children[0], 1);
        EXPECT_EQ(children[1], -1);
        EXPECT_EQ(children[2], -1);
    }
}

TEST(PhysicsAssetTest, UnrepresentableInertiaRejectsOnlyTheAffectedCandidate) {
    auto desc = Spheres(2);
    desc.bodies[0].shape_params[0] = 1e-25f;
    EXPECT_THROW((void)PhysicsAsset(desc), ConfigurationFailure);
    desc.bodies[1].mass = 0;
    desc.initial_slots = {{kMass, 1}};
    EXPECT_THROW((void)PhysicsTemplate(desc), ConfigurationFailure);
    desc.bodies[0].shape_params[0] = 0;
    desc.initial_slots.push_back({kShapeParameter, 0});
    desc.bodies[0].mass = 1e-40f;
    EXPECT_THROW((void)PhysicsTemplate(desc), ConfigurationFailure);
    desc.bodies[0].mass = 1;
    PhysicsTemplate pending(desc);
    EXPECT_THROW((void)pending.Resolve(std::array{1.f, 1e-25f}), ConfigurationFailure);
    EXPECT_THROW((void)pending.Resolve(std::array{1.f, 1e25f}), ConfigurationFailure);
    EXPECT_THROW((void)pending.Resolve(std::array{1e-37f, .1f}), ConfigurationFailure);
    EXPECT_THROW((void)pending.Resolve(std::array{1.f}), std::invalid_argument);
    auto valid = pending.Resolve(std::array{.15f, .04f});
    EXPECT_EQ(valid->Bodies()[0].shape_params[0], .04f);
    EXPECT_EQ(valid->Bodies()[1].mass, .15f);
}
}  // namespace
}  // namespace ysm::physics
