#include "world_impl.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace ysm::physics {
namespace {
using namespace JPH;

constexpr auto kUndefined = std::numeric_limits<float>::quiet_NaN();

ConstraintDisableReason Reason(bool active, bool enabled) {
    return !active ? ConstraintDisableReason::kAuthor :
           enabled ? ConstraintDisableReason::kNone : ConstraintDisableReason::kEndpoint;
}

void Measure(JPH::QuatArg relative, DebugJoint& joint) {
    const auto axis = relative.RotateAxisX();
    joint.axis_angle = std::atan2(std::hypot(axis.GetY(), axis.GetZ()), axis.GetX());
    // The solver's canonical swing cannot define coordinates at the exact reversed axis.
    if (relative.GetX() == 0 && relative.GetW() == 0) return;
    Quat swing, twist;
    relative.GetSwingTwist(swing, twist);
    if (twist.GetW() < 0 || (twist.GetW() == 0 && twist.GetX() < 0)) twist = -twist;
    joint.twist = 2 * std::atan2(twist.GetX(), twist.GetW());
    if (joint.limit == RotationLimit::kSwingTwist) {
        joint.swing_y = 2 * std::atan2(swing.GetY(), swing.GetW());
        joint.swing_z = 2 * std::atan2(swing.GetZ(), swing.GetW());
    }
}
}  // namespace

ContactCapture::ContactCapture(size_t bodies)
    : row_words_((bodies + 63) / 64), observed_(bodies * row_words_), touching_(observed_.size()) {}

void ContactCapture::Begin() {
    sampled = false;
    std::ranges::fill(observed_, 0);
    std::ranges::fill(touching_, 0);
}

DebugContacts ContactCapture::Snapshot() const {
    if (sampled) return {true, observed_, touching_};
    return {false, std::vector<uint64_t>(observed_.size()), std::vector<uint64_t>(touching_.size())};
}

void ContactCapture::Record(const Body& a, const Body& b, const ContactManifold& manifold) {
    // Each world uses a single-threaded job system. Both callbacks update the same main-step tables.
    const auto i = a.GetUserData(), j = b.GetUserData();
    const auto set = [&](std::vector<uint64_t>& table) {
        table[i * row_words_ + j / 64] |= uint64_t{1} << (j % 64);
        table[j * row_words_ + i / 64] |= uint64_t{1} << (i % 64);
    };
    set(observed_);
    if (manifold.mPenetrationDepth >= 0) set(touching_);
}

void ContactCapture::OnContactAdded(const Body& a, const Body& b, const ContactManifold& manifold,
                                    ContactSettings&) {
    Record(a, b, manifold);
}

void ContactCapture::OnContactPersisted(const Body& a, const Body& b, const ContactManifold& manifold,
                                        ContactSettings&) {
    Record(a, b, manifold);
}

void PhysicsWorld::SetDebugContactCapture(bool enabled) {
    auto& impl = Pimpl();
    if (enabled == bool(impl.capture)) return;
    if (enabled) {
        impl.capture = std::make_unique<ContactCapture>(impl.bodies.size());
        impl.system.SetContactListener(impl.capture.get());
    } else {
        impl.system.SetContactListener(nullptr);
        impl.capture.reset();
    }
}

