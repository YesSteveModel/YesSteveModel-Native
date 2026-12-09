#include <gtest/gtest.h>
#include <fs.h>
#include <cmath>

#include "fixture_directory.h"
#include "physics/compiled_spec.h"

namespace ysm::lib::physics_bridge {
using namespace ysm::physics;
TEST(CompiledPhysicsSpec, LittleEndianLayoutAndJointUnions) {
    BufferManaged bytes;
    ASSERT_TRUE(FileRead(test::FixtureDirectory() / "physics-spec-v1.bin", bytes).ok());
    auto desc = DecodeCompiledSpec(bytes, 1);
    ASSERT_TRUE(desc.ok()) << desc.status();
    EXPECT_EQ(desc->gravity, (Float3{0, -9.81f, 0}));
    ASSERT_EQ(desc->bones.size(), 2);
    EXPECT_EQ(desc->bones[0].parent_index, -1);
    const auto& child = desc->bones[1];
    EXPECT_EQ(child.parent_index, 0);
    EXPECT_EQ(child.geom_pivot_px, (Float3{16, 16, 0}));
    EXPECT_EQ(child.bind_pos_m, (Float3{1, 1, 0}));
    EXPECT_EQ(child.bind_rot_quat, kIdentityRotation);
    EXPECT_TRUE(child.requires_uniform_scale);
    ASSERT_EQ(desc->bodies.size(), 3);
    EXPECT_EQ(desc->bodies[0].shape_type, ShapeType::kNone);
    EXPECT_EQ(desc->bodies[0].mode, BodyMode::kBone);
    EXPECT_EQ(desc->bodies[0].non_collision_mask, 0x8001);
    EXPECT_EQ(desc->bodies[0].non_collision_set, 0);
    EXPECT_EQ(desc->bodies[0].local_rot, (Quaternion{0, 0, 1, 0}));
    EXPECT_TRUE(desc->bodies[0].disable_when_hidden);
    const auto& capsule = desc->bodies[1];
    EXPECT_EQ(capsule.bone_index, 1);
    EXPECT_EQ(capsule.immobile_ref_bone_index, 0);
    EXPECT_EQ(capsule.mode, BodyMode::kPhysics);
    EXPECT_EQ(capsule.shape_type, ShapeType::kCapsule);
    EXPECT_EQ(capsule.collision_group, 13);
    EXPECT_EQ(capsule.non_collision_mask, 0x1234);
    EXPECT_EQ(capsule.non_collision_set, 7);
    EXPECT_EQ(capsule.shape_params, (Float3{0.25f, 0.75f, 0}));
    EXPECT_EQ(capsule.local_pos, (Float3{0, 0.5f, 0}));
    EXPECT_EQ(capsule.mass, 2);
    EXPECT_FLOAT_EQ(capsule.linear_decay_rate, std::log(2.0f));
    EXPECT_FLOAT_EQ(capsule.angular_decay_rate, std::log(10000.0f));
    EXPECT_EQ(capsule.restitution, 0.25f);
    EXPECT_EQ(capsule.friction, 0.75f);
    EXPECT_EQ(capsule.gravity_scale, -2);
    EXPECT_EQ(capsule.gravity_falloff, 0.5f);
    EXPECT_EQ(capsule.immobile, 0.125f);
    EXPECT_FALSE(capsule.disable_when_hidden);
    EXPECT_EQ(desc->bodies[2].bone_index, -1);
    EXPECT_EQ(desc->bodies[2].immobile_ref_bone_index, -1);
    EXPECT_EQ(desc->bodies[2].shape_params, (Float3{0.25f, 0.375f, 0.5f}));
    EXPECT_EQ(desc->bodies[2].non_collision_set, 0);
    EXPECT_TRUE(desc->bodies[2].disable_when_hidden);

    ASSERT_EQ(desc->joints.size(), 2);
    const auto& pyramid = desc->joints[0];
    EXPECT_EQ(pyramid.body_a, 0);
    EXPECT_EQ(pyramid.body_b, 1);
    EXPECT_EQ(pyramid.rot_limit_type, RotationLimit::kSwingTwist);
    EXPECT_EQ(pyramid.spring_mode, SpringMode::kStiffness);
    EXPECT_EQ(pyramid.target_pose, TargetPose::kAnimation);
    EXPECT_TRUE(pyramid.disable_collisions);
    EXPECT_EQ(pyramid.local_anchor_a, (Float3{0, -2, 0.5f}));
    EXPECT_EQ(pyramid.local_anchor_b, (Float3{1, 0.5f, 0.5f}));
    EXPECT_EQ(pyramid.local_frame_a, kIdentityRotation);
    EXPECT_EQ(pyramid.local_frame_b, (Quaternion{0, 0, 1, 0}));
    EXPECT_EQ(pyramid.trans_min, (Float3{-1, -2, -3}));
    EXPECT_EQ(pyramid.trans_max, (Float3{1, 2, 3}));
    EXPECT_EQ(pyramid.rot_limit, (std::array<float, 6>{-1, 1.5f, -0.75f, 0.875f, -0.25f, 0.375f}));
    EXPECT_EQ(pyramid.lin_spring_p1, (Float3{1, 2, 3}));
    EXPECT_EQ(pyramid.lin_spring_p2, (Float3{0, 4, 0}));
    EXPECT_EQ(pyramid.ang_spring_p1, (Float3{5, 6, 7}));
    EXPECT_EQ(pyramid.ang_spring_p2, Float3{});
    const auto& cone = desc->joints[1];
    EXPECT_EQ(cone.body_a, 1);
    EXPECT_EQ(cone.body_b, 2);
    EXPECT_EQ(cone.rot_limit_type, RotationLimit::kCone);
    EXPECT_EQ(cone.spring_mode, SpringMode::kFrequency);
    EXPECT_EQ(cone.target_pose, TargetPose::kRest);
    EXPECT_FALSE(cone.disable_collisions);
    EXPECT_EQ(cone.local_frame_b, (Quaternion{-1, 0, 0, 0}));
    EXPECT_EQ(cone.rot_limit, (std::array<float, 6>{-0.5f, 0.75f, 1.25f, 0, 0, 0}));
    EXPECT_EQ(cone.lin_spring_p1, (Float3{2, 4, 6}));
    EXPECT_EQ(cone.lin_spring_p2, (Float3{1, 0.5f, 0.25f}));
    EXPECT_EQ(cone.ang_spring_p1, (Float3{3, 5, 7}));
    EXPECT_EQ(cone.ang_spring_p2, (Float3{0.125f, 0.375f, 0.625f}));

    ASSERT_EQ(desc->distance_joints.size(), 1);
    const auto& tether = desc->distance_joints[0];
    EXPECT_EQ(tether.body_a, 1);
    EXPECT_EQ(tether.body_b, 2);
    EXPECT_EQ(tether.spring_mode, SpringMode::kFrequency);
    EXPECT_TRUE(tether.disable_collisions);
    EXPECT_EQ(tether.local_anchor_a, (Float3{0, 0, 0}));
    EXPECT_EQ(tether.local_anchor_b, (Float3{0, 0, 0}));
    EXPECT_FLOAT_EQ(tether.min_distance, 0.5f);
    EXPECT_FLOAT_EQ(tether.max_distance, 2.0f);
    EXPECT_FLOAT_EQ(tether.spring_p1, 3.0f);
    EXPECT_FLOAT_EQ(tether.spring_p2, 0.75f);

    EXPECT_FALSE(DecodeCompiledSpec(bytes, 2).ok());
    EXPECT_FALSE(DecodeCompiledSpec(BufferViewR(bytes).first(bytes.size() - 1), 1).ok());
}
}  // namespace ysm::lib::physics_bridge
