#include "joints.h"

#include "pose.h"

namespace ysm::physics {
JPH::Ref<JPH::SixDOFConstraint> CreateJoint(const JointDesc& joint, JPH::Body& a, JPH::Body& b) {
    using Settings = JPH::SixDOFConstraintSettings;
    Settings settings;
    settings.mSpace = JPH::EConstraintSpace::LocalToBodyCOM;
    settings.mPosition1 = ToVec(joint.local_anchor_a);
    settings.mPosition2 = ToVec(joint.local_anchor_b);
    const auto frame_a = ToQuat(joint.local_frame_a);
    const auto frame_b = ToQuat(joint.local_frame_b);
    settings.mAxisX1 = frame_a.RotateAxisX();
    settings.mAxisY1 = frame_a.RotateAxisY();
    settings.mAxisX2 = frame_b.RotateAxisX();
    settings.mAxisY2 = frame_b.RotateAxisY();

    const auto& angles = joint.rot_limit;
    settings.SetLimitedAxis(Settings::RotationX, angles[0], angles[1]);
    if (joint.rot_limit_type == RotationLimit::kSwingTwist) {
        settings.mSwingType = JPH::ESwingType::Pyramid;
        settings.SetLimitedAxis(Settings::RotationY, angles[2], angles[3]);
        settings.SetLimitedAxis(Settings::RotationZ, angles[4], angles[5]);
    } else {
        settings.mSwingType = JPH::ESwingType::Cone;
        settings.SetLimitedAxis(Settings::RotationY, -angles[2], angles[2]);
        settings.SetLimitedAxis(Settings::RotationZ, -angles[2], angles[2]);
    }

    const auto spring_mode = joint.spring_mode == SpringMode::kFrequency
                                 ? JPH::ESpringMode::FrequencyAndDamping
                                 : JPH::ESpringMode::StiffnessAndDamping;
    for (int i = 0; i < 3; ++i) {
        settings.SetLimitedAxis(Settings::EAxis(Settings::TranslationX + i),
                                joint.trans_min[i], joint.trans_max[i]);
        settings.mMotorSettings[Settings::TranslationX + i].mSpringSettings =
                {spring_mode, joint.lin_spring_p1[i], joint.lin_spring_p2[i]};
        settings.mMotorSettings[Settings::RotationX + i].mSpringSettings =
                {spring_mode, joint.ang_spring_p1[i], joint.ang_spring_p2[i]};
    }

    JPH::Ref<JPH::SixDOFConstraint> constraint = new JPH::SixDOFConstraint(a, b, settings);
    for (int i = 0; i < Settings::Num; ++i) {
        const auto axis = Settings::EAxis(i);
        const auto& spring = settings.mMotorSettings[i].mSpringSettings;
        if (!settings.IsFixedAxis(axis) && spring.HasStiffnessOrDamping()) {
            // Jolt's position-only row discards a pure dashpot. Adding a zero
            // velocity target retains its authored damping with zero restoring force.
            constraint->SetMotorState(axis, spring.HasStiffness() ? JPH::EMotorState::Position
                                                                  : JPH::EMotorState::PositionAndVelocity);
        }
    }
    return constraint;
}

JPH::Ref<JPH::DistanceConstraint> CreateDistanceJoint(const DistanceJointDesc& joint, JPH::Body& a, JPH::Body& b) {
    JPH::DistanceConstraintSettings settings;
    settings.mSpace = JPH::EConstraintSpace::LocalToBodyCOM;
    settings.mPoint1 = ToVec(joint.local_anchor_a);
    settings.mPoint2 = ToVec(joint.local_anchor_b);
    settings.mMinDistance = joint.min_distance;
    settings.mMaxDistance = joint.max_distance;
    const auto spring_mode = joint.spring_mode == SpringMode::kFrequency
                                 ? JPH::ESpringMode::FrequencyAndDamping
                                 : JPH::ESpringMode::StiffnessAndDamping;
    settings.mLimitsSpringSettings = {spring_mode, joint.spring_p1, joint.spring_p2};
    return new JPH::DistanceConstraint(a, b, settings);
}

RigidPose AnimationJointTarget(const JointDesc& joint, const RigidPose& animated_body_a,
                               const RigidPose& animated_body_b,
                               const std::array<JPH::Vec3, 2>& native_points) {
    const auto inverse_frame_a = (animated_body_a.rot * ToQuat(joint.local_frame_a)).Conjugated();
    const auto anchor_a = animated_body_a.pos + animated_body_a.rot * native_points[0];
    const auto anchor_b = animated_body_b.pos + animated_body_b.rot * native_points[1];
    return {inverse_frame_a * JPH::Vec3(anchor_b - anchor_a),
            inverse_frame_a * animated_body_b.rot * ToQuat(joint.local_frame_b)};
}
}  // namespace ysm::physics
