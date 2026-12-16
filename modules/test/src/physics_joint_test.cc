#include "physics_test_access.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <numbers>

#include <Jolt/Physics/Collision/ContactListener.h>
#include <gtest/gtest.h>

namespace ysm::physics {
namespace {
constexpr double kDegrees = 180.0 / std::numbers::pi;
constexpr float Rad(double degrees) { return static_cast<float>(degrees / kDegrees); }

class PhysicsJoints : public ::testing::Test {
   public:
    static void SetUpTestSuite() { InitializePhysics(); }
};

struct Scene {
    explicit Scene(AssetDesc desc, std::vector<float> values = {})
        : attributes(14 * desc.bones.size()), asset(std::make_shared<PhysicsAsset>(std::move(desc))),
          world(asset), output(7 * asset->DynamicBoneIndices().size()), parameters(std::move(values)) {
        for (size_t offset = 0; offset < attributes.size(); offset += 14)
            std::fill_n(attributes.begin() + offset + 6, 3, 1.0f);
        EXPECT_EQ(world.Process(SampleAction::kReset, {}, 0, attributes, output, parameters), StepResult::kReset);
    }

    void Step(size_t count, double dt = 1.0 / 60.0) {
        for (size_t i = 0; i < count; ++i)
            ASSERT_EQ(world.Process(SampleAction::kAdvance, {}, dt, attributes, output, parameters), StepResult::kOk);
    }

    JPH::Body& Body(size_t index) { return WorldAccess::BodyAt(world, index); }
    JPH::PhysicsSystem& System() { return WorldAccess::System(world); }
    void OrientChild(JPH::QuatArg rotation) {
        System().GetBodyInterfaceNoLock().SetRotation(Body(1).GetID(), rotation, JPH::EActivation::Activate);
    }

