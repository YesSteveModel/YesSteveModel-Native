#include "physics_test_access.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <limits>
#include <mutex>
#include <numbers>
#include <thread>

#include <gtest/gtest.h>
#include <Jolt/Physics/Collision/CastResult.h>
#include <Jolt/Physics/Collision/ContactListener.h>
#include <Jolt/Physics/Collision/RayCast.h>
#include <Jolt/Physics/StateRecorderImpl.h>

namespace ysm::physics {
namespace {
constexpr float kHalfPi = std::numbers::pi_v<float> / 2;

std::vector<float> Pose(size_t count) {
    std::vector<float> attributes(14 * count);
    for (size_t n = 0; n < count; ++n) std::fill_n(&attributes[n * 14 + 6], 3, 1.f);
    return attributes;
}

RigidBodyDesc Sphere(int bone, BodyMode mode = BodyMode::kPhysics) {
    RigidBodyDesc desc;
    desc.bone_index = bone;
    desc.mode = mode;
    desc.shape_params[0] = .05f;
    desc.non_collision_mask = 0xffff;
    return desc;
}

std::shared_ptr<const PhysicsAsset> Asset(AssetDesc desc) {
    InitializePhysics();
    return std::make_shared<PhysicsAsset>(std::move(desc));
}

void Near(JPH::Vec3Arg actual, JPH::Vec3Arg expected, float tolerance) {
    for (int axis = 0; axis < 3; ++axis) EXPECT_NEAR(actual[axis], expected[axis], tolerance);
}

TEST(PhysicsWorldTest, OverlappingUpdatesAndWorkerMigrationKeepWorldHistoriesIndependent) {
    struct Rendezvous final : JPH::PhysicsStepListener {
        std::mutex mutex;
        std::condition_variable ready;
        int arrivals = 0;

        void OnStep(const JPH::PhysicsStepListenerContext&) override {
            std::unique_lock lock(mutex);
            ++arrivals;
            ready.notify_all();
            EXPECT_TRUE(ready.wait_for(lock, std::chrono::seconds(5), [&] { return arrivals == 2; }));
        }
    } rendezvous;
    AssetDesc desc;
    desc.gravity = {};
    desc.bodies.push_back(Sphere(-1));
    auto asset = Asset(std::move(desc));
    PhysicsWorld left(asset), right(asset);
    for (auto* world : {&left, &right}) {
        ASSERT_EQ(world->Process(SampleAction::kReset, {}, 0, {}, {}), StepResult::kReset);
        WorldAccess::System(*world).AddStepListener(&rendezvous);
    }
    WorldAccess::BodyAt(left, 0).SetLinearVelocity({-1, 0, 0});
    WorldAccess::BodyAt(right, 0).SetLinearVelocity({1, 0, 0});
    auto advance = [](PhysicsWorld& world) {
        EXPECT_EQ(world.Process(SampleAction::kAdvance, {}, .025, {}, {}), StepResult::kOk);
    };
    std::thread worker([&] { advance(left); });
    advance(right);
    worker.join();
    EXPECT_EQ(rendezvous.arrivals, 2);
    for (auto* world : {&left, &right}) {
        WorldAccess::System(*world).RemoveStepListener(&rendezvous);
        advance(*world);
    }
    EXPECT_NEAR(WorldAccess::BodyAt(left, 0).GetPosition().GetX(), -.05f, 1e-5f);
    EXPECT_NEAR(WorldAccess::BodyAt(right, 0).GetPosition().GetX(), .05f, 1e-5f);
}

TEST(PhysicsWorldTest, DebugContactCaptureTracksCompletedStepsAndSelection) {
    AssetDesc desc;
    desc.gravity = {};
    desc.bodies = {Sphere(-1, BodyMode::kBone), Sphere(-1)};
    for (auto& body : desc.bodies) body.non_collision_mask = 0;
    desc.bodies[1].local_pos[0] = 1;
    PhysicsWorld world(Asset(std::move(desc)));
    auto& system = WorldAccess::System(world);
    const auto advance = [&] { ASSERT_EQ(world.Process(SampleAction::kAdvance, {}, .01, {}, {}), StepResult::kOk); };
    const auto check = [&](bool sampled, uint64_t observed, uint64_t touching) {
        const auto snapshot = world.ReadDebugSnapshot();
        ASSERT_TRUE(snapshot.contacts.has_value());
        EXPECT_EQ(snapshot.contacts->sampled, sampled);
        EXPECT_EQ(snapshot.contacts->observed, (std::vector<uint64_t>{observed * 2, observed}));
        EXPECT_EQ(snapshot.contacts->touching, (std::vector<uint64_t>{touching * 2, touching}));
    };
    const auto position = [&](float x) {
        const auto id = WorldAccess::BodyAt(world, 1).GetID();
        auto& bodies = system.GetBodyInterfaceNoLock();
        bodies.SetPositionRotationAndVelocity(id, {x, 0, 0}, JPH::Quat::sIdentity(), JPH::Vec3::sZero(),
                                              JPH::Vec3::sZero());
        bodies.InvalidateContactCache(id);
    };
    EXPECT_EQ(system.GetContactListener(), nullptr);
    EXPECT_FALSE(world.ReadDebugSnapshot().contacts);
    ASSERT_EQ(world.Process(SampleAction::kReset, {}, 0, {}, {}), StepResult::kReset);
    advance();
    world.SetDebugContactCapture(true);
    auto* listener = system.GetContactListener();
    ASSERT_NE(listener, nullptr);
    check(false, 0, 0);
    advance();
    check(true, 0, 0);
    position(.115f);
    advance();
    check(true, 1, 0);
    position(.09f);
    advance();
    check(true, 1, 1);
    world.SetDebugContactCapture(true);
    EXPECT_EQ(system.GetContactListener(), listener);
    ASSERT_EQ(world.Process(SampleAction::kReuse, {}, 0, {}, {}), StepResult::kSkipped);
    check(true, 1, 1);
    ASSERT_EQ(world.Process(SampleAction::kHold, {}, 0, {}, {}), StepResult::kSkipped);
    check(false, 0, 0);
    advance();
    check(true, 1, 1);
    ASSERT_EQ(world.Process(SampleAction::kAdvance, {}, 0.25, {}, {}), StepResult::kInvalidInput);
    check(false, 0, 0);
    advance();
    check(true, 1, 1);
    ASSERT_EQ(world.Process(SampleAction::kReset, {}, 0, {}, {}), StepResult::kReset);
    check(false, 0, 0);
    world.SetDebugContactCapture(false);
    EXPECT_EQ(system.GetContactListener(), nullptr);
    EXPECT_FALSE(world.ReadDebugSnapshot().contacts);
    world.SetDebugContactCapture(true);
    check(false, 0, 0);
}

TEST(PhysicsWorldTest, ReusePreservesResetTargetsAndDisabledPreviewAcrossDebugSelection) {
    using enum ParameterField;
    AssetDesc desc;
    desc.bones.resize(2);
    for (auto& bone : desc.bones) bone.requires_uniform_scale = true;
    desc.bodies = {Sphere(0, BodyMode::kBone), Sphere(1), Sphere(-1)};
    desc.joints = {{.body_b = 1}};
    desc.distance_joints = {{.body_b = 2, .max_distance = 1}};
    desc.slots = {{kRestitution, 2}, {kTargetPose}, {kBodyActive, 2}, {kFriction, 2},
                  {kMaxDistance}, {kAngularSpringP2, 0, 2}, {kLinearDecayRate, 1}};
    const auto asset = Asset(std::move(desc));
    const std::array values{.7f, 1.f, 0.f, .3f, 2.f, .5f, .9f};
    ASSERT_EQ(asset->ParameterCount(), values.size());
    PhysicsWorld world(asset);
    auto pose = Pose(2);
    pose[14 + 2] = kHalfPi;
    pose[14 + 3] = -4;
    std::array<float, 7> output;
    output.fill(99);
    ASSERT_EQ(world.Process(SampleAction::kReset, {}, 0, pose, output, values), StepResult::kReset);
    EXPECT_EQ(output, (std::array<float, 7>{0, 0, 0, 0, 0, 0, 1}));
    pose[14 + 2] = 0;
    pose[14 + 3] = 3;
    pose[14 + 6] = 0;
    ASSERT_EQ(world.Process(SampleAction::kReuse, {{3, 0, 0}}, 0, pose, {}), StepResult::kSkipped);
    world.SetDebugContactCapture(true);
    const auto snapshot = world.ReadDebugSnapshot();
    ASSERT_TRUE(snapshot.contacts && !snapshot.contacts->sampled);
    EXPECT_FLOAT_EQ(snapshot.bodies[1].effective_scale, 1);
    EXPECT_FLOAT_EQ(snapshot.bodies[1].linear_decay_rate, .9f);
    EXPECT_EQ(snapshot.bodies[2].disable_reason, BodyDisableReason::kAuthor);
    EXPECT_FLOAT_EQ(snapshot.bodies[2].friction, .3f);
    EXPECT_FLOAT_EQ(snapshot.bodies[2].restitution, .7f);
    EXPECT_EQ(snapshot.distance_joints[0].disable_reason, ConstraintDisableReason::kEndpoint);
    EXPECT_FLOAT_EQ(snapshot.distance_joints[0].max_distance, 2);
    const auto& joint = snapshot.joints[0];
    EXPECT_EQ(joint.target_pose, TargetPose::kAnimation);
    EXPECT_FLOAT_EQ(joint.ang_spring_p2[2], .5f);
    EXPECT_NEAR(joint.target_position_cs[0], .25f, 1e-6);
    EXPECT_NEAR(joint.animation_target_axis[1], 1, 1e-6);
    pose[14 + 6] = -1;
    for (auto action : {SampleAction::kReuse, SampleAction::kHold}) {
        EXPECT_EQ(world.Process(action, {}, 0, pose, {}), StepResult::kInvalidInput);
        EXPECT_EQ(world.LastInvalidInput().reason, InvalidInputReason::kNegativeScale);
    }
}

TEST(PhysicsWorldTest, ScaledRangeFailureRequiresResetAndLeavesOutputUntouched) {
    using enum ParameterField;
    AssetDesc desc;
    desc.bones.resize(2);
    for (auto& bone : desc.bones) bone.requires_uniform_scale = true;
    desc.bodies = {Sphere(0, BodyMode::kBone), Sphere(1)};
    desc.distance_joints = {{.body_b = 1, .min_distance = .1f},
                            {.body_b = 1, .local_anchor_b = {.1f}, .max_distance = 1}};
    desc.slots = {{kMaxDistance}, {kDistanceActive}};
    PhysicsWorld world(Asset(std::move(desc)));
    auto pose = Pose(2);
    std::array<float, 7> output{};
    const std::array valid{1.f, 1.f};
    ASSERT_EQ(world.Process(SampleAction::kReset, {}, 0, pose, output, valid), StepResult::kReset);
    std::fill_n(pose.begin() + 14 + 6, 3, 4.f);
    const std::array overflow{std::numeric_limits<float>::max(), 0.f};
    output.fill(9);
    ASSERT_EQ(world.Process(SampleAction::kAdvance, {}, .1, pose, output, overflow), StepResult::kInvalidInput);
    EXPECT_EQ(world.LastInvalidInput().reason, InvalidInputReason::kNonFiniteParameter);
    EXPECT_TRUE(std::ranges::all_of(output, [](float x) { return x == 9; }));
    ASSERT_EQ(world.Process(SampleAction::kReset, {}, 0, pose, output, valid), StepResult::kReset);
    const auto snapshot = world.ReadDebugSnapshot();
    EXPECT_FLOAT_EQ(snapshot.distance_joints[0].min_distance, .2f);
    EXPECT_FLOAT_EQ(snapshot.distance_joints[0].max_distance, 2);
    EXPECT_FLOAT_EQ(snapshot.distance_joints[1].anchor_b[0], .4f);
    EXPECT_FLOAT_EQ(snapshot.distance_joints[1].max_distance, 2);
}

TEST(PhysicsWorldTest, DebugContactBitmapKeepsEarlySubstepsAndLastAuthorIndex) {
    struct Witness final : JPH::ContactListener, JPH::PhysicsStepListener {
        std::array<bool, 4> speculative{}, touching{};
        size_t steps = 0, added = 0, persisted = 0;
        void OnStep(const JPH::PhysicsStepListenerContext&) override { ++steps; }
        void Record(const JPH::ContactManifold& manifold) {
            ASSERT_GT(steps, 0u);
            ASSERT_LE(steps, speculative.size());
            (manifold.mPenetrationDepth >= 0 ? touching : speculative)[steps - 1] = true;
        }
        void OnContactAdded(const JPH::Body&, const JPH::Body&, const JPH::ContactManifold& manifold,
                            JPH::ContactSettings&) override {
            ++added;
            Record(manifold);
        }
        void OnContactPersisted(const JPH::Body&, const JPH::Body&, const JPH::ContactManifold& manifold,
                                JPH::ContactSettings&) override {
            ++persisted;
            Record(manifold);
        }
    } witness;
    AssetDesc desc;
    desc.gravity = {};
    RigidBodyDesc empty;
    empty.mode = BodyMode::kBone;
    empty.shape_type = ShapeType::kNone;
    desc.bodies.resize(512, empty);
    desc.bodies[63] = Sphere(-1, BodyMode::kBone);
    desc.bodies[511] = Sphere(-1);
    desc.bodies[511].local_pos[0] = .09f;
    desc.bodies[63].non_collision_mask = desc.bodies[511].non_collision_mask = 0;
    auto asset = Asset(std::move(desc));
    PhysicsWorld measured(asset), reference(asset);
    auto& reference_system = WorldAccess::System(reference);
    reference_system.SetContactListener(&witness);
    reference_system.AddStepListener(&witness);
    measured.SetDebugContactCapture(true);
    for (auto* world : {&reference, &measured}) {
        ASSERT_EQ(world->Process(SampleAction::kReset, {}, 0, {}, {}), StepResult::kReset);
        WorldAccess::BodyAt(*world, 511).SetLinearVelocity({.32f, 0, 0});
        ASSERT_EQ(world->Process(SampleAction::kAdvance, {}, .2, {}, {}), StepResult::kOk);
    }
    EXPECT_EQ(witness.steps, 4u);
    EXPECT_GT(witness.added, 0u);
    EXPECT_GT(witness.persisted, 0u);
    EXPECT_TRUE(witness.touching[0]);
    EXPECT_TRUE(witness.speculative[1]);
    EXPECT_FALSE(witness.touching.back());
    EXPECT_FALSE(witness.speculative.back());
    EXPECT_EQ(WorldAccess::BodyAt(measured, 511).GetPosition(), WorldAccess::BodyAt(reference, 511).GetPosition());
    EXPECT_EQ(WorldAccess::BodyAt(measured, 511).GetLinearVelocity(),
              WorldAccess::BodyAt(reference, 511).GetLinearVelocity());
    const auto contacts = measured.ReadDebugSnapshot().contacts;
    ASSERT_TRUE(contacts && contacts->sampled);
    std::vector<uint64_t> expected(512 * 8);
    expected[63 * 8 + 7] = expected[511 * 8] = uint64_t{1} << 63;
    EXPECT_EQ(contacts->observed, expected);
    EXPECT_EQ(contacts->touching, expected);
    ASSERT_EQ(measured.Process(SampleAction::kAdvance, {}, .01, {}, {}), StepResult::kOk);
    const auto next = measured.ReadDebugSnapshot().contacts;
    ASSERT_TRUE(next && next->sampled);
    EXPECT_EQ(next->observed, std::vector<uint64_t>(expected.size()));
    EXPECT_EQ(next->touching, next->observed);
    reference_system.RemoveStepListener(&witness);
    reference_system.SetContactListener(nullptr);
}

TEST(PhysicsWorldTest, ValidatesEveryAttributeBeforeAllFourActions) {
    AssetDesc desc;
    desc.bones.resize(3);
    desc.bones[1].parent_index = desc.bones[2].parent_index = 0;
    desc.bones[0].requires_uniform_scale = desc.bones[1].requires_uniform_scale = true;
    desc.bodies = {Sphere(1)};
    PhysicsWorld world(Asset(std::move(desc)));
    auto attributes = Pose(3);
    std::array<float, 7> output{};
    EXPECT_EQ(world.Process(SampleAction::kReset, {}, 0, attributes, output), StepResult::kReset);
    for (auto action : {SampleAction::kHold, SampleAction::kReuse, SampleAction::kReset, SampleAction::kAdvance}) {
        auto prior = output;
        EntityRootTransform root;
        root.position[0] = 5;
        for (size_t field = 0; field < 14; ++field) {
            auto invalid = attributes;
            invalid[28 + field] = std::numeric_limits<float>::quiet_NaN();
            EXPECT_EQ(world.Process(action, root, .1, invalid, output), StepResult::kInvalidInput);
        }
        for (const size_t i : {0, 1}) {
            for (const Float3 scale : {Float3{1, 2, 1}, Float3{-1, -1, -1}}) {
                auto invalid = attributes;
                std::copy(scale.begin(), scale.end(), invalid.begin() + i * 14 + 6);
                EXPECT_EQ(world.Process(action, root, .1, invalid, output), StepResult::kInvalidInput);
            }
        }
        root.position[2] = std::numeric_limits<double>::infinity();
        EXPECT_EQ(world.Process(action, root, .1, attributes, output), StepResult::kInvalidInput);
        root = {};
        root.rotation[0] = std::numeric_limits<float>::quiet_NaN();
        EXPECT_EQ(world.Process(action, root, .1, attributes, output), StepResult::kInvalidInput);
        EXPECT_EQ(world.Process(action, {}, std::numeric_limits<double>::quiet_NaN(), attributes, output),
                  StepResult::kInvalidInput);
        EXPECT_EQ(prior, output);
        Near(WorldAccess::BodyAt(world, 0).GetPosition(), JPH::Vec3::sZero(), 0);
    }
    attributes[28 + 7] = 3;
    EXPECT_EQ(world.Process(SampleAction::kHold, {}, .1, attributes, output), StepResult::kSkipped);
    EXPECT_EQ(world.Process(SampleAction::kReuse, {}, 0, attributes, output), StepResult::kSkipped);
    EXPECT_EQ(world.Process(SampleAction::kAdvance, {}, .1, attributes, output), StepResult::kOk);
    EXPECT_LT(output[1], 0);
}

TEST(PhysicsWorldTest, ValidatesCumulativeScaleOnlyAtBindingsAndPreservesCompletedState) {
    AssetDesc desc;
    desc.gravity = {};
    desc.bones.resize(2);
    desc.bones[1].parent_index = 0;
    for (auto& bone : desc.bones) bone.requires_uniform_scale = true;
    desc.bodies = {Sphere(1)};
    PhysicsWorld world(Asset(std::move(desc)));
    auto attributes = Pose(2);
    const auto scale = [&](size_t bone, float value) {
        std::fill_n(attributes.begin() + bone * 14 + 6, 3, value);
    };
    std::array<float, 7> output{};
    for (const auto s : {0.01f, 0.01009f, 100.f}) {
        scale(0, s);
        ASSERT_EQ(world.Process(SampleAction::kReset, {}, 0, attributes, output), StepResult::kReset);
        const auto body = world.ReadDebugSnapshot().bodies[0];
        EXPECT_FLOAT_EQ(body.effective_scale, s);
        EXPECT_FLOAT_EQ(body.shape_params[0], .05f * s);
    }
    scale(0, 200.f);
    scale(1, .5f);
    EXPECT_EQ(world.Process(SampleAction::kAdvance, {}, .05, attributes, output), StepResult::kOk);
    scale(0, 20.f);
    scale(1, 20.f);
    attributes[9] = attributes[10] = 1.f;
    EXPECT_EQ(world.Process(SampleAction::kAdvance, {}, .05, attributes, output), StepResult::kInvalidInput);
    scale(0, .009f);
    scale(1, 1.f);
    EXPECT_EQ(world.Process(SampleAction::kAdvance, {}, .05, attributes, output), StepResult::kInvalidInput);
    attributes[7] = 0.f;
    attributes[8] = std::numeric_limits<float>::quiet_NaN();
    EXPECT_EQ(world.Process(SampleAction::kAdvance, {}, .05, attributes, output), StepResult::kInvalidInput);
    attributes[8] = 1.f;
    EXPECT_EQ(world.Process(SampleAction::kReuse, {}, 0, attributes, output), StepResult::kSkipped);
    const auto prior = world.ReadDebugSnapshot().bodies[0];
    EXPECT_EQ(prior.disable_reason, BodyDisableReason::kNone);
    EXPECT_FLOAT_EQ(prior.effective_scale, 100.f);
    ASSERT_EQ(world.Process(SampleAction::kReset, {}, 0, attributes, output), StepResult::kReset);
    const auto zero = world.ReadDebugSnapshot().bodies[0];
    EXPECT_EQ(zero.disable_reason, BodyDisableReason::kZeroScale);
    EXPECT_EQ(zero.effective_scale, 0.f);
    EXPECT_EQ(zero.shape_params, Float3{});
}

TEST(PhysicsWorldTest, NonUniformScaleBoundsIncludeEndpointsAndConservativelyRejectCrossedAxes) {
    for (auto mode : {BodyMode::kBone, BodyMode::kPhysicsBone}) {
        SCOPED_TRACE(static_cast<int>(mode));
        AssetDesc desc;
        desc.bones.resize(2);
        desc.bones[1].parent_index = 0;
        for (auto& bone : desc.bones) bone.requires_uniform_scale = true;
        desc.bodies = {Sphere(1, mode)};
        PhysicsWorld world(Asset(std::move(desc)));
        std::vector<float> output(mode == BodyMode::kBone ? 0 : kBoneDeltaFloats);
        auto attributes = Pose(2);
        const auto reset = [&](float parent_x, float child_y) {
            attributes[6] = parent_x;
            attributes[kBoneAttributeFloats + 7] = child_y;
            return world.Process(SampleAction::kReset, {}, 0, attributes, output);
        };

        EXPECT_EQ(reset(20.f, 5.f), StepResult::kReset);
        EXPECT_EQ(reset(.5f, .02f), StepResult::kReset);
        // The unrotated axes individually fit. A rotation-independent bound avoids a matrix
        // decomposition even when their extrema occur on different axes.
        for (float scale : {20.f, .05f}) {
            EXPECT_EQ(reset(scale, scale), StepResult::kInvalidInput);
            EXPECT_EQ(world.LastInvalidInput().reason, InvalidInputReason::kScaleOutOfRange);
            EXPECT_EQ(world.LastInvalidInput().bone_index, 1);
        }
    }
}

TEST(PhysicsWorldTest, GarmentChangesPreserveBodyIdsAndIsolateContactsAndJointIslands) {
    struct PairCapture final : JPH::ContactListener {
        bool child_contact = false;
        float penetration = 0;
        void OnContactAdded(const JPH::Body& a, const JPH::Body& b, const JPH::ContactManifold& manifold,
                            JPH::ContactSettings&) override {
            if (a.GetUserData() == 1 || b.GetUserData() == 1) {
                child_contact = true;
                penetration = manifold.mPenetrationDepth;
            }
        }
        void OnContactPersisted(const JPH::Body& a, const JPH::Body& b, const JPH::ContactManifold& manifold,
                                JPH::ContactSettings& settings) override {
            OnContactAdded(a, b, manifold, settings);
        }
    };
    for (const bool opt_out : {false, true}) {
        AssetDesc desc;
        desc.gravity = {};
        desc.bones.resize(4);
        for (auto& bone : desc.bones) bone.requires_uniform_scale = true;
        desc.bones[1].parent_index = 0;
        desc.bodies = {Sphere(0), Sphere(1), Sphere(2), Sphere(-1), Sphere(3, BodyMode::kBone)};
        desc.bodies[1].disable_when_hidden = !opt_out;
        desc.bodies[1].collision_group = 1;
        desc.bodies[1].non_collision_mask = 0;
        desc.bodies[4].non_collision_mask = 0;
        desc.bodies[4].local_pos[0] = .06f;
        desc.joints.resize(2);
        desc.joints[0].body_b = 1;
        desc.joints[1].body_a = 1;
        desc.joints[1].body_b = 3;
        PairCapture capture;
        PhysicsWorld world(Asset(std::move(desc)));
        auto& system = WorldAccess::System(world);
        system.SetContactListener(&capture);
        auto attributes = Pose(4);
        std::array<float, 21> output{};
        constexpr std::array<float, 7> identity{0, 0, 0, 0, 0, 0, 1};
        auto& parent = WorldAccess::BodyAt(world, 0);
        auto& child = WorldAccess::BodyAt(world, 1);
        auto& sibling = WorldAccess::BodyAt(world, 2);
        auto& unbound = WorldAccess::BodyAt(world, 3);
        const auto first_id = child.GetID();
        const auto set = [&](bool cubes, bool children, bool zero) {
            attributes[9] = cubes;
            attributes[10] = children;
            attributes[7] = zero ? 0.f : 1.f;
        };
        for (const auto [cubes, children, zero] : {std::array{true, false, false}, {false, true, false},
                                                       {true, true, false}, {false, false, true}}) {
            SCOPED_TRACE(testing::Message() << "opt_out=" << opt_out << " cubes=" << cubes
                                            << " children=" << children << " zero=" << zero);
            const bool parent_active = !(zero || (cubes && children));
            const bool child_active = !zero && (opt_out || !children);
            set(cubes, children, zero);
            ASSERT_EQ(world.Process(SampleAction::kReset, {}, 0, attributes, output), StepResult::kReset);
            sibling.SetLinearVelocity({0, 1, 0});
            unbound.SetLinearVelocity({0, 1, 0});
            capture.child_contact = false;
            ASSERT_EQ(world.Process(SampleAction::kAdvance, {}, .05, attributes, output), StepResult::kOk);
            EXPECT_EQ(parent.IsActive(), parent_active);
            EXPECT_EQ(child.IsActive(), child_active);
            EXPECT_EQ(capture.child_contact, child_active);
            if (capture.child_contact) EXPECT_NEAR(capture.penetration, .04f, 1e-6);
            const auto snapshot = world.ReadDebugSnapshot();
            EXPECT_EQ(snapshot.joints[0].enabled, parent_active && child_active);
            EXPECT_EQ(snapshot.joints[1].enabled, child_active);
            EXPECT_EQ(snapshot.joints[0].hard_limit_child, 1);
            EXPECT_NEAR(sibling.GetPosition().GetY(), .05f, 1e-6);
            if (!child_active) {
                EXPECT_TRUE(std::ranges::equal(std::span(output).subspan(7, 7), identity));
                EXPECT_NEAR(unbound.GetPosition().GetY(), .05f, 1e-6);
            }
            if (!parent_active) EXPECT_TRUE(std::ranges::equal(std::span(output).first(7), identity));
        }
        capture.child_contact = false;
        set(false, false, false);
        ASSERT_EQ(world.Process(SampleAction::kAdvance, {}, .05, attributes, output), StepResult::kOk);
        EXPECT_TRUE(capture.child_contact);
        EXPECT_TRUE(WorldAccess::JointAt(world, 0).GetEnabled());
        const auto* first_joint = &WorldAccess::JointAt(world, 0);
        for (size_t i = 0; i < 100; ++i) {
            set(true, true, i % 2 == 0);
            ASSERT_EQ(world.Process(SampleAction::kAdvance, {}, .05, attributes, output), StepResult::kOk);
            set(false, false, false);
            ASSERT_EQ(world.Process(SampleAction::kAdvance, {}, .05, attributes, output), StepResult::kOk);
            EXPECT_EQ(child.GetID(), first_id);
            EXPECT_EQ(system.GetNumBodies(), 5);
            EXPECT_EQ(&WorldAccess::JointAt(world, 0), first_joint);
            ASSERT_TRUE(sibling.IsActive());
        }
    }
}

TEST(PhysicsWorldTest, AuthorSwitchesComposeWithVisibilityScaleContactsAndReseeding) {
    using enum ParameterField;
    AssetDesc desc;
    desc.gravity = {};
    desc.bones.resize(3);
    desc.bones[1].parent_index = desc.bones[2].parent_index = 0;
    for (auto& bone : desc.bones) bone.requires_uniform_scale = true;
    desc.bodies = {Sphere(0, BodyMode::kBone), Sphere(1), Sphere(2), Sphere(-1), Sphere(-1), Sphere(-1)};
    desc.bodies[0].active = false;
    desc.bodies[1].immobile = 1;
    desc.bodies[1].immobile_ref_bone_index = 0;
    desc.bodies[2].disable_when_hidden = false;
    desc.bodies[1].non_collision_mask = desc.bodies[3].non_collision_mask = 0;
    desc.bodies[3].local_pos[0] = .08f;
    desc.distance_joints = {{.body_a = 1, .body_b = 2, .max_distance = 2}};
    desc.joints = {{.body_a = 4, .body_b = 5}};
    desc.slots = {{kBodyActive, 1}, {kBodyActive, 3}, {kDistanceActive}};
    PhysicsWorld world(Asset(std::move(desc)));
    world.SetDebugContactCapture(true);
    auto pose = Pose(3);
    std::array<float, 14> output{};
    std::array<float, 3> values{1, 1, 1};
    ASSERT_EQ(world.Process(SampleAction::kReset, {}, 0, pose, output, values), StepResult::kReset);
    auto& child = WorldAccess::BodyAt(world, 1);
    auto& unbound = WorldAccess::BodyAt(world, 3);
    for (size_t i : {4, 5}) WorldAccess::BodyAt(world, i).SetLinearVelocity({0, 0, 1});
    int steps = 0;
    const auto advance = [&](BodyDisableReason expected, ConstraintDisableReason edge, bool contact) {
        ++steps;
        SCOPED_TRACE(steps);
        ASSERT_EQ(world.Process(SampleAction::kAdvance, {}, .01, pose, output, values), StepResult::kOk);
        const auto snapshot = world.ReadDebugSnapshot();
        EXPECT_EQ(snapshot.bodies[0].disable_reason, BodyDisableReason::kAuthor);
        EXPECT_EQ(snapshot.bodies[1].disable_reason, expected);
        EXPECT_EQ(snapshot.bodies[1].active, values[0] != 0);
        EXPECT_EQ(child.IsActive(), expected == BodyDisableReason::kNone);
        EXPECT_EQ(unbound.IsActive(), values[1] != 0);
        EXPECT_EQ(snapshot.distance_joints[0].disable_reason, edge);
        EXPECT_EQ(snapshot.distance_joints[0].enabled, edge == ConstraintDisableReason::kNone);
        EXPECT_EQ(snapshot.contacts->observed[1] != 0, contact);
        if (expected != BodyDisableReason::kNone)
            EXPECT_TRUE(std::ranges::equal(std::span(output).first(7), std::array{0, 0, 0, 0, 0, 0, 1}));
        for (size_t i : {4, 5})
            EXPECT_NEAR(WorldAccess::BodyAt(world, i).GetPosition().GetZ(), steps * .01f, 1e-6);
    };
    pose[9] = 1;
    advance(BodyDisableReason::kNone, ConstraintDisableReason::kNone, true);
    values[1] = 0;
    advance(BodyDisableReason::kNone, ConstraintDisableReason::kNone, false);
    child.SetLinearVelocity({1, 0, 0});
    child.SetAngularVelocity({0, 0, 1});
    values = {0, 1, 0};
    advance(BodyDisableReason::kAuthor, ConstraintDisableReason::kAuthor, false);
    Near(unbound.GetLinearVelocity(), JPH::Vec3::sZero(), 1e-6f);
    pose[10] = 1;
    pose[6] = 0;
    advance(BodyDisableReason::kAuthor, ConstraintDisableReason::kAuthor, false);
    values = {1, 1, 1};
    advance(BodyDisableReason::kZeroScale, ConstraintDisableReason::kEndpoint, false);
    EXPECT_FALSE(WorldAccess::BodyAt(world, 2).IsActive());
    std::fill_n(pose.begin() + 6, 3, 2.f);
    advance(BodyDisableReason::kHidden, ConstraintDisableReason::kEndpoint, false);
    EXPECT_TRUE(WorldAccess::BodyAt(world, 2).IsActive());
    pose[10] = 0;
    pose[3] = -16;
    pose[2] = kHalfPi;
    advance(BodyDisableReason::kNone, ConstraintDisableReason::kNone, false);
    Near(child.GetPosition(), {1, 0, 0}, 1e-6f);
    Near(child.GetRotation().RotateAxisX(), JPH::Vec3::sAxisY(), 1e-6f);
    Near(child.GetLinearVelocity(), JPH::Vec3::sZero(), 1e-6f);
    Near(child.GetAngularVelocity(), JPH::Vec3::sZero(), 1e-6f);
    EXPECT_EQ(world.ReadDebugSnapshot().bodies[1].effective_scale, 2);
}

TEST(PhysicsWorldTest, PausingAParentRowPreservesVelocityMode2AndStaticPairClassification) {
    using enum ParameterField;
    for (bool duplicate : {false, true}) {
        SCOPED_TRACE(duplicate);
        AssetDesc desc;
        desc.gravity = {};
        desc.bones.resize(2);
        desc.bones[1].parent_index = 0;
        for (auto& bone : desc.bones) bone.requires_uniform_scale = true;
        desc.bodies = {Sphere(0, BodyMode::kBone), Sphere(1, BodyMode::kPhysicsBone)};
        for (auto& body : desc.bodies) body.non_collision_mask = 0;
        desc.bodies[1].local_pos[0] = .08f;
        desc.joints = {{.body_b = 1, .disable_collisions = true, .local_anchor_b = {-.08f, 0, 0}}};
        desc.slots = {{kJointActive}};
        if (duplicate) {
            desc.joints.push_back({.body_b = 1, .local_anchor_b = {-.08f, 0, 0},
                                   .trans_min = {-1, -1, -1}, .trans_max = {1, 1, 1},
                                   .rot_limit = {-1, 1, -1, 1, -1, 1}});
            desc.slots.push_back({kJointActive, 1});
        }
        PhysicsWorld world(Asset(std::move(desc)));
        auto pose = Pose(2);
        std::array<float, 7> output{};
        std::vector<float> values(duplicate ? 2 : 1, 1);
        ASSERT_EQ(world.Process(SampleAction::kReset, {}, 0, pose, output, values), StepResult::kReset);
        auto& child = WorldAccess::BodyAt(world, 1);
        child.SetLinearVelocity({0, 1, 0});
        child.SetAngularVelocity({0, 0, 1});
        values[0] = 0;
        for (int i = 0; i < 3; ++i) {
            if (duplicate) values[1] = i == 1 ? 0.f : 1.f;
            ASSERT_EQ(world.Process(SampleAction::kAdvance, {}, .01, pose, output, values), StepResult::kOk);
            const auto snapshot = world.ReadDebugSnapshot();
            EXPECT_EQ(snapshot.joints[0].disable_reason, ConstraintDisableReason::kAuthor);
            EXPECT_EQ(snapshot.joints[0].hard_limit_child, duplicate ? -1 : 1);
            if (duplicate) {
                EXPECT_EQ(snapshot.joints[1].enabled, i != 1);
                EXPECT_EQ(snapshot.joints[1].hard_limit_child, -1);
            }
            EXPECT_FALSE(WorldAccess::System(world).WereBodiesInContact(
                WorldAccess::BodyAt(world, 0).GetID(), child.GetID()));
            Near(child.GetLinearVelocity(), {0, 1, 0}, 1e-6f);
            Near(child.GetAngularVelocity(), {0, 0, 1}, 1e-6f);
            EXPECT_NEAR(child.GetRotation().RotateAxisX().GetY(), std::sin((i + 1) * .01f), 1e-5f);
            Near(child.GetPosition(), child.GetRotation().RotateAxisX() * .08f, 1e-6f);
        }
    }
}

TEST(PhysicsWorldTest, ReappearingBodyReanchorsAtCurrentAnimationWithoutOldImpulse) {
    AssetDesc desc;
    desc.bones.resize(3);
    for (size_t i : {0, 1}) desc.bones[i].requires_uniform_scale = true;
    desc.bones[1].parent_index = 0;
    desc.bodies = {Sphere(0, BodyMode::kBone), Sphere(1)};
    desc.bodies[1].immobile = 1.f;
    desc.bodies[1].immobile_ref_bone_index = 2;
    desc.joints.resize(1);
    desc.joints[0].body_b = 1;
    PhysicsWorld world(Asset(std::move(desc)));
    auto& system = WorldAccess::System(world);
    auto attributes = Pose(3);
    std::array<float, 7> output{};
    ASSERT_EQ(world.Process(SampleAction::kReset, {}, 0, attributes, output), StepResult::kReset);
    for (size_t i = 0; i < 4; ++i)
        ASSERT_EQ(world.Process(SampleAction::kAdvance, {}, .05, attributes, output), StepResult::kOk);
    auto& child = WorldAccess::BodyAt(world, 1);
    attributes[9] = attributes[10] = 1;
    ASSERT_EQ(world.Process(SampleAction::kAdvance, {}, .05, attributes, output), StepResult::kOk);
    attributes[3] = -16.f;
    attributes[2] = kHalfPi;
    std::fill_n(attributes.begin() + 6, 3, 2.f);
    attributes[28 + 3] = 37.f;
    attributes[28 + 1] = kHalfPi;
    ASSERT_EQ(world.Process(SampleAction::kAdvance, {}, .05, attributes, output), StepResult::kOk);
    const auto hidden = world.ReadDebugSnapshot().bodies[1];
    EXPECT_EQ(hidden.disable_reason, BodyDisableReason::kHidden);
    EXPECT_EQ(hidden.effective_scale, 2.f);
    EXPECT_FLOAT_EQ(hidden.shape_params[0], 0.1f);
    EXPECT_NEAR(hidden.position[0], 1.f, 1e-6);
    Near(ToQuat(hidden.rotation).RotateAxisX(), JPH::Vec3::sAxisY(), 1e-6f);
    attributes[9] = attributes[10] = 0;
    system.SetGravity(JPH::Vec3::sZero());
    ASSERT_EQ(world.Process(SampleAction::kAdvance, {}, .05, attributes, output), StepResult::kOk);
    Near(child.GetPosition(), {1, 0, 0}, 1e-6f);
    Near(child.GetLinearVelocity(), JPH::Vec3::sZero(), 1e-6f);
    Near(child.GetAngularVelocity(), JPH::Vec3::sZero(), 1e-6f);
    Near(child.GetRotation().RotateAxisX(), JPH::Vec3::sAxisY(), 1e-6f);
    EXPECT_EQ(world.ReadDebugSnapshot().bodies[1].effective_scale, 2.f);
    child.AddForce({0, 100, 0});
    ASSERT_EQ(world.Process(SampleAction::kAdvance, {}, .05, attributes, output), StepResult::kOk);
    EXPECT_TRUE(world.ReadDebugSnapshot().joints[0].enabled);
    Near(child.GetPosition(), {1, 0, 0}, 1e-6f);
}

TEST(PhysicsWorldTest, Mode2SnapsOffsetCentersInBoneOrderAndRetainsVelocities) {
    AssetDesc desc;
    desc.gravity = {};
    desc.bones.resize(3);
    for (int i = 0; i < 3; ++i) {
        desc.bones[i].parent_index = i - 1;
        desc.bones[i].geom_pivot_px = {0, 16.f * i, 0};
        desc.bones[i].requires_uniform_scale = true;
    }
    desc.bodies = {Sphere(2, BodyMode::kPhysicsBone), Sphere(1, BodyMode::kPhysicsBone), Sphere(0)};
    desc.bodies[1].local_pos = {.25f, 0, 0};
    const auto bind_offset = JPH::Quat::sRotation(JPH::Vec3::sAxisX(), .4f);
    desc.bodies[1].local_rot = ToArray(bind_offset);
    auto asset = Asset(std::move(desc));
    EXPECT_TRUE(std::ranges::equal(asset->DynamicBoneIndices(), std::array{0, 1, 2}));
    PhysicsWorld world(asset);
    auto a = Pose(3);
    std::array<float, 21> output{};
    EXPECT_EQ(world.Process(SampleAction::kReset, {}, 0, a, output), StepResult::kReset);
    auto& parent = WorldAccess::BodyAt(world, 2);
    auto& child = WorldAccess::BodyAt(world, 1);
    const auto parent_rot = JPH::Quat::sRotation(JPH::Vec3::sAxisZ(), kHalfPi);
    auto& api = WorldAccess::System(world).GetBodyInterfaceNoLock();
    api.SetPositionAndRotation(parent.GetID(), {3, 0, 0}, parent_rot, JPH::EActivation::DontActivate);
    child.SetLinearVelocity({1, 2, 3});
    child.SetAngularVelocity({0, .5f, 0});
    EXPECT_EQ(world.Process(SampleAction::kAdvance, {}, .1, a, output), StepResult::kOk);
    const auto bone_rot = child.GetRotation() * bind_offset.Conjugated();
    const Float3 child_pivot{2, 0, 0};
    Near(child.GetPosition(), ToVec(child_pivot) + bone_rot * JPH::Vec3(.25f, 0, 0), 2e-5f);
    Near(WorldAccess::BodyAt(world, 0).GetPosition(), ToVec(child_pivot) + bone_rot.RotateAxisY(), 2e-5f);
    Near(child.GetLinearVelocity(), {1, 2, 3}, 1e-5f);
    Near(child.GetAngularVelocity(), {0, .5f, 0}, 1e-5f);
    EXPECT_NEAR(output[0], 3, 1e-5f);
    for (size_t index : {7, 8, 9, 14, 15, 16}) EXPECT_EQ(output[index], 0);
    auto dq = JPH::Quat(output[10], output[11], output[12], output[13]);
    EXPECT_NEAR(std::abs((parent_rot * dq).Dot(bone_rot)), 1, 2e-5f);
    EXPECT_EQ(world.Process(SampleAction::kReset, {}, 0, a, output), StepResult::kReset);
    Near(child.GetPosition(), {.25f, 1, 0}, 1e-5f);
    Near(child.GetLinearVelocity(), JPH::Vec3::sZero(), 0);
    Near(child.GetAngularVelocity(), JPH::Vec3::sZero(), 0);
}

TEST(PhysicsWorldTest, ImmobileUsesReferenceVelocityAtEverySubstepAndRotatesAroundOldReference) {
    for (const double dt : {1.0 / 60, .1, .249}) {
        AssetDesc desc;
        desc.gravity = {};
        auto follower = Sphere(-1);
        follower.immobile = .5f;
        follower.local_pos = {1, 0, 0};
        follower.linear_decay_rate = 4;
        desc.bodies = {follower};
        PhysicsWorld world(Asset(std::move(desc)));
        EntityRootTransform root;
        EXPECT_EQ(world.Process(SampleAction::kReset, root, 0, {}, {}), StepResult::kReset);
        auto& body = WorldAccess::BodyAt(world, 0);
        body.SetLinearVelocity({.2f, 0, 0});
        body.SetAngularVelocity({1, 0, 0});
        root.position = {.5, 0, 0};
        root.rotation = ToArray(JPH::Quat::sRotation(JPH::Vec3::sAxisZ(), kHalfPi));
        ASSERT_EQ(world.Process(SampleAction::kAdvance, root, dt, {}, {}), StepResult::kOk);
        const float half_sqrt = std::sqrt(.5f);
        const int steps = dt < .05 ? 1 : dt < .2 ? 2 : 4;
        const float h = static_cast<float>(dt / steps);
        const JPH::Vec3 reference(.25f / dt, 0, 0), transported(.2f * half_sqrt, .2f * half_sqrt, 0);
        float integrated_decay = 0;
        for (int s = 1; s <= steps; ++s) integrated_decay += h * std::exp(-4 * h * s);
        Near(body.GetPosition(), JPH::Vec3(half_sqrt + .25f, half_sqrt, 0) + transported * integrated_decay, 2e-5f);
        Near(body.GetLinearVelocity(), reference + transported * std::exp(-4 * dt), 2e-5f);
        Near(body.GetAngularVelocity(), {half_sqrt, half_sqrt, 0}, 2e-5f);
        ASSERT_EQ(world.Process(SampleAction::kAdvance, root, dt, {}, {}), StepResult::kOk);
        Near(body.GetLinearVelocity(), transported * std::exp(-8 * dt), 2e-5f);
    }
}

TEST(PhysicsWorldTest, RecordingReplaysOnlyThePureAnimationGravityFactorBeforeFollowerDamping) {
    AssetDesc desc;
    desc.bones.resize(1);
    desc.bones[0].requires_uniform_scale = true;
    desc.bones[0].bind_rot_quat = ToArray(JPH::Quat::sRotation(JPH::Vec3::sAxisZ(), kHalfPi));
    desc.bodies = {Sphere(0), Sphere(-1), Sphere(-1, BodyMode::kBone)};
    for (int i = 0; i < 2; ++i) {
        desc.bodies[i].gravity_scale = 2;
        desc.bodies[i].gravity_falloff = .25f;
        desc.bodies[i].immobile = .25f;
        desc.bodies[i].linear_decay_rate = 1;
    }
    using Field = ParameterField;
    desc.slots = {{Field::kGravity}, {Field::kGravity, 0, 1}, {Field::kGravity, 0, 2},
                  {Field::kBodyActive}, {Field::kGravityScale}, {Field::kGravityFalloff}, {Field::kLinearDecayRate}};
    auto asset = Asset(std::move(desc));
    PhysicsWorld recording(asset), ordinary(asset);
    recording.SetDebugContactCapture(true);
    auto pose = Pose(1);
    pose[2] = kHalfPi;
    EntityRootTransform root;
    std::array<float, 7> params{0, -9, 0, 1, 2, .25f, 1};
    std::array<float, 7> delta{}, control{};
    const auto check = [&](double dt, float bound, float unbound) {
        const auto action = dt == 0 ? SampleAction::kReset : SampleAction::kAdvance;
        const auto expected = dt == 0 ? StepResult::kReset : StepResult::kOk;
        ASSERT_EQ(ordinary.Process(action, root, dt, pose, control, params), expected);
        ASSERT_EQ(recording.Process(action, root, dt, pose, delta, params), expected);
        EXPECT_EQ(delta, control);
        EXPECT_TRUE(recording.ReadDebugSnapshot().gravity_factors.empty());
        auto shot = recording.ReadDebugSnapshot(true);
        ASSERT_EQ(shot.gravity_factors.size(), 3u);
        EXPECT_EQ(shot.contacts->sampled, dt != 0);
        if (params[3]) {
            EXPECT_NEAR(shot.gravity_factors[0], bound, 1e-5f);
            const auto factor = WorldAccess::BodyAt(recording, 0).GetMotionProperties()->GetGravityFactor();
            const float h = dt == 0 ? 0.f : dt > .05 ? .05f : static_cast<float>(dt);
            EXPECT_NEAR(factor, bound * std::exp(-params[6] * h), 1e-5f);
        } else {
            EXPECT_TRUE(std::isnan(shot.gravity_factors[0]));
        }
        EXPECT_NEAR(shot.gravity_factors[1], unbound, 1e-5f);
        EXPECT_TRUE(std::isnan(shot.gravity_factors[2]));
        EXPECT_TRUE(std::isnan(shot.bodies[2].mass));
    };
    check(0, 1.5f, 1.5f);
    pose[2] = 0;
    check(1. / 60, 2, 1.5f);
    params = {-9, 0, 0, 1, 3, .5f, 4};
    check(.15, 1.5f, 2);
    root.rotation = ToArray(JPH::Quat::sRotation(JPH::Vec3::sAxisZ(), -kHalfPi));
    params[3] = 0;
    check(.1, 0, 1.5f);
    params[3] = 1;
    check(.1, 3, 1.5f);
    params[0] = 0;
    check(.1, 0, 0);
    pose[6] = -1;
    for (auto* world : {&ordinary, &recording})
        EXPECT_EQ(world->Process(SampleAction::kAdvance, root, .1, pose, delta, params), StepResult::kInvalidInput);
    pose[6] = 1;
    params[0] = -9;
    check(0, 3, 1.5f);
}

TEST(PhysicsWorldTest, GravityUsesAnimatedBoundBoneAndIgnoresTheImmobileReference) {
    for (auto g : {-10.f, 0.f}) for (int reference : {-1, 1}) {
        AssetDesc desc;
        desc.gravity = {0, g, 0};
        desc.bones.resize(2);
        desc.bones[0].requires_uniform_scale = true;
        desc.bones[0].bind_rot_quat = ToArray(JPH::Quat::sRotation(JPH::Vec3::sAxisX(), .3f));
        desc.bodies = {Sphere(0), Sphere(-1)};
        for (auto& body : desc.bodies) {
            body.immobile_ref_bone_index = reference;
            body.gravity_falloff = 1;
            body.immobile = .4f;
        }
        PhysicsWorld world(Asset(std::move(desc)));
        auto a = Pose(2);
        a[0] = .3f;
        std::array<float, 7> output{};
        ASSERT_EQ(world.Process(SampleAction::kReset, {}, 0, a, output), StepResult::kReset);
        ASSERT_EQ(world.Process(SampleAction::kAdvance, {}, .1, a, output), StepResult::kOk);
        Near(WorldAccess::BodyAt(world, 0).GetLinearVelocity(), JPH::Vec3::sZero(), 1e-5f);
        a[0] += kHalfPi;
        ASSERT_EQ(world.Process(SampleAction::kAdvance, {}, .1, a, output), StepResult::kOk);
        Near(WorldAccess::BodyAt(world, 0).GetLinearVelocity(), {0, g * .1f, 0}, 2e-5f);
        Near(WorldAccess::BodyAt(world, 1).GetLinearVelocity(), JPH::Vec3::sZero(), 1e-6f);
    }
}

TEST(PhysicsWorldTest, SampledDecayMatchesConstantRatesEvenOnAZeroWeightFollower) {
    using enum ParameterField;
    for (int hz : {60, 10}) {
        SCOPED_TRACE(hz);
        AssetDesc desc;
        desc.gravity = {};
        desc.bodies = {Sphere(-1), Sphere(-1), Sphere(-1)};
        desc.bodies[0].linear_decay_rate = desc.bodies[0].angular_decay_rate = std::numbers::ln2_v<float>;
        desc.slots = {{kLinearDecayRate, 1}, {kAngularDecayRate, 1}, {kLinearDecayRate, 2},
                      {kAngularDecayRate, 2}, {kImmobile, 2}};
        PhysicsWorld world(Asset(std::move(desc)));
        std::array<float, 5> values{};
        ASSERT_EQ(world.Process(SampleAction::kReset, {}, 0, {}, {}, values), StepResult::kReset);
        for (size_t i : {0, 1, 2}) {
            auto& body = WorldAccess::BodyAt(world, i);
            body.SetLinearVelocity(JPH::Vec3::sAxisX());
            body.SetAngularVelocity(JPH::Vec3::sAxisY());
        }
        std::fill_n(values.begin(), 4, std::numbers::ln2_v<float>);
        for (int i = 0; i < hz; ++i)
            ASSERT_EQ(world.Process(SampleAction::kAdvance, {}, 1.0 / hz, {}, {}, values), StepResult::kOk);
        for (size_t i : {0, 1, 2}) {
            SCOPED_TRACE(i);
            const auto& body = WorldAccess::BodyAt(world, i);
            Near(body.GetLinearVelocity(), {.5f, 0, 0}, 1e-5f);
            Near(body.GetAngularVelocity(), {0, .5f, 0}, 1e-5f);
        }
        values[0] = values[3] = 0;
        ASSERT_EQ(world.Process(SampleAction::kAdvance, {}, .1, {}, {}, values), StepResult::kOk);
        const float reduced = std::pow(.5f, 1.1f);
        Near(WorldAccess::BodyAt(world, 1).GetLinearVelocity(), {.5f, 0, 0}, 1e-5f);
        Near(WorldAccess::BodyAt(world, 1).GetAngularVelocity(), {0, reduced, 0}, 1e-5f);
        Near(WorldAccess::BodyAt(world, 2).GetLinearVelocity(), {reduced, 0, 0}, 1e-5f);
        Near(WorldAccess::BodyAt(world, 2).GetAngularVelocity(), {0, .5f, 0}, 1e-5f);
    }
}

TEST(PhysicsWorldTest, StationaryReferencePreservesLoadedSpringResponseAtEveryFollowWeight) {
    for (int hz : {60, 10}) for (float damping : {0.f, .5f, .99f}) {
        SCOPED_TRACE(hz);
        SCOPED_TRACE(damping);
        AssetDesc desc;
        desc.bones.resize(2);
        desc.bones[1].requires_uniform_scale = true;
        desc.bodies = {Sphere(0, BodyMode::kBone), Sphere(1)};
        desc.bodies[0].shape_type = ShapeType::kNone;
        desc.bodies[1].linear_decay_rate = -std::log1p(-damping);
        desc.joints = {{.body_b = 1, .trans_min = {0, -.4f, 0}, .trans_max = {0, .4f, 0},
                        .lin_spring_p1 = {0, 40, 0}, .lin_spring_p2 = {0, 10, 0}}};
        const auto pose = Pose(2);
        const int steps = hz == 60 ? 1 : 2;
        const double h = 1. / (hz * steps);
        const double retention = std::pow(1. - damping, h);
        for (bool sampled : {false, true}) for (float weight : {0.f, .001f, 1.f}) {
            SCOPED_TRACE(sampled);
            SCOPED_TRACE(weight);
            desc.bodies[1].immobile = sampled ? 0.f : weight;
            if (sampled) desc.slots = {{ParameterField::kImmobile, 1}};
            PhysicsWorld world(Asset(desc));
            std::array<float, 7> output{};
            const std::span<const float> values(&weight, sampled ? 1 : 0);
            ASSERT_EQ(world.Process(SampleAction::kReset, {}, 0, pose, output, values), StepResult::kReset);
            double y = 0, v = 0;
            for (int i = 0; i < 5 * hz; ++i) {
                // Unit mass, implicit spring and dashpot, with gravity inside the free velocity decay.
                for (int sub = 0; sub < steps; ++sub) {
                    v = (retention * (v - 9.81 * h) - h * 40 * y) / (1 + h * (10 + h * 40));
                    y += h * v;
                }
                ASSERT_EQ(world.Process(SampleAction::kAdvance, {}, 1. / hz, pose, output, values), StepResult::kOk);
                ASSERT_NEAR(output[1], y, 1e-5) << i;
            }
        }
    }
}

TEST(PhysicsWorldTest, LoadedFollowerKeepsVelocityAndAdjacentReferenceThroughZero) {
    for (int hz : {60, 10}) {
        SCOPED_TRACE(hz);
        AssetDesc desc;
        desc.bodies = {Sphere(-1)};
        desc.slots = {{ParameterField::kImmobile}, {ParameterField::kLinearDecayRate}};
        PhysicsWorld world(Asset(std::move(desc)));
        std::array<float, 2> values{};
        EntityRootTransform root;
        ASSERT_EQ(world.Process(SampleAction::kReset, root, 0, {}, {}, values), StepResult::kReset);
        const auto& body = WorldAccess::BodyAt(world, 0);
        const int steps = hz == 60 ? 1 : 2;
        const double h = 1. / (hz * steps);
        double previous = 0, vx = 0, vy = 0, x = 0, y = 0;
        const auto move = [&](double speed, float weight, float damping) {
            values = {weight, -std::log1p(-damping)};
            root.position[0] += speed / hz;
            vx += weight * (speed - previous);
            previous = speed;
            const double retention = std::pow(1. - damping, h);
            for (int sub = 0; sub < steps; ++sub) {
                vx += (1 - retention) * (speed * weight - vx);
                vy = (vy - 9.81 * h) * retention;
                x += h * vx;
                y += h * vy;
            }
            ASSERT_EQ(world.Process(SampleAction::kAdvance, root, 1. / hz, {}, {}, values), StepResult::kOk);
            Near(body.GetLinearVelocity(), {float(vx), float(vy), 0}, 1e-5f);
            Near(body.GetPosition(), {float(x), float(y), 0}, 1e-5f);
        };
        move(2, 1, .5f);
        move(2, .001f, .99f);
        move(-1, 0, .99f);
        move(-1, 1, .5f);
        move(0, 0, 0);
        move(2, .5f, .5f);
    }
}

TEST(PhysicsWorldTest, GravityAndUprightFalloffUseEachWorldAndCurrentPose) {
    using enum ParameterField;
    AssetDesc desc;
    desc.bones.emplace_back().requires_uniform_scale = true;
    desc.bodies = {Sphere(0)};
    desc.slots = {{kGravity, 0, 0}, {kGravity, 0, 1}, {kGravity, 0, 2}, {kGravityScale}, {kGravityFalloff}};
    const auto asset = Asset(std::move(desc));
    PhysicsWorld main(asset), other(asset);
    auto pose = Pose(1);
    std::array<float, 7> output{};
    const std::array first{0.f, -10.f, 0.f, 2.f, .5f};
    const std::array second{60.f, -80.f, 0.f, -.5f, 0.f};
    ASSERT_EQ(main.Process(SampleAction::kReset, {}, 0, pose, output, first), StepResult::kReset);
    ASSERT_EQ(other.Process(SampleAction::kReset, {}, 0, pose, output, second), StepResult::kReset);
    const auto advance = [&](PhysicsWorld& world, std::array<float, 5> values, JPH::Vec3 expected) {
        ASSERT_EQ(world.Process(SampleAction::kAdvance, {}, .1, pose, output, values), StepResult::kOk);
        Near(WorldAccess::BodyAt(world, 0).GetLinearVelocity(), expected, 1e-5f);
    };
    advance(main, first, {0, -1, 0});
    advance(other, second, {-3, 4, 0});
    pose[2] = kHalfPi;
    advance(main, first, {0, -3, 0});
    pose[2] = 0;
    advance(main, {0, 0, 0, 2, .5f}, {0, -3, 0});
    advance(main, {0, 10, 0, 2, .5f}, {0, -1, 0});
    advance(other, second, {-6, 8, 0});
    Near(WorldAccess::BodyAt(main, 0).GetLinearVelocity(), {0, -1, 0}, 1e-5f);
    const auto retained = main.ReadDebugSnapshot();
    EXPECT_EQ(retained.gravity, (Float3{0, 10, 0}));
    EXPECT_EQ(retained.bodies[0].gravity_scale, 2);
    EXPECT_EQ(retained.bodies[0].gravity_falloff, .5f);
    pose[9] = pose[10] = 1;
    ASSERT_EQ(main.Process(SampleAction::kAdvance, {}, .1, pose, output, first), StepResult::kOk);
    EXPECT_FALSE(WorldAccess::BodyAt(main, 0).IsActive());
    pose[9] = pose[10] = 0;
    auto extreme = first;
    extreme[3] = std::numeric_limits<float>::max();
    EXPECT_EQ(main.Process(SampleAction::kReset, {}, 0, pose, output, extreme), StepResult::kInvalidInput);
    EXPECT_EQ(main.LastInvalidInput().reason, InvalidInputReason::kNonFiniteParameter);
    advance(other, second, {-9, 12, 0});
    ASSERT_EQ(main.Process(SampleAction::kReset, {}, 0, pose, output, first), StepResult::kReset);
    EXPECT_TRUE(WorldAccess::BodyAt(main, 0).IsActive());
    advance(main, first, {0, -1, 0});
}

TEST(PhysicsWorldTest, ImmobileTracksTheAdjacentReferenceEvenThroughZeroWeight) {
    using enum ParameterField;
    AssetDesc desc;
    desc.gravity = {};
    desc.bones.resize(1);
    desc.bodies = {Sphere(-1)};
    desc.bodies[0].local_pos = {1, 0, 0};
    desc.bodies[0].immobile_ref_bone_index = 0;
    desc.slots = {{kImmobile}, {kLinearDecayRate}};
    PhysicsWorld world(Asset(std::move(desc)));
    auto pose = Pose(1);
    std::array<float, 2> values{};
    ASSERT_EQ(world.Process(SampleAction::kReset, {}, 0, pose, {}, values), StepResult::kReset);
    const auto& body = WorldAccess::BodyAt(world, 0);
    const auto move = [&](float weight, float x, float y, float turn, float rate = 0) {
        values = {weight, rate};
        pose[3] = -16 * x;
        pose[4] = 16 * y;
        pose[2] = turn;
        ASSERT_EQ(world.Process(SampleAction::kAdvance, {}, .1, pose, {}, values), StepResult::kOk);
    };
    move(0, .1f, 0, .4f);
    move(1, .2f, 0, .4f);
    Near(body.GetPosition(), {1, 0, 0}, 1e-6f);
    Near(body.GetLinearVelocity(), JPH::Vec3::sZero(), 1e-6f);
    // The old relative velocity (-1, 0) turns into (0, -1) around the previous pivot.
    move(1, .2f, .2f, .4f + kHalfPi);
    Near(body.GetPosition(), {.2f, .9f, 0}, 1e-5f);
    Near(body.GetLinearVelocity(), {0, 1, 0}, 1e-5f);
    move(0, .1f, .2f, 0, std::numbers::ln2_v<float>);
    const float speed = std::pow(.5f, .1f);
    Near(body.GetLinearVelocity(), {0, speed, 0}, 1e-5f);
    move(1, 0, .2f, 0);
    Near(body.GetLinearVelocity(), {0, speed, 0}, 1e-5f);
    move(1, 0, .2f, 0);
    Near(body.GetLinearVelocity(), {1, speed, 0}, 1e-5f);
}

TEST(PhysicsWorldTest, MaterialChangesAffectPersistentSlidingAndNextImpact) {
    using enum ParameterField;
    AssetDesc desc;
    desc.gravity = {0, -10, 0};
    desc.bones.emplace_back().requires_uniform_scale = true;
    desc.bodies = {Sphere(0, BodyMode::kBone), Sphere(-1)};
    for (auto& body : desc.bodies) body.non_collision_mask = 0;
    auto& floor = desc.bodies[0];
    floor.shape_type = ShapeType::kBox;
    floor.shape_params = {1, .05f, 1};
    floor.local_pos[1] = -.05f;
    desc.bodies[1].local_pos[1] = .05f;
    desc.slots = {{kFriction, 0}, {kFriction, 1}, {kRestitution, 0}, {kRestitution, 1}, {kGravityScale, 1}};
    PhysicsWorld world(Asset(std::move(desc)));
    const auto pose = Pose(1);
    std::array<float, 5> values{0, 0, 0, 0, 1};
    ASSERT_EQ(world.Process(SampleAction::kReset, {}, 0, pose, {}, values), StepResult::kReset);
    auto& ball = WorldAccess::BodyAt(world, 1);
    const auto step = [&](double dt = .01) {
        ASSERT_EQ(world.Process(SampleAction::kAdvance, {}, dt, pose, {}, values), StepResult::kOk);
    };
    ball.SetLinearVelocity({1, 0, 0});
    step();
    EXPECT_NEAR(ball.GetLinearVelocity().GetX(), 1, 1e-5);
    // While still sliding, speed falls by mu_a * mu_b * |g| * dt.
    values[0] = .5f;
    values[1] = .4f;
    step();
    EXPECT_NEAR(ball.GetLinearVelocity().GetX(), .98f, 1e-4);
    values[1] = 0;
    step();
    EXPECT_NEAR(ball.GetLinearVelocity().GetX(), .98f, 1e-4);

    values = {0, 0, .5f, .5f, 0};
    ball.SetLinearVelocity({0, -2, 0});
    step();
    EXPECT_NEAR(ball.GetLinearVelocity().GetY(), .5f, 1e-4);
    step(.1);
    ASSERT_GT(ball.GetPosition().GetY(), .1f);
    ball.SetLinearVelocity({0, -2, 0});
    step((ball.GetPosition().GetY() - .05f) / 2);
    values[2] = .8f;
    values[3] = .75f;
    step();
    EXPECT_NEAR(ball.GetLinearVelocity().GetY(), 1.2f, 1e-4);
}

TEST(PhysicsWorldTest, ModelSpaceDebugAndSamplesMatchAcrossHighCoordinateRebases) {
    AssetDesc desc;
    desc.gravity = {};
    desc.bones.emplace_back().requires_uniform_scale = true;
    auto body = Sphere(0);
    body.immobile = .8f;
    body.local_pos = {.1f, -.1f, 0};
    desc.bodies = {body};
    auto asset = Asset(std::move(desc));
    PhysicsWorld near(asset), far(asset);
    auto a = Pose(1);
    EntityRootTransform rn, rf;
    rf.position = {1e6, 0, -1e6};
    std::array<float, 7> n{}, f{};
    ASSERT_EQ(near.Process(SampleAction::kReset, rn, 0, a, n), StepResult::kReset);
    ASSERT_EQ(far.Process(SampleAction::kReset, rf, 0, a, f), StepResult::kReset);
    for (int i = 1; i <= 36; ++i) {
        const double dt = i % 3 == 0 ? .249 : i % 3 == 1 ? 1.0 / 60 : .1;
        rn.position = {i * 2.125, 0, -i * 1.125};
        rf.position = {1e6 + rn.position[0], 0, -1e6 + rn.position[2]};
        rn.rotation = rf.rotation = ToArray(JPH::Quat::sRotation(JPH::Vec3::sAxisY(), .01f * i));
        ASSERT_EQ(near.Process(SampleAction::kAdvance, rn, dt, a, n), StepResult::kOk);
        ASSERT_EQ(far.Process(SampleAction::kAdvance, rf, dt, a, f), StepResult::kOk);
        EXPECT_EQ(n, f);
        auto before = WorldAccess::BodyAt(near, 0).GetLinearVelocity();
        auto ns = near.ReadDebugSnapshot(), fs = far.ReadDebugSnapshot();
        EXPECT_EQ(ns.bodies[0].position, fs.bodies[0].position);
        Near(WorldAccess::BodyAt(near, 0).GetLinearVelocity(), before, 0);
    }
}

TEST(PhysicsWorldTest, UnboundBodyCanFollowAnIndependentlyScaledAnimationReference) {
    AssetDesc desc;
    desc.gravity = {};
    desc.bones.resize(2);
    desc.bones[1].parent_index = 0;
    desc.bones[1].geom_pivot_px = {16, 16, 0};
    auto follower = Sphere(-1);
    follower.immobile_ref_bone_index = 1;
    follower.immobile = 1;
    desc.bodies.push_back(follower);
    PhysicsWorld world(Asset(std::move(desc)));
    auto a = Pose(2);
    a[2] = kHalfPi;
    a[6] = 2;
    a[7] = 3;
    ASSERT_EQ(world.Process(SampleAction::kReset, {}, 0, a, {}), StepResult::kReset);
    a[14 + 3] = 8;
    ASSERT_EQ(world.Process(SampleAction::kAdvance, {}, .1, a, {}), StepResult::kOk);
    Near(WorldAccess::BodyAt(world, 0).GetPosition(), {0, -1, 0}, 1e-5f);
}

TEST(PhysicsWorldTest, RebasingTranslatesBodiesAndReferenceOriginsWithoutAddingVelocity) {
    AssetDesc desc;
    desc.gravity = {};
    auto follower = Sphere(-1);
    follower.immobile = 1;
    follower.local_pos = {.25f, 0, 0};
    desc.bodies.push_back(follower);
    PhysicsWorld world(Asset(std::move(desc)));
    EntityRootTransform root;
    root.position[0] = 1e6;
    ASSERT_EQ(world.Process(SampleAction::kReset, root, 0, {}, {}), StepResult::kReset);
    for (int i = 1; i <= 70; ++i) {
        root.position[0] += 1;
        ASSERT_EQ(world.Process(SampleAction::kAdvance, root, .1, {}, {}), StepResult::kOk);
        EXPECT_NEAR(world.ReadDebugSnapshot().bodies[0].position[0], .25f, 2e-5f);
        Near(WorldAccess::BodyAt(world, 0).GetLinearVelocity(), {10, 0, 0}, 1e-5f);
    }
}

TEST(PhysicsWorldTest, ContactRequiresBothGroupPermissionsAndAnEnabledJointPair) {
    for (int a_blocks : {0, 1}) for (int b_blocks : {0, 1}) for (int joint_blocks : {0, 1}) {
        AssetDesc desc;
        desc.gravity = {};
        desc.bodies = {Sphere(-1), Sphere(-1)};
        desc.bodies[0].collision_group = 15;
        desc.bodies[1].collision_group = 14;
        desc.bodies[0].non_collision_mask = a_blocks << 14;
        desc.bodies[1].non_collision_mask = b_blocks << 15;
        desc.bodies[1].local_pos[0] = .08f;
        auto& joint = desc.joints.emplace_back();
        joint.body_b = 1;
        joint.disable_collisions = joint_blocks;
        joint.trans_min = {-1, -1, -1};
        joint.trans_max = {1, 1, 1};
        PhysicsWorld world(Asset(std::move(desc)));
        ASSERT_EQ(world.Process(SampleAction::kReset, {}, 0, {}, {}), StepResult::kReset);
        ASSERT_EQ(world.Process(SampleAction::kAdvance, {}, .016, {}, {}), StepResult::kOk);
        auto& a = WorldAccess::BodyAt(world, 0);
        auto& b = WorldAccess::BodyAt(world, 1);
        const bool allowed = !(a_blocks || b_blocks || joint_blocks);
        EXPECT_EQ(WorldAccess::System(world).WereBodiesInContact(a.GetID(), b.GetID()), allowed);
        if (allowed) {
            EXPECT_LT(a.GetPosition().GetX(), 0);
            EXPECT_GT(b.GetPosition().GetX(), .08f);
        }
    }
}

TEST(PhysicsWorldTest, NonCollisionSetBlocksOnlySharedNonZeroSet) {
    for (const auto [set_a, set_b, expected] :
         std::array<std::tuple<uint16_t, uint16_t, bool>, 4>{{{0, 0, true}, {0, 5, true}, {5, 6, true}, {5, 5, false}}}) {
        AssetDesc desc;
        desc.gravity = {};
        desc.bodies = {Sphere(-1), Sphere(-1)};
        desc.bodies[0].non_collision_mask = 0;
        desc.bodies[1].non_collision_mask = 0;
        desc.bodies[0].non_collision_set = set_a;
        desc.bodies[1].non_collision_set = set_b;
        desc.bodies[1].local_pos[0] = .08f;
        PhysicsWorld world(Asset(std::move(desc)));
        ASSERT_EQ(world.Process(SampleAction::kReset, {}, 0, {}, {}), StepResult::kReset);
        ASSERT_EQ(world.Process(SampleAction::kAdvance, {}, .016, {}, {}), StepResult::kOk);
        auto& a = WorldAccess::BodyAt(world, 0);
        auto& b = WorldAccess::BodyAt(world, 1);
        EXPECT_EQ(WorldAccess::System(world).WereBodiesInContact(a.GetID(), b.GetID()), expected)
            << "sets=(" << set_a << "," << set_b << ")";
    }
}

TEST(PhysicsWorldTest, ShapeDimensionsAndUniformMassSetInertia) {
    for (const bool small : {false, true}) {
        const float mass = small ? .01f : 6.f;
        const float radius = small ? .01f : .5f;
        const float half_height = radius * .4f;
        const Float3 half_box = small ? Float3{.007f, .009f, .012f} : Float3{1, 2, 3};
        AssetDesc desc;
        desc.gravity = {};
        const std::array shapes{
            std::pair{ShapeType::kSphere, Float3{radius, 0, 0}},
            std::pair{ShapeType::kBox, half_box},
            std::pair{ShapeType::kCapsule, Float3{radius, half_height, 0}},
            std::pair{ShapeType::kCapsule, Float3{radius, 0, 0}},
        };
        desc.bones.resize(shapes.size());
        for (size_t i = 0; i < shapes.size(); ++i) {
            const auto [shape, params] = shapes[i];
            auto& bone = desc.bones[i];
            bone.requires_uniform_scale = true;
            bone.geom_pivot_px[0] = 160.f * i;
            bone.bind_pos_m[0] = 10.f * i;
            auto body = Sphere(static_cast<int>(i));
            body.shape_type = shape;
            body.shape_params = params;
            body.mass = mass;
            body.local_pos = {.015f, .02f, .03f};
            desc.bodies.push_back(body);
        }
        PhysicsWorld world(Asset(std::move(desc)));

        const double r = radius, h = half_height;
        const double x = half_box[0], y = half_box[1], z = half_box[2];
        const double sphere = .4 * mass * r * r;
        // Cylinder and two hemispheres share density. Each hemisphere's centroid is 3r/8 from its base.
        const double cylinder = mass * (3 * h) / (3 * h + 2 * r), caps = mass - cylinder;
        const double axial = .5 * cylinder * r * r + .4 * caps * r * r;
        const double transverse = cylinder * (.25 * r * r + h * h / 3)
            + caps * (.4 * r * r + h * (h + .75 * r));
        const std::array<std::array<double, 3>, 4> expected{{
            {sphere, sphere, sphere},
            {mass * (y * y + z * z) / 3, mass * (x * x + z * z) / 3, mass * (x * x + y * y) / 3},
            {transverse, axial, transverse},
            {sphere, sphere, sphere},
        }};
        auto attributes = Pose(shapes.size());
        std::array<float, shapes.size() * 7> output{};
        ASSERT_EQ(world.Process(SampleAction::kReset, {}, 0, attributes, output), StepResult::kReset);
        const auto rotation = JPH::Quat::sRotation(JPH::Vec3::sAxisY(), kHalfPi);
        const JPH::Vec3 linear(1, 2, 3), angular(-2, 1, .5f);
        auto& system = WorldAccess::System(world);
        auto& api = system.GetBodyInterfaceNoLock();
        for (size_t i = 0; i < expected.size(); ++i) {
            const auto pivot = JPH::Vec3(10.f * i, 0, 0);
            api.SetPositionRotationAndVelocity(WorldAccess::BodyAt(world, i).GetID(),
                pivot + rotation * JPH::Vec3(.015f, .02f, .03f), rotation, linear, angular);
        }
        for (const auto s : {.5f, 1.f, 2.f, 1.f}) {
            for (size_t i = 0; i < expected.size(); ++i) std::fill_n(attributes.begin() + i * 14 + 6, 3, s);
            ASSERT_TRUE(WorldAccess::SampleAndUpdateParts(world, attributes));
            for (size_t i = 0; i < expected.size(); ++i) {
                SCOPED_TRACE(testing::Message() << "small=" << small << " body=" << i << " scale=" << s);
                const auto& body = WorldAccess::BodyAt(world, i);
                const auto* motion = body.GetMotionProperties();
                EXPECT_FLOAT_EQ(motion->GetInverseMass(), 1.f / mass);
                const auto inv = motion->GetInverseInertiaForRotation(JPH::Mat44::sIdentity());
                for (int row = 0; row < 3; ++row) {
                    const double principal_inverse = 1 / (expected[i][row] * s * s);
                    for (int col = 0; col < 3; ++col)
                        EXPECT_NEAR(inv(row, col), row == col ? principal_inverse : 0, principal_inverse * 2e-6);
                }
                const auto center = JPH::Vec3(10.f * i, 0, 0) + rotation * (JPH::Vec3(.015f, .02f, .03f) * s);
                Near(body.GetPosition(), center, 5e-6);
                Near(body.GetLinearVelocity(), linear, 0);
                Near(body.GetAngularVelocity(), angular, 0);
                EXPECT_EQ(body.GetRotation(), rotation);
                const float extent = (i == 1 ? half_box[2] : radius) * s;
                const JPH::RRayCast ray{center - JPH::Vec3::sAxisX() * (extent + 1), {2, 0, 0}};
                JPH::RayCastResult hit;
                ASSERT_TRUE(system.GetNarrowPhaseQuery().CastRay(ray, hit));
                EXPECT_EQ(hit.mBodyID, body.GetID());
                EXPECT_NEAR(hit.mFraction, .5f, 5e-6);
            }
        }
    }
}

TEST(PhysicsWorldTest, ScalesBothJointEndpointsAndAuthorsTranslationInAFrame) {
    for (const auto spring : {SpringMode::kFrequency, SpringMode::kStiffness}) {
        AssetDesc desc;
        desc.gravity = {};
        desc.bones.resize(2);
        for (auto& bone : desc.bones) bone.requires_uniform_scale = true;
        desc.bones[1].parent_index = 0;
        desc.bones[1].geom_pivot_px[0] = 3.2f;
        desc.bones[1].bind_pos_m[0] = .2f;
        desc.bodies = {Sphere(0, BodyMode::kBone), Sphere(1, BodyMode::kPhysicsBone)};
        auto& author = desc.joints.emplace_back();
        author.body_b = 1;
        author.local_anchor_a = {.15f, -.03f, 0};
        author.local_anchor_b = {-.1f, 0, 0};
        author.trans_min = {.02f, .03f, 0};
        author.trans_max = {.04f, .03f, 0};
        author.rot_limit = {-.2f, .3f, -.4f, .5f, -.6f, .7f};
        author.spring_mode = spring;
        author.target_pose = TargetPose::kAnimation;
        author.lin_spring_p1[0] = 4.f;
        author.lin_spring_p2[0] = .6f;
        author.ang_spring_p1[1] = 5.f;
        author.ang_spring_p2[1] = .7f;
        PhysicsWorld world(Asset(std::move(desc)));
        auto attributes = Pose(2);
        std::array<float, 7> output{};
        ASSERT_EQ(world.Process(SampleAction::kReset, {}, 0, attributes, output), StepResult::kReset);
        std::fill_n(attributes.begin() + 6, 3, 2.f);
        std::fill_n(attributes.begin() + 14 + 6, 3, .25f);
        ASSERT_EQ(world.Process(SampleAction::kReset, {}, 0, attributes, output), StepResult::kReset);
        auto& joint = WorldAccess::JointAt(world, 0);
        Near(joint.GetConstraintToBody1Matrix().GetTranslation(), {.30f, -.06f, 0}, 1e-7);
        Near(joint.GetConstraintToBody2Matrix().GetTranslation(), {-.05f, 0, 0}, 1e-7);
        Near(joint.GetTranslationLimitsMin(), {.04f, .06f, 0}, 1e-7);
        Near(joint.GetTranslationLimitsMax(), {.08f, .06f, 0}, 1e-7);
        Near(joint.GetRotationLimitsMin(), {-.2f, -.4f, -.6f}, 1e-7);
        Near(joint.GetRotationLimitsMax(), {.3f, .5f, .7f}, 1e-7);
        const auto& linear = joint.GetMotorSettings(JPH::SixDOFConstraintSettings::TranslationX).mSpringSettings;
        const auto& angular = joint.GetMotorSettings(JPH::SixDOFConstraintSettings::RotationY).mSpringSettings;
        EXPECT_EQ(linear.mMode, spring == SpringMode::kFrequency ? JPH::ESpringMode::FrequencyAndDamping :
                                                                   JPH::ESpringMode::StiffnessAndDamping);
        EXPECT_EQ(angular.mMode, linear.mMode);
        EXPECT_EQ(linear.mFrequency, 4.f);
        EXPECT_EQ(linear.mDamping, .6f);
        EXPECT_EQ(angular.mFrequency, 5.f);
        EXPECT_EQ(angular.mDamping, .7f);
        for (size_t i = 0; i < 12; ++i)
            ASSERT_EQ(world.Process(SampleAction::kAdvance, {}, .05, attributes, output), StepResult::kOk);
        const auto points = world.ReadDebugSnapshot().joints[0];
        Near(ToVec(points.anchor_a), {.30f, -.06f, 0}, 1e-6);
        Near(ToVec(points.anchor_b), {.35f, 0, 0}, 1e-6);
        Near(joint.GetTargetPositionCS(), {.05f, .06f, 0}, 1e-6);
        Near(WorldAccess::BodyAt(world, 1).GetPosition(), {.4f, 0, 0}, 1e-6);
    }
}

TEST(PhysicsWorldTest, EmptyDefinitionAndShapelessKinematicAnchorsRemainUsable) {
    {
        PhysicsWorld empty(Asset({}));
        EXPECT_EQ(empty.Process(SampleAction::kReset, {}, 0, {}, {}), StepResult::kReset);
        EXPECT_EQ(empty.Process(SampleAction::kAdvance, {}, .1, {}, {}), StepResult::kOk);
        EXPECT_TRUE(empty.ReadDebugSnapshot().bodies.empty());
    }
    AssetDesc desc;
    desc.bones.emplace_back().requires_uniform_scale = true;
    auto anchor = Sphere(0, BodyMode::kBone);
    anchor.shape_type = ShapeType::kNone;
    desc.bodies.push_back(anchor);
    PhysicsWorld world(Asset(std::move(desc)));
    auto a = Pose(1);
    ASSERT_EQ(world.Process(SampleAction::kReset, {}, 0, a, {}), StepResult::kReset);
    a[3] = -8;
    ASSERT_EQ(world.Process(SampleAction::kAdvance, {}, .1, a, {}), StepResult::kOk);
    EXPECT_NEAR(world.ReadDebugSnapshot().bodies[0].position[0], .5f, 1e-5f);
}

TEST(PhysicsWorldTest, OverflowedAnimatedBindingIsRejectedBeforeResetWritesOutput) {
    AssetDesc desc;
    desc.bones.resize(2);
    desc.bones[1].parent_index = 0;
    for (auto& bone : desc.bones) bone.requires_uniform_scale = true;
    desc.bodies = {Sphere(1)};
    PhysicsWorld world(Asset(std::move(desc)));
    auto a = Pose(2);
    std::fill_n(a.begin() + 6, 3, 100.f);
    a[14 + 3] = std::numeric_limits<float>::max();
    std::array<float, 7> previous{7, 7, 7, 7, 7, 7, 7};
    EXPECT_EQ(world.Process(SampleAction::kReset, {}, 0, a, previous), StepResult::kSolverFault);
    EXPECT_TRUE(std::ranges::all_of(previous, [](float x) { return x == 7; }));
}

TEST(PhysicsWorldTest, RebuildsDirtyBroadPhaseWithAndWithoutActiveBodies) {
    constexpr unsigned count = 512;
    AssetDesc desc;
    desc.gravity = {};
    for (unsigned i = 0; i < count; ++i) {
        auto body = Sphere(-1);
        body.local_pos[0] = float(i);
        desc.bodies.push_back(body);
    }
    const auto asset = Asset(std::move(desc));
    for (const bool active : {false, true}) {
        SCOPED_TRACE(active);
        PhysicsWorld world(asset);
        auto& system = WorldAccess::System(world);
        auto& api = system.GetBodyInterface();
        if (!active)
            for (unsigned i = 0; i < count; ++i) api.DeactivateBody(WorldAccess::BodyAt(world, i).GetID());
        ASSERT_EQ(system.GetNumActiveBodies(JPH::EBodyType::RigidBody), active ? count : 0);
        const auto id = WorldAccess::BodyAt(world, count - 1).GetID();
        const auto& broadphase = system.GetBroadPhaseQuery();
        for (double dt : {.02, .07, .12, .17}) {
            SCOPED_TRACE(dt);
            api.SetPosition(id, {float(count), 0, 0}, JPH::EActivation::DontActivate);
            api.SetPosition(id, JPH::Vec3::sAxisX(), JPH::EActivation::DontActivate);
            ASSERT_GT(broadphase.GetBounds().mMax.GetX(), float(count - 1));
            EXPECT_EQ(world.Process(SampleAction::kAdvance, {}, dt, {}, {}), StepResult::kOk);
            EXPECT_LT(broadphase.GetBounds().mMax.GetX(), float(count - 1));
        }
    }
}

TEST(PhysicsWorldTest, ContactOverflowAndNonfiniteOutputNeverCommitPartialResults) {
    AssetDesc desc;
    for (int i = 0; i < 9; ++i) {
        desc.bones.emplace_back().requires_uniform_scale = true;
        auto body = Sphere(i);
        body.local_pos = {i * .001f, 0, 0};
        body.non_collision_mask = 0;
        desc.bodies.push_back(body);
    }
    auto asset = Asset(std::move(desc));
    auto a = Pose(9);
    std::vector<float> output(9 * 7);
    PhysicsWorld other(asset, {.max_body_pairs = 256, .max_contact_constraints = 128});
    ASSERT_EQ(other.Process(SampleAction::kReset, {}, 0, a, output), StepResult::kReset);
    {
        PhysicsWorld limited(asset, {.max_body_pairs = 256, .max_contact_constraints = 4});
        limited.SetDebugContactCapture(true);
        ASSERT_EQ(limited.Process(SampleAction::kReset, {}, 0, a, output), StepResult::kReset);
        std::ranges::fill(output, 7);
        EXPECT_EQ(limited.Process(SampleAction::kAdvance, {}, .1, a, output), StepResult::kSolverFault);
        const auto contacts = limited.ReadDebugSnapshot().contacts;
        ASSERT_TRUE(contacts && !contacts->sampled);
        EXPECT_EQ(contacts->observed, std::vector<uint64_t>(9));
        EXPECT_EQ(contacts->touching, contacts->observed);
        EXPECT_TRUE(std::ranges::all_of(output, [](float x) { return x == 7; }));
    }
    ASSERT_EQ(other.Process(SampleAction::kAdvance, {}, .1, a, output), StepResult::kOk);
    // Restore an injected solver velocity at the Update/output boundary. This
    // leaves Jolt's integration intact while exercising the actual result scan.
    auto* motion = WorldAccess::BodyAt(other, 8).GetMotionProperties();
    JPH::StateRecorderImpl saved;
    motion->SaveState(saved);
    auto bytes = saved.GetData();
    const float nan = std::numeric_limits<float>::quiet_NaN();
    std::memcpy(bytes.data(), &nan, sizeof(nan));
    JPH::StateRecorderImpl injected;
    injected.WriteBytes(bytes.data(), bytes.size());
    motion->RestoreState(injected);
    ASSERT_TRUE(std::isnan(WorldAccess::BodyAt(other, 8).GetLinearVelocity().GetX()));
    std::ranges::fill(output, 7);
    EXPECT_FALSE(WorldAccess::Finish(other, a, output));
    EXPECT_TRUE(std::ranges::all_of(output, [](float x) { return x == 7; }));

    AssetDesc tiny;
    tiny.bones.resize(3);
    for (auto& b : tiny.bones) b.requires_uniform_scale = true;
    tiny.bones[2].parent_index = 1;
    tiny.bodies = {Sphere(0), Sphere(2)};
    PhysicsWorld overflow(Asset(std::move(tiny)));
    a = Pose(3);
    output.resize(14);
    ASSERT_EQ(overflow.Process(SampleAction::kReset, {}, 0, a, output), StepResult::kReset);
    // The scale domain rejects this formerly overflowing inverse before Jolt runs.
    std::fill_n(a.begin() + 14 + 6, 3, std::numeric_limits<float>::min());
    auto& second = WorldAccess::BodyAt(overflow, 1);
    WorldAccess::System(overflow).GetBodyInterfaceNoLock().SetPosition(second.GetID(), {10, 0, 0},
                                                                      JPH::EActivation::DontActivate);
    std::ranges::fill(output, 7);
    EXPECT_EQ(overflow.Process(SampleAction::kAdvance, {}, .1, a, output), StepResult::kInvalidInput);
    EXPECT_TRUE(std::ranges::all_of(output, [](float x) { return x == 7; }));
}

TEST(PhysicsWorldTest, DistanceJointConstrainsStretchScalesAndReportsDebug) {
    AssetDesc desc;
    desc.gravity = {0, -9.81f, 0};
    desc.bones.resize(2);
    desc.bones[1].parent_index = 0;
    desc.bones[1].bind_pos_m = {0.2f, 0, 0};
    desc.bones[1].geom_pivot_px = {3.2f, 0, 0};
    for (auto& b : desc.bones) b.requires_uniform_scale = true;

    RigidBodyDesc anchor;
    anchor.bone_index = 0;
    anchor.mode = BodyMode::kBone;
    anchor.shape_type = ShapeType::kNone;
    desc.bodies.push_back(anchor);

    RigidBodyDesc bob = Sphere(1);
    bob.mass = 0.2f;
    desc.bodies.push_back(bob);

    DistanceJointDesc tether;
    tether.body_a = 0;
    tether.body_b = 1;
    tether.spring_mode = SpringMode::kFrequency;
    tether.min_distance = 0.1f;
    tether.max_distance = 0.25f;
    tether.spring_p1 = 6.0f;
    tether.spring_p2 = 1.0f;
    tether.disable_collisions = true;
    desc.distance_joints.push_back(tether);

    PhysicsWorld world(Asset(std::move(desc)));
    world.SetDebugContactCapture(true);
    auto a = Pose(2);
    std::array<float, 7> output{};
    ASSERT_EQ(world.Process(SampleAction::kReset, {}, 0, a, output), StepResult::kReset);
    for (int step = 0; step < 30; ++step) {
        ASSERT_EQ(world.Process(SampleAction::kAdvance, {}, 1.0 / 60.0, a, output), StepResult::kOk);
    }
    const auto snap = world.ReadDebugSnapshot();
    ASSERT_EQ(snap.distance_joints.size(), 1);
    EXPECT_TRUE(snap.distance_joints[0].enabled);
    const auto& pa = snap.distance_joints[0].anchor_a;
    const auto& pb = snap.distance_joints[0].anchor_b;
    const float dist = std::sqrt((pa[0] - pb[0]) * (pa[0] - pb[0]) + (pa[1] - pb[1]) * (pa[1] - pb[1]) +
                                 (pa[2] - pb[2]) * (pa[2] - pb[2]));
    EXPECT_LT(dist, 0.35f);

    // Rescaling scales both distance bounds.
    std::fill_n(a.begin() + 6, 3, 2.0f);
    ASSERT_EQ(world.Process(SampleAction::kAdvance, {}, 1.0 / 60.0, a, output), StepResult::kOk);
    const auto scaled = world.ReadDebugSnapshot();
    EXPECT_FLOAT_EQ(scaled.distance_joints[0].min_distance, 0.2f);
    EXPECT_FLOAT_EQ(scaled.distance_joints[0].max_distance, 0.5f);
}

TEST(PhysicsWorldTest, Mode2ChildFollowsRotatedDynamicParentUnderNonuniformScale) {
    AssetDesc desc;
    desc.gravity = {};
    desc.bones.resize(4);
    for (int i = 0; i < 4; ++i) {
        desc.bones[i].parent_index = i - 1;
        desc.bones[i].requires_uniform_scale = true;
    }
    desc.bones[2].geom_pivot_px = {0, 16, 0};
    desc.bones[3].geom_pivot_px = {0, 32, 0};
    desc.bodies = {Sphere(1, BodyMode::kPhysicsBone), Sphere(3, BodyMode::kPhysicsBone)};
    PhysicsWorld world(Asset(std::move(desc)));
    auto pose = Pose(4);
    pose[6] = 2;
    pose[7] = 0.5f;
    std::array<float, 14> output{};
    ASSERT_EQ(world.Process(SampleAction::kReset, {}, 0, pose, output), StepResult::kReset);
    auto& body = WorldAccess::BodyAt(world, 0);
    WorldAccess::System(world).GetBodyInterfaceNoLock().SetRotation(
        body.GetID(), JPH::Quat::sRotation(JPH::Vec3::sAxisZ(), JPH::JPH_PI / 2), JPH::EActivation::Activate);
    ASSERT_EQ(world.Process(SampleAction::kAdvance, {}, 0.01, pose, output), StepResult::kOk);
    // The rendered pivot is S(2, 0.5, 1) * Rz(90deg) * (0, 2, 0), including the animated spacer.
    const auto child = WorldAccess::BodyAt(world, 1).GetPosition();
    EXPECT_NEAR(child.GetX(), -4.f, 1e-4f);
    EXPECT_NEAR(child.GetY(), 0.f, 1e-4f);
}

TEST(PhysicsWorldTest, NonUniformAncestorScaleDegradesForMode2AndDiagnosesMode1OrNegative) {
    AssetDesc desc;
    desc.gravity = {0, -9.81f, 0};
    desc.bones.resize(2);
    desc.bones[1].parent_index = 0;
    desc.bones[1].bind_pos_m = {0, 1.0f, 0};
    desc.bones[1].geom_pivot_px = {0, 16.0f, 0};
    for (auto& b : desc.bones) b.requires_uniform_scale = true;

    RigidBodyDesc torso;
    torso.bone_index = 0;
    torso.mode = BodyMode::kBone;
    torso.shape_type = ShapeType::kSphere;
    torso.shape_params = {0.2f, 0, 0};
    desc.bodies.push_back(torso);

    RigidBodyDesc hair = Sphere(1);
    hair.mode = BodyMode::kPhysicsBone;
    desc.bodies.push_back(hair);

    PhysicsWorld world(Asset(std::move(desc)));
    world.SetDebugContactCapture(true);
    auto a = Pose(2);
    a[6] = 1.2f;
    a[7] = 0.8f;
    a[8] = 1.2f;
    std::array<float, 7> output{};
    ASSERT_EQ(world.Process(SampleAction::kReset, {}, 0, a, output), StepResult::kReset);
    EXPECT_EQ(world.LastInvalidInput().reason, InvalidInputReason::kNone);
    ASSERT_EQ(world.Process(SampleAction::kAdvance, {}, 1.0 / 60.0, a, output), StepResult::kOk);
    // Child attachment follows exact non-uniformly scaled ancestor Y=0.8m.
    EXPECT_NEAR(world.ReadDebugSnapshot().bodies[1].position[1], 0.8f, 1e-4f);

    // Negative scale is still rejected with exact source bone diagnostic.
    a[7] = -1.0f;
    EXPECT_EQ(world.Process(SampleAction::kAdvance, {}, 1.0 / 60.0, a, output), StepResult::kInvalidInput);
    EXPECT_EQ(world.LastInvalidInput().reason, InvalidInputReason::kNegativeScale);
    EXPECT_EQ(world.LastInvalidInput().bone_index, 0);

    // Extreme anisotropic cancellation [1000, 0.001, 1] is rejected as out-of-range at root bone 0.
    a = Pose(2);
    a[6] = 1000.0f;
    a[7] = 0.001f;
    a[8] = 1.0f;
    EXPECT_EQ(world.Process(SampleAction::kAdvance, {}, 1.0 / 60.0, a, output), StepResult::kInvalidInput);
    EXPECT_EQ(world.LastInvalidInput().reason, InvalidInputReason::kScaleOutOfRange);
    EXPECT_EQ(world.LastInvalidInput().bone_index, 0);

    // Mode 1 child still rejects positive non-uniform ancestor scale with exact source bone diagnostic.
    AssetDesc mode1_desc;
    mode1_desc.bones.resize(2);
    mode1_desc.bones[1].parent_index = 0;
    for (auto& b : mode1_desc.bones) b.requires_uniform_scale = true;
    mode1_desc.bodies = {Sphere(1, BodyMode::kPhysics)};
    PhysicsWorld mode1_world(Asset(std::move(mode1_desc)));
    a = Pose(2);
    a[6] = 1.2f;
    a[7] = 0.8f;
    a[8] = 1.2f;
    EXPECT_EQ(mode1_world.Process(SampleAction::kReset, {}, 0, a, output), StepResult::kInvalidInput);
    EXPECT_EQ(mode1_world.LastInvalidInput().reason, InvalidInputReason::kNonUniformScale);
    EXPECT_EQ(mode1_world.LastInvalidInput().bone_index, 0);
}
}  // namespace
}  // namespace ysm::physics