DebugSnapshot PhysicsWorld::Impl::Snapshot(bool recording) const {
    DebugSnapshot result;
    result.gravity = ToArray(system.GetGravity());
    result.bodies.reserve(bodies.size());
    if (recording) result.gravity_factors.reserve(bodies.size());
    result.joints.reserve(joints.size());
    result.distance_joints.reserve(distance_joints.size());
    if (capture) result.contacts = capture->Snapshot();
    const auto inverse = root.pose.rot.Conjugated();
    const auto model_position = [&](Vec3Arg pos) { return ToArray(inverse * (pos - root.pose.pos)); };
    for (size_t i = 0; i < bodies.size(); ++i) {
        const auto& desc = body_values[i];
        const auto& state = body_states[i];
        const bool active = state.disable_reason == BodyDisableReason::kNone;
        // Finish preserves pure animation rotations. Jolt's live factor may already include substep damping.
        if (recording) result.gravity_factors.push_back(
            active && desc.mode != BodyMode::kBone ? GravityFactor(desc, BodyFrame(i)) : kUndefined);
        const float scale = active ? state.current_scale : state.animation_scale;
        const auto pose = active ? RigidPose{bodies[i]->GetPosition(), bodies[i]->GetRotation()}
                                 : AnimatedBody(i, scale);
        result.bodies.push_back({desc.mode, desc.shape_type, ToArray(ToVec(desc.shape_params) * scale),
            model_position(pose.pos), ToArray(inverse * pose.rot), state.disable_reason, scale,
            desc.active, desc.gravity_scale, desc.gravity_falloff, desc.immobile, desc.linear_decay_rate,
            desc.angular_decay_rate, desc.friction, desc.restitution, desc.mode == BodyMode::kBone ? kUndefined : desc.mass});
    }
    for (size_t i = 0; i < joints.size(); ++i) {
        const auto& desc = joint_values[i];
        const auto& joint = *joints[i];
        const auto& a = result.bodies[desc.body_a];
        const auto& b = result.bodies[desc.body_b];
        // Disabled bodies have no live geometry. Preview their authored anchors at the same
        // animated pose and scale as their debug shape or zero-scale marker.
        const auto anchor = [&](const DebugBody& body, size_t end, const Float3& authored) {
            const auto point = body.disable_reason == BodyDisableReason::kNone ? native_points[i][end]
                                                                             : ToVec(authored) * body.effective_scale;
            return ToArray(ToVec(body.position) + ToQuat(body.rotation) * point);
        };
        constexpr Quaternion missing{kUndefined, kUndefined, kUndefined, kUndefined};
        DebugJoint debug{desc.body_a, desc.body_b, desc.rot_limit_type,
            anchor(a, 0, desc.local_anchor_a), anchor(b, 1, desc.local_anchor_b), missing,
            {kUndefined, kUndefined, kUndefined}, joint.GetEnabled(), layout.hard_limit_children[i],
            kUndefined, kUndefined, kUndefined, kUndefined, Reason(desc.active, joint.GetEnabled()),
            desc.active, desc.target_pose, desc.rot_limit_type == RotationLimit::kCone ? desc.rot_limit[2] : kUndefined,
            desc.lin_spring_p1, desc.lin_spring_p2, desc.ang_spring_p1, desc.ang_spring_p2,
            {kUndefined, kUndefined, kUndefined}, missing,
            desc.rot_limit, desc.trans_min == Float3{} && desc.trans_max == Float3{}};
        if (debug.enabled) {
            const auto frame_a = (ToQuat(a.rotation) * joint.GetConstraintToBody1Matrix().GetQuaternion()).Normalized();
            debug.frame_a = ToArray(frame_a);
            Measure(joint.GetRotationInConstraintSpace(), debug);
            debug.target_position_cs = ToArray(joint.GetTargetPositionCS());
            debug.target_rotation_cs = ToArray(joint.GetTargetOrientationCS());
            if (desc.target_pose == TargetPose::kAnimation) {
                debug.animation_target_axis = ToArray((frame_a * joint.GetTargetOrientationCS()).RotateAxisX().Normalized());
            }
        }
        result.joints.push_back(debug);
    }
    for (size_t i = 0; i < distance_joints.size(); ++i) {
        const auto& desc = distance_values[i];
        const auto& joint = *distance_joints[i];
        const auto& a = result.bodies[desc.body_a];
        const auto& b = result.bodies[desc.body_b];
        const auto anchor = [&](const DebugBody& body, size_t end, const Float3& authored) {
            const auto point = body.disable_reason == BodyDisableReason::kNone ? distance_native_points[i][end]
                                                                             : ToVec(authored) * body.effective_scale;
            return ToArray(ToVec(body.position) + ToQuat(body.rotation) * point);
        };
        const bool enabled = joint.GetEnabled();
        const float preview_scale = std::sqrt(std::max(0.f, a.effective_scale * b.effective_scale));
        const float min_d = enabled ? joint.GetMinDistance() : desc.min_distance * preview_scale;
        const float max_d = enabled ? joint.GetMaxDistance() : desc.max_distance * preview_scale;
        result.distance_joints.push_back({desc.body_a, desc.body_b, anchor(a, 0, desc.local_anchor_a),
            anchor(b, 1, desc.local_anchor_b), min_d, max_d, enabled, Reason(desc.active, enabled),
            desc.active, desc.spring_p1, desc.spring_p2});
    }
    return result;
}

DebugSnapshot PhysicsWorld::ReadDebugSnapshot(bool recording) const { return Pimpl().Snapshot(recording); }
}  // namespace ysm::physics