    std::vector<float> attributes;
    std::shared_ptr<PhysicsAsset> asset;
    PhysicsWorld world;
    std::vector<float> output;
    std::vector<float> parameters;
};

AssetDesc Pair() {
    AssetDesc desc;
    desc.gravity = {};
    desc.bones.resize(2);
    for (auto& bone : desc.bones) bone.requires_uniform_scale = true;
    desc.bodies.resize(2);
    desc.bodies[0].mode = BodyMode::kBone;
    desc.bodies[0].shape_type = ShapeType::kNone;
    desc.bodies[0].bone_index = 0;
    desc.bodies[1].bone_index = 1;
    desc.bodies[1].shape_params[0] = 0.1f;
    auto& joint = desc.joints.emplace_back();
    joint.body_b = 1;
    joint.disable_collisions = true;
    joint.rot_limit = {-Rad(180), Rad(180), -Rad(30), Rad(30), -Rad(30), Rad(30)};
    return desc;
}

AssetDesc ParentPair() {
    auto desc = Pair();
    desc.bones[1].parent_index = 0;
    return desc;
}

JPH::Quat AuthorRotation(Scene& scene, const JointDesc& joint) {
    const auto a = scene.Body(joint.body_a).GetRotation() * ToQuat(joint.local_frame_a);
    const auto b = scene.Body(joint.body_b).GetRotation() * ToQuat(joint.local_frame_b);
    return a.Conjugated() * b;
}

struct Angles {
    double twist, y, z, cone;
};

// The oracle recovers the contract coordinates in double precision, including
// the primary-axis angle measured directly from the rotated X vector.
Angles Measure(JPH::QuatArg q) {
    const double x = q.GetX(), y = q.GetY(), z = q.GetZ(), w = q.GetW();
    const double norm = std::hypot(x, w);
    const double swing_y = norm == 0 ? y : (w * y - x * z) / norm;
    const double swing_z = norm == 0 ? z : (w * z + x * y) / norm;
    const double twist = norm == 0 ? 0.0 : std::remainder(2 * std::atan2(x, w) * kDegrees, 360.0);
    const auto axis = q.RotateAxisX();
    return {twist, 2 * std::atan2(swing_y, norm) * kDegrees, 2 * std::atan2(swing_z, norm) * kDegrees,
            std::atan2(std::hypot(axis.GetY(), axis.GetZ()), axis.GetX()) * kDegrees};
}

using PyramidDegrees = std::array<double, 6>;

bool InPyramid(JPH::QuatArg q, const PyramidDegrees& limits) {
    constexpr double kTolerance = 0.001;
    const auto contains = [&](const Angles& angles) {
        const auto in_range = [&](double angle, size_t axis) {
            return angle >= limits[axis] - kTolerance &&
                   angle <= limits[axis + 1] + kTolerance;
        };
        return in_range(angles.twist, 0) && in_range(angles.y, 2) &&
               in_range(angles.z, 4);
    };
    return contains(Measure(q)) || contains(Measure(-q));
}

AssetDesc PairWithPyramidLimits(const PyramidDegrees& limits) {
    auto desc = Pair();
    std::ranges::transform(limits, desc.joints[0].rot_limit.begin(), Rad);
    return desc;
}

TEST_F(PhysicsJoints, DebugAnglesDistinguishPyramidConeAndExactReverse) {
    for (const auto type : {RotationLimit::kSwingTwist, RotationLimit::kCone}) {
        auto desc = PairWithPyramidLimits({-150, 160, -25, 170, -15, 30});
        desc.joints[0].rot_limit_type = type;
        if (type == RotationLimit::kCone) desc.joints[0].rot_limit = {-Rad(150), Rad(160), Rad(80)};
        Scene scene(std::move(desc));
        const auto swing = JPH::Quat(0, std::tan(Rad(-15) / 2), std::tan(Rad(25) / 2), 1).Normalized();
        const auto twist = JPH::Quat::sRotation(JPH::Vec3::sAxisX(), Rad(-35));
        for (const auto pose : {swing * twist, -(swing * twist)}) {
            scene.OrientChild(pose);
            const auto debug = scene.world.ReadDebugSnapshot().joints[0];
            EXPECT_NEAR(debug.twist, Rad(-35), 1e-6f);
            EXPECT_NEAR(debug.axis_angle, Rad(Measure(pose).cone), 1e-6f);
            if (type == RotationLimit::kSwingTwist) {
                EXPECT_NEAR(debug.swing_y, Rad(-15), 1e-6f);
                EXPECT_NEAR(debug.swing_z, Rad(25), 1e-6f);
            } else {
                EXPECT_TRUE(std::isnan(debug.swing_y));
                EXPECT_TRUE(std::isnan(debug.swing_z));
            }
        }
        scene.OrientChild(JPH::Quat::sRotation(JPH::Vec3::sAxisY(), Rad(175)) * twist);
        const auto near = scene.world.ReadDebugSnapshot().joints[0];
        EXPECT_NEAR(near.twist, Rad(-35), 1e-6f);
        EXPECT_NEAR(near.axis_angle, Rad(175), 1e-6f);
        if (type == RotationLimit::kSwingTwist) EXPECT_NEAR(near.swing_y, Rad(175), 1e-6f);
        scene.OrientChild(JPH::Quat(0, 1, 0, 0) * twist);
        const auto reversed = scene.world.ReadDebugSnapshot().joints[0];
        EXPECT_TRUE(std::isnan(reversed.twist));
        EXPECT_TRUE(std::isnan(reversed.swing_y));
        EXPECT_TRUE(std::isnan(reversed.swing_z));
        EXPECT_FLOAT_EQ(reversed.axis_angle, Rad(180));
    }
}

TEST_F(PhysicsJoints, DebugGeometryFollowsInstalledAnchorsAndCompletedAnimationTarget) {
    auto desc = ParentPair();
    desc.bodies[1].shape_type = ShapeType::kBox;
    desc.bodies[1].shape_params = {.02f, .03f, .04f};
    desc.bodies[1].mode = BodyMode::kPhysicsBone;
    auto& authored = desc.joints[0];
    authored.local_anchor_a = {.1f, 0, 0};
    authored.local_anchor_b = {0, .08f, 0};
    authored.target_pose = TargetPose::kAnimation;
    authored.local_frame_a = ToArray(JPH::Quat::sRotation(JPH::Vec3::sAxisX(), Rad(90)));
    Scene scene(std::move(desc));
    EntityRootTransform root{{1.e7, -1.e7, 1.e7}, ToArray(JPH::Quat::sRotation(JPH::Vec3::sAxisZ(), Rad(40)))};
    std::fill_n(scene.attributes.begin() + 6, 3, 2.f);
    std::fill_n(scene.attributes.begin() + 14 + 6, 3, .25f);
    scene.attributes[14 + 1] = Rad(60);
    ASSERT_EQ(scene.world.Process(SampleAction::kReset, root, 0, scene.attributes, scene.output), StepResult::kReset);
    auto snapshot = scene.world.ReadDebugSnapshot();
    const auto expect = [](const Float3& actual, const Float3& wanted) {
        for (size_t i = 0; i < actual.size(); ++i) EXPECT_NEAR(actual[i], wanted[i], 1e-6f);
    };
    EXPECT_EQ(snapshot.bodies[1].mode, BodyMode::kPhysicsBone);
    EXPECT_FLOAT_EQ(snapshot.bodies[1].effective_scale, .5f);
    expect(snapshot.bodies[1].shape_params, {.01f, .015f, .02f});
    auto debug = snapshot.joints[0];
    EXPECT_EQ(debug.hard_limit_child, 1);
    EXPECT_TRUE(debug.enabled);
    expect(debug.anchor_a, {.2f, 0, 0});
    expect(debug.anchor_b, {0, .04f, 0});
    expect(ToArray(ToQuat(debug.frame_a).RotateAxisY()), {0, 0, 1});
    expect(debug.animation_target_axis, {.5f, 0, -std::sqrt(.75f)});

    ASSERT_EQ(scene.world.Process(SampleAction::kAdvance, root, .01, scene.attributes, scene.output), StepResult::kOk);
    debug = scene.world.ReadDebugSnapshot().joints[0];
    const auto& live = WorldAccess::JointAt(scene.world, 0);
    expect(debug.animation_target_axis,
           ToArray((ToQuat(debug.frame_a) * live.GetTargetOrientationCS()).RotateAxisX()));
    scene.attributes[14 + 1] = Rad(-45);
    ASSERT_EQ(scene.world.Process(SampleAction::kReset, root, 0, scene.attributes, scene.output), StepResult::kReset);
    const float diagonal = std::sqrt(.5f);
    expect(scene.world.ReadDebugSnapshot().joints[0].animation_target_axis, {diagonal, 0, diagonal});

    std::fill_n(scene.attributes.begin() + 14 + 6, 3, 0.f);
    ASSERT_EQ(scene.world.Process(SampleAction::kAdvance, root, .01, scene.attributes, scene.output), StepResult::kOk);
    snapshot = scene.world.ReadDebugSnapshot();
    debug = snapshot.joints[0];
    EXPECT_FALSE(debug.enabled);
    EXPECT_TRUE(std::isnan(debug.twist));
    EXPECT_TRUE(std::isnan(debug.axis_angle));
    EXPECT_TRUE(std::isnan(debug.animation_target_axis[0]));
    EXPECT_EQ(snapshot.bodies[1].shape_params, Float3{});
    expect(debug.anchor_b, snapshot.bodies[1].position);
}

TEST_F(PhysicsJoints, DiagonalPyramidNarrowedPyramidAndRoundCone) {
    const float diagonal = static_cast<float>(std::tan(12.5 / kDegrees));
    const auto start = JPH::Quat(0, diagonal, diagonal, 1).Normalized();
    const auto solve = [&](float y_max, RotationLimit type) {
        auto desc = Pair();
        auto& joint = desc.joints[0];
        joint.rot_limit_type = type;
        if (type == RotationLimit::kCone) {
            joint.rot_limit[2] = Rad(30);
        } else {
            joint.rot_limit[3] = y_max;
        }
        Scene scene(std::move(desc));
        scene.OrientChild(start);
        scene.Step(60);
        return Measure(scene.Body(1).GetRotation());
    };
    const auto pyramid = solve(Rad(30), RotationLimit::kSwingTwist);
    const auto narrowed = solve(Rad(20), RotationLimit::kSwingTwist);
    const auto cone = solve(Rad(30), RotationLimit::kCone);
    EXPECT_NEAR(pyramid.twist, 0, 0.001);
    EXPECT_NEAR(pyramid.y, 25, 0.001);
    EXPECT_NEAR(pyramid.z, 25, 0.001);
    EXPECT_NEAR(pyramid.cone, 34.8, 0.1);
    EXPECT_NEAR(narrowed.y, 20, 0.01);
    EXPECT_NEAR(cone.cone, 30, 0.01);
    RecordProperty("diagonal_cone_before_deg", ::testing::PrintToString(pyramid.cone));
    RecordProperty("narrowed_pyramid_y_deg", ::testing::PrintToString(narrowed.y));
    RecordProperty("diagonal_cone_after_deg", ::testing::PrintToString(cone.cone));
}

AssetDesc LoadedCone() {
    auto desc = ParentPair();
    desc.gravity = {0, -9.81f, 0};
    desc.bodies[1].mode = BodyMode::kPhysicsBone;
    desc.bodies[1].local_pos = {.2f, 0, 0};
    auto& joint = desc.joints[0];
    joint.local_anchor_b = {-.2f, 0, 0};
    joint.rot_limit_type = RotationLimit::kCone;
    joint.rot_limit = {-Rad(180), Rad(180), Rad(25)};
    return desc;
}

TEST_F(PhysicsJoints, LoadedConeRemainsBoundedAfterPointConstraintAndMode2Alignment) {
    Scene scene(LoadedCone());
    scene.Step(180);
    double minimum = 180, maximum = 0;
    for (int i = 0; i < 60; ++i) {
        scene.Step(1);
        const auto angle = Measure(scene.Body(1).GetRotation()).cone;
        minimum = std::min(minimum, angle);
        maximum = std::max(maximum, angle);
        const auto snapshot = scene.world.ReadDebugSnapshot();
        EXPECT_LT((ToVec(snapshot.joints[0].anchor_a) - ToVec(snapshot.joints[0].anchor_b)).Length(), 2e-6f);
        for (int axis = 0; axis < 3; ++axis) EXPECT_EQ(scene.output[axis], 0.f);
    }
    EXPECT_NEAR(minimum, 25, 0.001);
    EXPECT_LE(maximum, 25.00002);
    RecordProperty("steady_peak_deg", ::testing::PrintToString(maximum));
}

TEST_F(PhysicsJoints, LoadedMode2ConeTracksGradualAndSuddenTightening) {
    for (int hz : {60, 10}) {
        SCOPED_TRACE(hz);
        auto desc = LoadedCone();
        desc.slots = {{ParameterField::kConeHalfAngle}};
        Scene scene(std::move(desc), {Rad(60)});
        const auto angle = [&] {
            const auto parent = scene.Body(0).GetRotation().RotateAxisX();
            const auto child = scene.Body(1).GetRotation().RotateAxisX();
            return std::acos(std::clamp(double(parent.Dot(child)), -1.0, 1.0)) * kDegrees;
        };
        const double dt = 1.0 / hz;
        scene.Step(3 * hz, dt);
        ASSERT_NEAR(angle(), 60, .01);
        for (int frame = 1; frame <= hz; ++frame) {
            const double limit = 60 - 15.0 * frame / hz;
            scene.parameters[0] = Rad(limit);
            scene.Step(1, dt);
            EXPECT_NEAR(angle(), limit, .01);
        }
        scene.parameters[0] = Rad(25);
        scene.Step(1, dt);
        EXPECT_LE(angle(), 25.01);
        scene.Step(3 * hz, dt);
        for (int frame = 0; frame < 60; ++frame) {
            scene.Step(1, dt);
            EXPECT_NEAR(angle(), 25, .01);
            const auto anchor = scene.Body(1).GetPosition() - scene.Body(1).GetRotation().RotateAxisX() * .2f;
            EXPECT_LE((anchor - scene.Body(0).GetPosition()).Length(), 1e-5f);
        }
    }
}

TEST_F(PhysicsJoints, OnlyTheBoneParentCanProjectItsChildInEitherEndpointOrder) {
    for (bool reverse : {false, true}) {
        SCOPED_TRACE(reverse);
        auto desc = ParentPair();
        desc.bones.push_back(desc.bones[1]);
        desc.bodies.push_back(desc.bodies[1]);
        desc.bodies[2].bone_index = 2;
        auto parent = desc.joints.front();
        auto sibling = parent;
        sibling.body_a = 1;
        sibling.body_b = 2;
        auto second = parent;
        second.body_b = 2;
        const auto frame_a = JPH::Quat::sRotation(JPH::Vec3::sAxisZ(), Rad(39));
        const auto frame_b = JPH::Quat::sRotation(JPH::Vec3::sAxisY(), Rad(-27));
        parent.local_frame_a = ToArray(frame_a);
        parent.local_frame_b = ToArray(frame_b);
        desc.bodies[1].local_rot = ToArray(frame_a * frame_b.Conjugated());
        sibling.local_frame_a = ToArray(frame_b * frame_a.Conjugated());
        // Only twist is out of range for the initial pose. Its window changes sign in the inverse frame.
        parent.rot_limit = {-Rad(12), Rad(20), -Rad(30), Rad(30), -Rad(30), Rad(30)};
        if (reverse) {
            std::swap(sibling.body_a, sibling.body_b);
            std::swap(sibling.local_frame_a, sibling.local_frame_b);
            std::swap(parent.body_a, parent.body_b);
            std::swap(parent.local_frame_a, parent.local_frame_b);
            parent.rot_limit[0] = -Rad(20);
            parent.rot_limit[1] = Rad(12);
            desc.joints = {sibling, second, parent};
        } else {
            desc.joints = {parent, second, sibling};
        }
        Scene scene(std::move(desc));
        const auto twist = JPH::Quat::sRotation(JPH::Vec3::sAxisX(), Rad(70));
        scene.OrientChild(frame_a * twist * frame_b.Conjugated());
        const auto before = AuthorRotation(scene, parent);
        EXPECT_NEAR(Measure(before).twist, reverse ? -70 : 70, .0001);
        EXPECT_FALSE(WorldAccess::JointAt(scene.world, reverse ? 0 : 2).SolveHardAngularPositionLimit());
        EXPECT_NEAR(std::abs(before.Dot(AuthorRotation(scene, parent))), 1, 1e-6);
        EXPECT_TRUE(WorldAccess::JointAt(scene.world, reverse ? 2 : 0).SolveHardAngularPositionLimit());
        EXPECT_NEAR(Measure(AuthorRotation(scene, parent)).twist, reverse ? -20 : 20, .0001);
        EXPECT_EQ(scene.Body(0).GetRotation(), JPH::Quat::sIdentity());
        EXPECT_EQ(scene.Body(2).GetRotation(), JPH::Quat::sIdentity());
    }
}

TEST_F(PhysicsJoints, BoundChildProjectsOnlyAgainstItsClosestBoundAncestor) {
    enum class Topology { SeparateRoots, UnboundLink, CloserBoundLink };
    for (const auto topology : {Topology::SeparateRoots, Topology::UnboundLink, Topology::CloserBoundLink}) {
        SCOPED_TRACE(static_cast<int>(topology));
        auto desc = Pair();
        if (topology != Topology::SeparateRoots) {
            auto& child = desc.bones.emplace_back(desc.bones[1]);
            desc.bones[1].parent_index = 0;
            child.parent_index = 1;
            desc.bodies[1].bone_index = 2;
        }
        if (topology == Topology::CloserBoundLink) {
            auto nearest = desc.bodies[0];
            nearest.bone_index = 1;
            desc.bodies.push_back(nearest);
        }
        const bool is_parent = topology == Topology::UnboundLink;
        const auto joint = desc.joints.front();
        Scene scene(std::move(desc));
        scene.OrientChild(JPH::Quat::sRotation(JPH::Vec3::sAxisY(), Rad(70)));
        auto& installed = WorldAccess::JointAt(scene.world, 0);
        EXPECT_EQ(installed.SolveHardAngularPositionLimit(), is_parent);
        EXPECT_NEAR(Measure(AuthorRotation(scene, joint)).y, is_parent ? 30 : 70, .0001);
        scene.Step(120);
        EXPECT_NEAR(Measure(AuthorRotation(scene, joint)).y, 30, .001);
    }
}

TEST_F(PhysicsJoints, ParentCandidatesCountAuthoredRowsIncludingDuplicates) {
    for (bool bound : {false, true}) {
        enum class Candidates { Single, SameBodies, DifferentAnchors };
        for (const auto candidates : {Candidates::Single, Candidates::SameBodies, Candidates::DifferentAnchors}) {
            SCOPED_TRACE(::testing::Message() << bound << ' ' << static_cast<int>(candidates));
            auto desc = ParentPair();
            if (bound) {
                desc.bodies[1].mode = BodyMode::kPhysicsBone;
            } else {
                desc.bodies[1].bone_index = -1;
            }
            const bool unique = candidates == Candidates::Single;
            if (!unique) {
                auto second = desc.joints.front();
                if (candidates == Candidates::DifferentAnchors) {
                    desc.bodies.push_back(desc.bodies[0]);
                    second.body_a = 2;
                }
                // The first row still qualifies as a C2 Mode 2 pivot lock.
                second.trans_min = {-.02f, 0, 0};
                second.trans_max = {.02f, 0, 0};
                std::swap(second.body_a, second.body_b);
                desc.joints.push_back(second);
            }
            const auto joints = desc.joints;
            Scene scene(std::move(desc));
            scene.OrientChild(JPH::Quat::sRotation(JPH::Vec3::sAxisY(), Rad(70)));
            for (size_t i = 0; i < joints.size(); ++i) {
                EXPECT_EQ(WorldAccess::JointAt(scene.world, i).SolveHardAngularPositionLimit(), unique);
                EXPECT_NEAR(std::abs(Measure(AuthorRotation(scene, joints[i])).y), unique ? 30 : 70, .0001);
            }
            scene.Step(120);
            for (const auto& joint : joints) {
                EXPECT_LE(std::abs(Measure(AuthorRotation(scene, joint)).y), 30.001);
            }
        }
    }
}

TEST_F(PhysicsJoints, SiblingLimitTransmitsAngularCorrectionToBothBodies) {
    auto desc = ParentPair();
    desc.bones.push_back(desc.bones[1]);
    desc.bodies.push_back(desc.bodies[1]);
    desc.bodies[2].bone_index = 2;
    auto& sibling = desc.joints[0];
    sibling.body_a = 1;
    sibling.body_b = 2;
    const auto joint = sibling;
    Scene scene(std::move(desc));
    scene.OrientChild(JPH::Quat::sRotation(JPH::Vec3::sAxisY(), Rad(70)));
    EXPECT_FALSE(WorldAccess::JointAt(scene.world, 0).SolveHardAngularPositionLimit());
    scene.Step(120);
    EXPECT_NEAR(Measure(AuthorRotation(scene, joint)).y, -30, .001);
    EXPECT_NEAR(Measure(scene.Body(1).GetRotation()).y, 50, .001);
    EXPECT_NEAR(Measure(scene.Body(2).GetRotation()).y, 20, .001);
}

TEST_F(PhysicsJoints, AReversedDynamicTreeEdgeMovesOnlyTheDescendant) {
    auto desc = ParentPair();
    desc.bones.push_back(desc.bones[1]);
    desc.bones[2].parent_index = 1;
    desc.bodies.push_back(desc.bodies[1]);
    desc.bodies[2].bone_index = 2;
    auto root = desc.joints[0];
    root.rot_limit = {-Rad(20), Rad(20), -Rad(30), Rad(30), -Rad(30), Rad(30)};
    auto leaf = root;
    leaf.body_a = 2;
    leaf.body_b = 1;
    desc.joints = {leaf, root};
    Scene scene(std::move(desc));
    scene.OrientChild(JPH::Quat::sRotation(JPH::Vec3::sAxisX(), Rad(70)));
    auto& first = WorldAccess::JointAt(scene.world, 1);
    auto& second = WorldAccess::JointAt(scene.world, 0);
    ASSERT_LT(first.GetConstraintPriority(), second.GetConstraintPriority());
    ASSERT_TRUE(first.SolveHardAngularPositionLimit());
    scene.System().GetBodyInterfaceNoLock().SetRotation(scene.Body(2).GetID(),
        JPH::Quat::sRotation(JPH::Vec3::sAxisX(), Rad(-70)), JPH::EActivation::Activate);
    ASSERT_TRUE(second.SolveHardAngularPositionLimit());
    EXPECT_NEAR(Measure(scene.Body(1).GetRotation()).twist, 20, .00002);
    EXPECT_NEAR(Measure(scene.Body(2).GetRotation()).twist, 0, .00002);
}

TEST_F(PhysicsJoints, ConeTwistAndFullLockRotateAroundTheChildAnchor) {
    for (auto mode : {BodyMode::kPhysics, BodyMode::kPhysicsBone}) {
        for (float twist_limit : {0.f, Rad(.01), Rad(20)}) {
            auto desc = ParentPair();
            desc.bodies[1].mode = mode;
            desc.bodies[1].local_pos = {0, -.2f, 0};
            auto& joint = desc.joints[0];
            joint.local_anchor_b = {0, .2f, 0};
            joint.rot_limit_type = RotationLimit::kCone;
            joint.rot_limit = {-twist_limit, twist_limit, twist_limit == 0.f ? 0.f : Rad(30)};
            Scene scene(std::move(desc));
            scene.OrientChild(JPH::Quat::sRotation(JPH::Vec3::sAxisX(), Rad(70)));
            auto& row = WorldAccess::JointAt(scene.world, 0);
            const auto anchor = [&] { return scene.Body(1).GetCenterOfMassTransform() *
                                            row.GetConstraintToBody2Matrix().GetTranslation(); };
            const auto before = anchor();
            EXPECT_TRUE(row.SolveHardAngularPositionLimit());
            EXPECT_LT((anchor() - before).Length(), 1e-6f);
            EXPECT_NEAR(Measure(scene.Body(1).GetRotation()).twist, twist_limit * kDegrees, .00002);
            scene.Step(1, .1);
            EXPECT_LE(std::abs(Measure(scene.Body(1).GetRotation()).twist), twist_limit * kDegrees + .00002);
        }
    }
}

TEST_F(PhysicsJoints, FullyLockedAnglesUseSwingTimesTwistInTheProjectedBindFrames) {
    const auto a = JPH::Quat::sRotation(JPH::Vec3::sAxisZ(), Rad(39));
    const auto b = JPH::Quat::sRotation(JPH::Vec3::sAxisY(), Rad(-27));
    for (double twist : {0.0, -37.0}) {
        SCOPED_TRACE(twist);
        auto desc = Pair();
        auto& joint = desc.joints[0];
        desc.bodies[1].local_rot = ToArray(a * b.Conjugated());
        joint.local_frame_a = ToArray(a);
        joint.local_frame_b = ToArray(b);
        joint.rot_limit = {Rad(twist), Rad(twist), Rad(30), Rad(30), Rad(30), Rad(30)};
        Scene scene(std::move(desc));
        scene.Step(90);
        const auto angles = Measure(a.Conjugated() * scene.Body(1).GetRotation() * b);
        EXPECT_NEAR(angles.twist, twist, 0.002);
        EXPECT_NEAR(angles.y, 30, 0.002);
        EXPECT_NEAR(angles.z, 30, 0.002);
    }

    auto desc = Pair();
    desc.joints[0].rot_limit_type = RotationLimit::kCone;
    desc.joints[0].rot_limit = {Rad(-47), Rad(-47), 0};
    Scene cone(std::move(desc));
    cone.Step(90);
    const auto locked = Measure(cone.Body(1).GetRotation());
    EXPECT_NEAR(locked.twist, -47, 0.002);
    EXPECT_NEAR(locked.cone, 0, 0.002);
}

TEST_F(PhysicsJoints, TinyAndNearlyFreeAuthorIntervalsRetainTheirWidths) {
    for (auto type : {RotationLimit::kSwingTwist, RotationLimit::kCone}) {
        auto desc = Pair();
        auto& joint = desc.joints[0];
        joint.rot_limit_type = type;
        joint.rot_limit = {-Rad(179.8), Rad(179.8), -Rad(0.25), Rad(0.25), -Rad(0.25), Rad(0.25)};
        if (type == RotationLimit::kCone) joint.rot_limit[2] = Rad(0.25);
        Scene scene(std::move(desc));
        const auto swing = JPH::Quat::sRotation(JPH::Vec3::sAxisY(), Rad(0.15));
        scene.OrientChild(swing * JPH::Quat::sRotation(JPH::Vec3::sAxisX(), Rad(179.95)));
        scene.Step(60);
        const auto angles = Measure(scene.Body(1).GetRotation());
        EXPECT_NEAR(angles.y, 0.15, 0.002);
        EXPECT_NEAR(angles.twist, 179.8, 0.003);
        scene.OrientChild(JPH::Quat::sRotation(JPH::Vec3::sAxisY(), Rad(0.4)));
        scene.Step(60);
        EXPECT_NEAR(Measure(scene.Body(1).GetRotation()).y, 0.25, 0.002);
    }

    auto desc = Pair();
    desc.joints[0].rot_limit_type = RotationLimit::kCone;
    desc.joints[0].rot_limit = {-Rad(180), Rad(180), Rad(179.99)};
    Scene scene(std::move(desc));
    scene.OrientChild(JPH::Quat(0, 1, 0, 0));
    scene.Step(60);
    EXPECT_NEAR(Measure(scene.Body(1).GetRotation()).cone, 179.99, 0.002);
}

TEST_F(PhysicsJoints, ForcedReversedPyramidPublishesFinitePoseAndVelocity) {
    constexpr PyramidDegrees limits[] = {
        {0, 0, 180, 180, 30, 45},
        {0, 0, -45, -30, -180, -180},
        {20, 20, 180, 180, 0, 0},
        {-10, 10, -180, -180, -15, 15},
        {0, 0, 180, 180, 30, 180},
        {0, 0, 180, 180, -180, -180},
    };
    constexpr float h = std::numbers::sqrt2_v<float> / 2;
    const JPH::Quat reversed(0, h, -h, 0);
    for (const auto& angles : limits) {
        SCOPED_TRACE(::testing::PrintToString(angles));
        for (bool parent_edge : {false, true}) {
            for (const auto start : {reversed, -reversed, JPH::Quat::sIdentity()}) {
                auto desc = PairWithPyramidLimits(angles);
                if (parent_edge) desc.bones[1].parent_index = 0;
                Scene scene(std::move(desc));
                scene.OrientChild(start);
                EXPECT_EQ(scene.Body(1).GetRotation(), start);
                for (int frame = 0; frame < 135; ++frame) {
                    scene.Step(1);
                    EXPECT_TRUE(std::ranges::all_of(scene.output, [](float value) {
                        return std::isfinite(value);
                    }));
                    const auto& moving = scene.Body(1);
                    EXPECT_TRUE(moving.GetRotation().IsNormalized());
                    EXPECT_TRUE(std::isfinite(moving.GetPosition().LengthSq()));
                    EXPECT_TRUE(std::isfinite(moving.GetLinearVelocity().LengthSq()));
                    EXPECT_TRUE(std::isfinite(moving.GetAngularVelocity().LengthSq()));
                }
            }
        }
    }
}

TEST_F(PhysicsJoints, PyramidClampsOrdinaryAnglesInAWindowThatIncludesAnEndpoint) {
    constexpr PyramidDegrees limits{20, 20, 170, 180, 30, 45};
    const auto swing = [](double z) {
        return JPH::Quat(0, static_cast<float>(std::tan(87.5 / kDegrees)),
                         static_cast<float>(std::tan(z * 0.5 / kDegrees)), 1).Normalized();
    };
    auto desc = PairWithPyramidLimits(limits);
    desc.bones[1].parent_index = 0;
    Scene scene(std::move(desc));
    const auto twist = JPH::Quat::sRotation(JPH::Vec3::sAxisX(), Rad(20));
    for (double start_z : {35, 50}) {
        scene.OrientChild(swing(start_z) * twist);
        for (int frame = 0; frame < 60; ++frame) {
            scene.Step(1);
            const auto q = scene.Body(1).GetRotation();
            EXPECT_GT(std::hypot(q.GetX(), q.GetW()), 0);
            EXPECT_TRUE(InPyramid(q, limits)) << ::testing::PrintToString(ToArray(q));
            const auto angles = Measure(q);
            EXPECT_NEAR(angles.twist, 20, .001);
            EXPECT_NEAR(angles.y, 175, .001);
            EXPECT_NEAR(angles.z, std::min(start_z, 45.0), .001);
        }
    }
}

TEST_F(PhysicsJoints, PureTwistHalfTurnSatisfiesEitherAuthoredEndpoint) {
    const JPH::Quat half_turn(1, 0, 0, 0);
    for (const PyramidDegrees limits : {PyramidDegrees{170, 180, -10, 10, -10, 10},
                                       PyramidDegrees{-180, -170, -10, 10, -10, 10}}) {
        for (const auto start : {half_turn, -half_turn}) {
            auto desc = PairWithPyramidLimits(limits);
            desc.bones[1].parent_index = 0;
            Scene scene(std::move(desc));
            scene.OrientChild(start);
            scene.Step(60);
            const auto q = scene.Body(1).GetRotation();
            EXPECT_TRUE(InPyramid(q, limits));
            EXPECT_NEAR(std::abs(Measure(q).twist), 180, .001);
            EXPECT_NEAR(Measure(q).cone, 0, .001);
        }
    }
}

TEST_F(PhysicsJoints, AnimationChangesSpringTargetsWhileHardLimitsStayAtBind) {
    for (auto spring : {SpringMode::kFrequency, SpringMode::kStiffness}) {
        for (auto pose : {TargetPose::kRest, TargetPose::kAnimation}) {
            auto desc = Pair();
            auto& joint = desc.joints[0];
            joint.spring_mode = spring;
            joint.target_pose = pose;
            joint.trans_min[0] = -0.4f;
            joint.trans_max[0] = 0.4f;
            joint.lin_spring_p1[0] = spring == SpringMode::kFrequency ? 3.0f : 200.0f;
            joint.lin_spring_p2[0] = spring == SpringMode::kFrequency ? 0.8f : 20.0f;
            joint.ang_spring_p1[1] = spring == SpringMode::kFrequency ? 3.0f : 0.8f;
            joint.ang_spring_p2[1] = spring == SpringMode::kFrequency ? 0.8f : 0.08f;
            Scene scene(std::move(desc));
            scene.attributes[14 + 1] = Rad(60);
            scene.attributes[14 + 3] = -16;
            scene.Step(150);
            const auto constraints = scene.System().GetConstraints();
            ASSERT_EQ(constraints.size(), 1u);
            const auto& live = *static_cast<JPH::SixDOFConstraint*>(constraints[0].GetPtr());
            const bool moving = pose == TargetPose::kAnimation;
            EXPECT_NEAR(live.GetTargetPositionCS().GetX(), moving ? 1 : 0, 1e-5);
            EXPECT_NEAR(Measure(live.GetTargetOrientationCS()).y, moving ? 60 : 0, 0.002);
            EXPECT_NEAR(live.GetLimitsMax(JPH::SixDOFConstraint::EAxis::RotationY), Rad(30), 1e-6);
            EXPECT_NEAR(scene.Body(1).GetPosition().GetX(), moving ? 0.4 : 0, 0.004);
            EXPECT_NEAR(Measure(scene.Body(1).GetRotation()).y, moving ? 30 : 0, 0.12);
        }
    }
}

TEST_F(PhysicsJoints, AuthoredSpringUnitsAndDashpotsMatchTheOneStepVelocity) {
    constexpr double dt = 0.01;
    constexpr double x = 0.1, v = 0.5, radius = 0.1;
    const auto compare = [&](float scale, float mass, SpringMode mode) {
        SCOPED_TRACE(::testing::Message() << "scale=" << scale << " mass=" << mass);
        auto desc = Pair();
        desc.bodies[1].mass = mass;
        auto& joint = desc.joints[0];
        joint.spring_mode = mode;
        joint.trans_min[0] = -1;
        joint.trans_max[0] = 1;
        joint.lin_spring_p1[0] = 2;
        joint.lin_spring_p2[0] = 0.6f;
        joint.ang_spring_p2[0] = 0.12f;
        Scene scene(std::move(desc));
        std::fill_n(scene.attributes.begin() + 14 + 6, 3, scale);
        ASSERT_EQ(scene.world.Process(SampleAction::kReset, {}, 0, scene.attributes, scene.output),
                  StepResult::kReset);
        auto& api = scene.System().GetBodyInterfaceNoLock();
        auto id = scene.Body(1).GetID();
        api.SetPosition(id, JPH::Vec3(static_cast<float>(x), 0, 0), JPH::EActivation::Activate);
        api.SetLinearAndAngularVelocity(id, JPH::Vec3(static_cast<float>(v), 0, 0), JPH::Vec3::sAxisX());
        scene.Step(1, dt);

        const auto omega = 2 * std::numbers::pi * 2;
        const double k = mode == SpringMode::kFrequency ? mass * omega * omega : 2;
        const double c = mode == SpringMode::kFrequency ? 2 * mass * 0.6 * omega : 0.6;
        const double expected_v = (mass * v - dt * k * x) / (mass + dt * c + dt * dt * k);
        EXPECT_NEAR(scene.Body(1).GetLinearVelocity().GetX(), expected_v, 2e-5);
        // A damper in N m s/rad can act alone; zero Hz gives zero
        // physical damping at any damping ratio.
        const double inertia = 0.4 * mass * (radius * scale) * (radius * scale);
        const double expected_w = mode == SpringMode::kFrequency ? 1 : inertia / (inertia + dt * 0.12);
        EXPECT_NEAR(scene.Body(1).GetAngularVelocity().GetX(), expected_w, 2e-5);
    };
    for (float scale : {.5f, 1.f, 2.f})
        for (float mass : {1.0f, 4.0f})
            for (auto mode : {SpringMode::kStiffness, SpringMode::kFrequency}) compare(scale, mass, mode);
}

TEST_F(PhysicsJoints, DynamicMotorsReleaseDampAndReengageWithoutReinitializing) {
    using Field = ParameterField;
    for (auto mode : {SpringMode::kFrequency, SpringMode::kStiffness}) {
        SCOPED_TRACE(static_cast<int>(mode));
        auto desc = Pair();
        auto& joint = desc.joints.front();
        joint.spring_mode = mode;
        joint.trans_min[0] = -1;
        joint.trans_max[0] = 1;
        const bool frequency = mode == SpringMode::kFrequency;
        const std::vector<float> strong = frequency ? std::vector<float>{3, .8f, 3, .8f}
                                                    : std::vector<float>{200, 20, .8f, .08f};
        auto fixed = desc;
        fixed.joints[0].lin_spring_p1[0] = strong[0];
        fixed.joints[0].lin_spring_p2[0] = strong[1];
        fixed.joints[0].ang_spring_p1[1] = strong[2];
        fixed.joints[0].ang_spring_p2[1] = strong[3];
        Scene control(std::move(fixed));
        desc.slots = {{Field::kLinearSpringP1}, {Field::kLinearSpringP2},
                      {Field::kAngularSpringP1, 0, 1}, {Field::kAngularSpringP2, 0, 1}};
        Scene weak(desc, {strong[0] / 2, strong[1], strong[2] / 2, strong[3]});
        Scene scene(std::move(desc), strong);
        constexpr double dt = .01;
        for (auto* sample : {&control, &weak, &scene}) {
            sample->System().GetBodyInterfaceNoLock().SetPosition(
                sample->Body(1).GetID(), {.1f, 0, 0}, JPH::EActivation::Activate);
            sample->OrientChild(JPH::Quat::sRotation(JPH::Vec3::sAxisY(), Rad(20)));
            sample->Step(1, dt);
        }
        auto& child = scene.Body(1);
        const double vx = child.GetLinearVelocity().GetX();
        const double wy = child.GetAngularVelocity().GetY();
        ASSERT_LT(vx, -.1);
        ASSERT_LT(wy, -.3);
        EXPECT_NEAR(vx, control.Body(1).GetLinearVelocity().GetX(), 1e-5);
        EXPECT_NEAR(wy, control.Body(1).GetAngularVelocity().GetY(), 1e-5);
        EXPECT_LT(vx, weak.Body(1).GetLinearVelocity().GetX());
        EXPECT_LT(wy, weak.Body(1).GetAngularVelocity().GetY());

        // Unit mass and sphere inertia 0.004. In frequency mode the ratio
        // contributes no damping at zero Hz, even with a nonzero second slot.
        scene.parameters = {0, 20, 0, .08f};
        scene.Step(1, dt);
        EXPECT_NEAR(child.GetLinearVelocity().GetX(), frequency ? vx : vx / (1 + dt * 20), 1e-5);
        EXPECT_NEAR(child.GetAngularVelocity().GetY(), frequency ? wy : wy / (1 + dt * .08 / .004), 1e-5);

        const auto coasting = child.GetLinearVelocity().GetX();
        const auto spinning = child.GetAngularVelocity().GetY();
        scene.parameters = {0, 0, 0, 0};
        scene.Step(1, dt);
        EXPECT_NEAR(child.GetLinearVelocity().GetX(), coasting, 1e-5);
        EXPECT_NEAR(child.GetAngularVelocity().GetY(), spinning, 1e-5);
        scene.parameters = strong;
        scene.Step(1, dt);
        EXPECT_LT(child.GetLinearVelocity().GetX(), coasting);
        EXPECT_LT(child.GetAngularVelocity().GetY(), spinning);
    }
}

TEST_F(PhysicsJoints, MovingConeTracksCurrentAnimationInEitherEndpointOrderWithoutMotors) {
    using JPH::Quat;
    using JPH::Vec3;
    const auto frame = Quat::sRotation(Vec3::sAxisX(), Rad(30));
    const auto offset = Quat::sRotation(Vec3::sAxisY(), Rad(25));
    for (bool reverse : {false, true}) {
        auto desc = ParentPair();
        desc.bodies[1].local_rot = ToArray(offset);
        auto& joint = desc.joints.front();
        joint.limit_pose = TargetPose::kAnimation;
        joint.local_frame_a = ToArray(frame);
        joint.local_frame_b = ToArray(offset.Conjugated() * frame);
        joint.rot_limit_type = RotationLimit::kCone;
        joint.rot_limit = {0, 0, Rad(10)};
        if (reverse) {
            std::swap(joint.body_a, joint.body_b);
            std::swap(joint.local_frame_a, joint.local_frame_b);
        }
        desc.slots = {{ParameterField::kTargetPose}, {ParameterField::kConeHalfAngle},
                      {ParameterField::kBodyActive, 1}};
        Scene scene(std::move(desc), {1, Rad(10), 1});
        for (int i = 0; i < 60; ++i) {
            const auto angle = Rad(i < 30 ? 75 : -50);
            scene.attributes[1] = Rad(i);
            scene.attributes[16] = angle;
            scene.parameters = {float(i % 2), Rad(i < 10 ? 10 : 4), float(i != 29)};
            scene.Step(1);
            const auto debug = scene.world.ReadDebugSnapshot().joints.front();
            EXPECT_TRUE(debug.active);
            EXPECT_TRUE(debug.translation_locked);
            EXPECT_EQ(debug.hard_limit_child, 1);
            EXPECT_EQ(debug.rot_limit[0], 0);
            EXPECT_EQ(debug.rot_limit[1], 0);
            EXPECT_EQ(debug.rot_limit[2], scene.parameters[1]);
            if (i == 29) {
                EXPECT_FALSE(debug.enabled);
                EXPECT_TRUE(std::isnan(debug.frame_a[3]));
                EXPECT_TRUE(std::isnan(debug.target_rotation_cs[3]));
                EXPECT_TRUE(std::isnan(debug.axis_angle));
                continue;
            }
            ASSERT_TRUE(debug.enabled);
            const auto pure = Quat::sRotation(Vec3::sAxisZ(), reverse ? -angle : angle);
            const auto q = frame.Conjugated() * pure * frame;
            const auto parent = scene.Body(0).GetRotation() * frame;
            const auto child = scene.Body(1).GetRotation() * offset.Conjugated() * frame;
            const auto effective = (reverse ? child : parent) * q;
            const auto angles = Measure(effective.Conjugated() * (reverse ? parent : child));
            const auto target = i % 2 ? Quat::sIdentity() : q.Conjugated();
            EXPECT_NEAR(std::abs(ToQuat(debug.frame_a).Dot(effective)), 1, 1e-5);
            EXPECT_NEAR(std::abs(ToQuat(debug.target_rotation_cs).Dot(target)), 1, 1e-5);
            EXPECT_NEAR(angles.twist, 0, .002);
            EXPECT_LE(angles.cone, scene.parameters[1] * kDegrees + .002);
            EXPECT_NEAR(debug.axis_angle, Rad(angles.cone), 1e-5);
            if (i == 0) EXPECT_NEAR(angles.cone, 10, .002);
        }
    }
}

TEST_F(PhysicsJoints, ConeLockAndTargetSwitchRestoreTheCurrentDrives) {
    using Field = ParameterField;
    auto desc = ParentPair();
    auto& joint = desc.joints.front();
    joint.rot_limit_type = RotationLimit::kCone;
    joint.rot_limit = {-Rad(10), Rad(10), Rad(45)};
    joint.spring_mode = SpringMode::kFrequency;
    joint.trans_min[0] = -.4f;
    joint.trans_max[0] = .4f;
    joint.lin_spring_p1[0] = 3;
    joint.lin_spring_p2[0] = joint.ang_spring_p2[1] = .8f;
    desc.slots = {{Field::kTargetPose}, {Field::kConeHalfAngle}, {Field::kAngularSpringP1, 0, 1},
                  {Field::kJointActive}};
    Scene scene(std::move(desc), {0, Rad(45), 0, 1});
    scene.attributes[14 + 1] = Rad(70);
    scene.attributes[14 + 3] = -4;
    auto& child = scene.Body(1);
    const auto check_pose = [&](double x, double y) {
        scene.Step(120);
        EXPECT_NEAR(child.GetPosition().GetX(), x, 1e-4);
        EXPECT_NEAR(Measure(child.GetRotation()).y, y, .01);
        const auto debug = scene.world.ReadDebugSnapshot().joints.front();
        EXPECT_FLOAT_EQ(debug.cone_half_angle, scene.parameters[1]);
        EXPECT_FLOAT_EQ(debug.ang_spring_p1[1], 3);
        EXPECT_EQ(debug.target_pose, scene.parameters[0] ? TargetPose::kAnimation : TargetPose::kRest);
        if (debug.enabled) {
            EXPECT_NEAR(debug.target_position_cs[0], x, 1e-5);
            EXPECT_NEAR(Measure(ToQuat(debug.target_rotation_cs)).y, scene.parameters[0] ? 70 : 0, .001);
        }
    };
    scene.parameters = {1, Rad(45), 3, 1};
    check_pose(.25, 45);
    scene.parameters[1] = 0;
    check_pose(.25, 0);
    scene.parameters[1] = Rad(180);
    check_pose(.25, 70);
    scene.parameters[0] = 0;
    check_pose(0, 0);
    scene.parameters = {1, Rad(25), 3, 0};
    check_pose(0, 0);
    scene.parameters[3] = 1;
    check_pose(.25, 25);
}

AssetDesc Tether() {
    auto desc = Pair();
    desc.bones[1].bind_pos_m = {.2f, 0, 0};
    desc.bones[1].geom_pivot_px = {3.2f, 0, 0};
    desc.joints.clear();
    auto& tether = desc.distance_joints.emplace_back();
    tether.body_b = 1;
    tether.min_distance = tether.max_distance = .2f;
    return desc;
}

TEST_F(PhysicsJoints, DisabledTetherReceivesScaleAndRangeBeforeReengaging) {
    using Field = ParameterField;
    auto desc = Tether();
    desc.slots = {{Field::kDistanceActive}, {Field::kMinDistance}, {Field::kMaxDistance}};
    Scene scene(std::move(desc), {1, .2f, .2f});
    auto& bob = scene.Body(1);
    const auto length = [&] { return (bob.GetPosition() - scene.Body(0).GetPosition()).Length(); };
    scene.parameters[0] = 0;
    bob.SetLinearVelocity(JPH::Vec3::sAxisX());
    scene.Step(1);
    std::fill_n(scene.attributes.begin() + 14 + 6, 3, 4.f);
    scene.parameters = {0, .15f, .3f};
    scene.Step(35);
    ASSERT_NEAR(length(), .8, 1e-5);
    const auto preview = scene.world.ReadDebugSnapshot().distance_joints.front();
    EXPECT_EQ(preview.disable_reason, ConstraintDisableReason::kAuthor);
    EXPECT_FLOAT_EQ(preview.min_distance, .3f);
    EXPECT_FLOAT_EQ(preview.max_distance, .6f);
    scene.parameters[0] = 1;
    scene.Step(60);
    EXPECT_NEAR(length(), .6, 1e-5);
    bob.SetLinearVelocity(-JPH::Vec3::sAxisX());
    scene.Step(60);
    EXPECT_NEAR(length(), .3, 1e-5);

    scene.parameters = {1, .25f, .25f};
    scene.Step(60);
    EXPECT_NEAR(length(), .5, 1e-5);
    bob.SetLinearVelocity(JPH::Vec3::sAxisX());
    scene.Step(1);
    EXPECT_NEAR(bob.GetLinearVelocity().GetX(), 0, 1e-5);
    scene.parameters = {1, .15f, .3f};
    scene.Step(1);
    EXPECT_NEAR(bob.GetLinearVelocity().GetX(), 0, 1e-5);
    bob.SetLinearVelocity(JPH::Vec3::sAxisX());
    scene.Step(3);
    EXPECT_NEAR(length(), .55, 1e-5);
}

TEST_F(PhysicsJoints, DynamicSoftTetherUsesNewSpringAndBoundsFromTheFirstSubstep) {
    using Field = ParameterField;
    for (auto mode : {SpringMode::kFrequency, SpringMode::kStiffness}) {
        SCOPED_TRACE(static_cast<int>(mode));
        auto desc = Tether();
        desc.distance_joints[0].spring_mode = mode;
        desc.distance_joints[0].spring_p1 = 1;
        desc.slots = {{Field::kMinDistance}, {Field::kMaxDistance},
                      {Field::kDistanceSpringP1}, {Field::kDistanceSpringP2}};
        Scene scene(std::move(desc), {.2f, .2f, 1, 0});
        auto& bob = scene.Body(1);
        const bool frequency = mode == SpringMode::kFrequency;
        constexpr double dt = .01;
        for (float length : {.1f, .3f}) {
            const double omega = 2 * std::numbers::pi * 3;
            const double k = frequency ? omega * omega : 200;
            const double c = frequency ? 2 * .8 * omega : 20;
            const double x = bob.GetPosition().GetX() - length;
            const double v = bob.GetLinearVelocity().GetX();
            scene.parameters = {length, length, frequency ? 3.f : 200.f, frequency ? .8f : 20.f};
            scene.Step(1, dt);
            const double expected = (v - dt * k * x) / (1 + dt * c + dt * dt * k);
            EXPECT_NEAR(bob.GetLinearVelocity().GetX(), expected, 1e-5);
            const auto debug = scene.world.ReadDebugSnapshot().distance_joints.front();
            EXPECT_FLOAT_EQ(debug.spring_p1, scene.parameters[2]);
            EXPECT_FLOAT_EQ(debug.spring_p2, scene.parameters[3]);
            scene.parameters = {.1f, .3f, 1, 0};
            scene.Step(1, dt);
            EXPECT_NEAR(bob.GetLinearVelocity().GetX(), expected, 1e-5);
        }
    }
}

TEST_F(PhysicsJoints, NonzeroTranslationLockCarriesItsOffsetThroughParentRotation) {
    auto desc = Pair();
    auto& joint = desc.joints[0];
    joint.trans_min[0] = joint.trans_max[0] = 0.4f;
    joint.rot_limit = {-Rad(180), Rad(180), -Rad(180), Rad(180), -Rad(180), Rad(180)};
    Scene scene(std::move(desc));
    scene.Step(90);
    ASSERT_NEAR(scene.Body(1).GetPosition().GetX(), 0.4f, 1e-5);
    scene.attributes[2] = 0.005f;
    scene.Step(1, 0.01);
    EXPECT_NEAR(scene.Body(1).GetLinearVelocity().GetY(), 0.4 * 0.5, 5e-4);
}

TEST_F(PhysicsJoints, LinearAndAngularDampingFollowTheCalibratedOneSecondResiduals) {
    // S2 receives rates after the author-side clamp. The expected residuals
    // below are independent of both the world and the Jolt integration loop.
    constexpr std::array dampings = {0.5, 0.999, 0.99999};
    constexpr std::array expected = {0.5, 0.001, 0.0001};
    double worst_linear = 0, worst_angular = 0;
    for (int hz : {60, 10}) {
        for (size_t i = 0; i < dampings.size(); ++i) {
            SCOPED_TRACE(::testing::Message() << "Hz=" << hz << " d=" << dampings[i]);
            AssetDesc desc;
            desc.gravity = {};
            auto& body = desc.bodies.emplace_back();
            body.shape_params[0] = 0.1f;
            body.linear_decay_rate = static_cast<float>(-std::log1p(-std::min(dampings[i], 0.9999)));
            // Different rates on the two channels also detect accidentally swapping them.
            const size_t angular = (i + 1) % dampings.size();
            body.angular_decay_rate = static_cast<float>(-std::log1p(-std::min(dampings[angular], 0.9999)));
            Scene scene(std::move(desc));
            scene.System().GetBodyInterfaceNoLock().SetLinearAndAngularVelocity(
                    scene.Body(0).GetID(), JPH::Vec3::sAxisZ(), JPH::Vec3::sAxisX());
            scene.Step(hz, 1.0 / hz);
            const double linear_v = scene.Body(0).GetLinearVelocity().GetZ();
            const double angular_v = scene.Body(0).GetAngularVelocity().GetX();
            worst_linear = std::max(worst_linear, std::abs(linear_v - expected[i]));
            worst_angular = std::max(worst_angular, std::abs(angular_v - expected[angular]));
            EXPECT_NEAR(linear_v, expected[i], 4e-6 * expected[i]);
            EXPECT_NEAR(angular_v, expected[angular], 4e-6 * expected[angular]);
        }
    }
    RecordProperty("maximum_linear_error", ::testing::PrintToString(worst_linear));
    RecordProperty("maximum_angular_error", ::testing::PrintToString(worst_angular));
}

struct ContactMaterial final : JPH::ContactListener {
    void OnContactAdded(const JPH::Body&, const JPH::Body&, const JPH::ContactManifold&,
                        JPH::ContactSettings& settings) override {
        restitution = settings.mCombinedRestitution;
        friction = settings.mCombinedFriction;
        ++contacts;
    }
    float restitution = 0, friction = 0;
    unsigned contacts = 0;
};

TEST_F(PhysicsJoints, LoadedPyramidRetainsTheTwistStopAndMode2Pivot) {
    constexpr PyramidDegrees limits{-20, 20, -35, 35, -35, 35};
    auto desc = PairWithPyramidLimits(limits);
    desc.bones[1].parent_index = 0;
    auto& panel = desc.bodies[1];
    panel.mode = BodyMode::kPhysicsBone;
    panel.shape_type = ShapeType::kBox;
    panel.shape_params = {.075f, .185f, .025f};
    panel.local_pos = {0, -.185f, 0};
    panel.mass = .12f;
    desc.joints[0].local_anchor_b = {0, .185f, 0};
    desc.bones.emplace_back().requires_uniform_scale = true;
    auto& leg = desc.bodies.emplace_back();
    leg.mode = BodyMode::kBone;
    leg.bone_index = 2;
    leg.shape_params[0] = .105f;
    leg.local_pos = {.012f, -.25f, -.19f};

    ContactMaterial contact;
    Scene scene(std::move(desc));
    scene.System().SetContactListener(&contact);
    for (int frame = 1; frame <= 60; ++frame) {
        scene.attributes[2 * kBoneAttributeFloats + 5] =
            16.f * .17f * frame / 60.f;
        scene.Step(1);
    }
    double minimum_twist = 0;
    for (int frame = 0; frame < 30; ++frame) {
        scene.Step(1);
        const auto q = scene.Body(1).GetRotation();
        minimum_twist = std::min(minimum_twist, Measure(q).twist);
        EXPECT_TRUE(InPyramid(q, limits))
            << ::testing::PrintToString(ToArray(q));
        const auto snapshot = scene.world.ReadDebugSnapshot();
        EXPECT_LT((ToVec(snapshot.joints[0].anchor_a) -
                   ToVec(snapshot.joints[0].anchor_b))
                      .Length(),
                  1e-5f);
    }
    EXPECT_GT(contact.contacts, 0u);
    EXPECT_NEAR(minimum_twist, -20, .001);
    RecordProperty("loaded_minimum_twist_deg",
                   ::testing::PrintToString(minimum_twist));
}

TEST_F(PhysicsJoints, ProductionContactReceivesProductRestitutionAndFriction) {
    struct MaterialCase {
        float restitution_a, friction_a, friction_b, expected_restitution, expected_friction;
    };
    constexpr float max_friction = std::numeric_limits<float>::max();
    constexpr std::array samples = {MaterialCase{0.4f, 0.3f, 0.6f, 0.2f, 0.18f},
                                    MaterialCase{0.0f, 0.3f, 0.6f, 0.0f, 0.18f},
                                    MaterialCase{0.0f, max_friction, 2.0f, 0.0f, max_friction}};
    for (const auto& sample : samples) {
        auto desc = Pair();
        desc.joints.clear();
        desc.bodies[0].shape_type = ShapeType::kSphere;
        desc.bodies[0].shape_params[0] = 0.1f;
        desc.bodies[1].local_pos[0] = 0.19f;
        desc.bodies[0].restitution = sample.restitution_a;
        desc.bodies[1].restitution = 0.5f;
        desc.bodies[0].friction = sample.friction_a;
        desc.bodies[1].friction = sample.friction_b;
        ContactMaterial contact;
        Scene scene(std::move(desc));
        scene.System().SetContactListener(&contact);
        scene.Step(1);
        ASSERT_GT(contact.contacts, 0u);
        EXPECT_FLOAT_EQ(contact.restitution, sample.expected_restitution);
        EXPECT_TRUE(std::isfinite(contact.friction));
        EXPECT_FLOAT_EQ(contact.friction, sample.expected_friction);
        RecordProperty(sample.restitution_a == 0 ? "zero_restitution" : "combined_restitution",
                       ::testing::PrintToString(contact.restitution));
        RecordProperty(sample.friction_a == max_friction ? "saturated_friction" : "combined_friction",
                       ::testing::PrintToString(contact.friction));
    }
}
}  // namespace
}  // namespace ysm::physics
