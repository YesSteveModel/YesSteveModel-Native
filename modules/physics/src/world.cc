#include "world_impl.h"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <limits>
#include <numbers>

#include <Jolt/Core/TempAllocator.h>
#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Collision/Shape/ScaledShape.h>

#include "joints.h"
#include "profile.h"

namespace ysm::physics {
namespace {
using namespace JPH;

constexpr ObjectLayer kAnchor = 0, kKinematic = 1, kDynamic = 2;
ObjectLayer BodyLayer(const RigidBodyDesc& desc) {
    if (desc.mode != BodyMode::kBone) return kDynamic;
    return desc.shape_type == ShapeType::kNone ? kAnchor : kKinematic;
}

class Layers final : public BroadPhaseLayerInterface, public ObjectVsBroadPhaseLayerFilter,
                     public ObjectLayerPairFilter {
   public:
    uint GetNumBroadPhaseLayers() const override { return 1; }
    BroadPhaseLayer GetBroadPhaseLayer(ObjectLayer) const override { return BroadPhaseLayer(0); }
    bool ShouldCollide(ObjectLayer a, BroadPhaseLayer) const override { return a != kAnchor; }
    bool ShouldCollide(ObjectLayer a, ObjectLayer b) const override {
        return a != kAnchor && b != kAnchor && (a == kDynamic || b == kDynamic);
    }
};

bool Finite(Vec3Arg v) {
    return std::isfinite(v.GetX()) && std::isfinite(v.GetY()) && std::isfinite(v.GetZ());
}
bool Finite(QuatArg q) { return Finite(q.GetXYZ()) && std::isfinite(q.GetW()); }
bool Finite(const RigidPose& pose) { return Finite(pose.pos) && Finite(pose.rot); }

Quat Euler(float x, float y, float z) {
    if (x == 0 && y == 0 && z == 0) return Quat::sIdentity();
    // Jolt's SIMD sin/cos reduces a bounded angle. Animation can accumulate turns.
    auto reduce = [](float angle) {
        return std::abs(angle) > 8192.f ? static_cast<float>(std::remainder(
            static_cast<double>(angle), 2 * std::numbers::pi)) : angle;
    };
    return Quat::sEulerAngles({reduce(x), reduce(y), reduce(z)});
}

RigidPose Attach(const RigidPose& pose, float scale, const RigidBodyDesc& body) {
    return {pose.pos + pose.rot * (ToVec(body.local_pos) * scale),
            (pose.rot * ToQuat(body.local_rot)).Normalized()};
}
}  // namespace

PhysicsWorld::Impl::Impl(std::shared_ptr<const PhysicsAsset> shared, const WorldConfig& config)
    : owner(std::move(shared)), asset(*owner->data_), body_states(asset.desc.bodies.size()),
      native_points(asset.desc.joints.size()), distance_native_points(asset.desc.distance_joints.size()),
      frames(asset.desc.bones.size()), finals(asset.desc.bones.size()), history(asset.desc.bodies.size()),
      staged(kBoneDeltaFloats * asset.dynamic_bones.size()) {
    static const Layers layers;
    const auto count = static_cast<uint32_t>(asset.desc.bodies.size());
    const auto max_pairs = count * (std::max(1u, count) - 1) / 2;
    const auto pairs = std::max(4u, std::min(max_pairs, 4 * count));
    // Each supported shape has one subshape, so every unordered body pair owns at most one manifold.
    const auto pair_limit = std::max(4u, max_pairs);
    system.Init(std::max(1u, count), 1, std::min(pair_limit, config.max_body_pairs.value_or(pairs)),
                std::min(pair_limit, config.max_contact_constraints.value_or(pairs)), layers, layers, layers);
    auto settings = system.GetPhysicsSettings();
    settings.mAllowSleeping = false;
    settings.mUseLargeIslandSplitter = false;
    settings.mPenetrationSlop = 0.004f;
    settings.mMaxInFlightBodyPairs = std::min(pairs, 64u);
    system.SetPhysicsSettings(settings);
    const auto gravity = ToVec(asset.desc.gravity);
    system.SetGravity(gravity);
    against_gravity = -gravity.NormalizedOr(Vec3::sZero());
    system.SetCombineFriction([](const Body& a, const SubShapeID&, const Body& b, const SubShapeID&) {
        return std::min(a.GetFriction() * b.GetFriction(), std::numeric_limits<float>::max());
    });
    system.SetCombineRestitution([](const Body& a, const SubShapeID&, const Body& b, const SubShapeID&) {
        return std::clamp(a.GetRestitution() * b.GetRestitution(), 0.f, 1.f);
    });
    auto& api = system.GetBodyInterfaceNoLock();
    bodies.reserve(count);
    for (uint32_t i = 0; i < count; ++i) {
        const auto& desc = asset.desc.bodies[i];
        RigidPose bind;
        if (desc.bone_index >= 0) {
            const auto& bone = asset.desc.bones[desc.bone_index];
            bind = {ToVec(bone.bind_pos_m), ToQuat(bone.bind_rot_quat)};
        }
        const auto initial = Attach(bind, 1, desc);
        const bool dynamic = desc.mode != BodyMode::kBone;
        BodyCreationSettings body(asset.shapes[i], initial.pos, initial.rot,
                                  dynamic ? EMotionType::Dynamic : EMotionType::Kinematic, BodyLayer(desc));
        body.mUserData = i;
        body.mCollisionGroup = CollisionGroup(asset.filter, 0, i);
        body.mAllowSleeping = false;
        body.mLinearDamping = desc.immobile > 0 ? 0 : desc.linear_decay_rate;
        body.mAngularDamping = desc.angular_decay_rate;
        body.mFriction = desc.friction;
        body.mRestitution = desc.restitution;
        if (dynamic) {
            body.mOverrideMassProperties = EOverrideMassProperties::CalculateInertia;
            body.mMassPropertiesOverride.mMass = desc.mass;
            if (desc.immobile > 0) followers.push_back(static_cast<uint16_t>(i));
        }
        auto* created = api.CreateBody(body);
        if (!created) throw WorldCreationFailure{};
        bodies.push_back(created);
        api.AddBody(created->GetID(), EActivation::Activate);
    }
    for (const auto& desc : asset.desc.joints) {
        native_points[joints.size()] = {ToVec(desc.local_anchor_a), ToVec(desc.local_anchor_b)};
        auto joint = CreateJoint(desc, *bodies[desc.body_a], *bodies[desc.body_b]);
        const int child = asset.hard_limit_children[joints.size()];
        using End = SixDOFConstraint::EHardLimitChild;
        if (child >= 0) {
            joint->SetHardLimitChild(child == desc.body_b ? End::Body2 : End::Body1);
            const int bone = asset.desc.bodies[child].bone_index;
            joint->SetConstraintPriority(bone >= 0 ? uint32_t(bone) : uint32_t(asset.desc.bones.size()));
        } else {
            joint->SetConstraintPriority(std::numeric_limits<uint32_t>::max());
        }
        system.AddConstraint(joint);
        joints.push_back(std::move(joint));
    }
    distance_joints.reserve(asset.desc.distance_joints.size());
    for (const auto& desc : asset.desc.distance_joints) {
        distance_native_points[distance_joints.size()] = {ToVec(desc.local_anchor_a), ToVec(desc.local_anchor_b)};
        auto joint = CreateDistanceJoint(desc, *bodies[desc.body_a], *bodies[desc.body_b]);
        joint->SetConstraintPriority(std::numeric_limits<uint32_t>::max());
        system.AddConstraint(joint);
        distance_joints.push_back(std::move(joint));
    }
    if (!followers.empty()) system.AddStepListener(this);
}

bool PhysicsWorld::Impl::ValidateBoneScales(std::span<const float> attributes) {
    for (const auto i : asset.writeback_bones) {
        const int parent_index = asset.desc.bones[i].parent_index;
        const auto& parent = parent_index < 0 ? root : frames[parent_index];
        const auto a = attributes.subspan(kBoneAttributeFloats * i, kBoneAttributeFloats);
        const float sx = a[6], sy = a[7], sz = a[8];
        auto& frame = frames[i];
        frame.zero_scale = parent.zero_scale || sx == 0 || sy == 0 || sz == 0;
        const bool local_neg = sx < 0 || sy < 0 || sz < 0;
        frame.negative_scale = !frame.zero_scale && (parent.negative_scale || local_neg);
        frame.negative_source = frame.negative_scale
                                    ? (parent.negative_scale ? parent.negative_source : static_cast<int32_t>(i))
                                    : -1;
        const bool local_uniform = sx > 0 && sx == sy && sy == sz;
        frame.uniform_scale = parent.uniform_scale && local_uniform;
        frame.nonuniform_source = frame.uniform_scale
                                      ? -1
                                      : (!parent.uniform_scale ? parent.nonuniform_source : static_cast<int32_t>(i));
        if (frame.zero_scale || frame.negative_scale) {
            frame.scale = 0;
            frame.min_scale = 0;
            frame.max_scale = 0;
            frame.range_source = -1;
        } else {
            const float local_min = std::min({sx, sy, sz});
            const float local_max = std::max({sx, sy, sz});
            frame.min_scale = parent.min_scale * local_min;
            frame.max_scale = parent.max_scale * local_max;
            if (local_uniform) {
                frame.scale = parent.scale * sx;
            } else {
                // Preserve volume for Mode 0 / Mode 2 bodies under positive non-uniform ancestor animation scales.
                frame.scale = static_cast<float>(parent.scale * std::cbrt(static_cast<double>(sx) *
                                                                          static_cast<double>(sy) *
                                                                          static_cast<double>(sz)));
            }
            const bool in_range = frame.min_scale >= 0.01f && frame.max_scale <= 100.f &&
                                  frame.scale >= 0.01f && frame.scale <= 100.f;
            frame.range_source = in_range ? -1 : (parent.range_source >= 0 ? parent.range_source : static_cast<int32_t>(i));
        }
        frame.hidden = parent.hides_children || (a[9] != 0 && a[10] != 0);
        frame.hides_children = parent.hides_children || a[10] != 0;
    }
    for (const auto& body : asset.desc.bodies) {
        if (body.bone_index < 0) continue;
        const auto& frame = frames[body.bone_index];
        if (frame.zero_scale) continue;
        if (frame.negative_scale) {
            last_invalid_input = {InvalidInputReason::kNegativeScale, frame.negative_source};
            return false;
        }
        if (frame.range_source >= 0) {
            last_invalid_input = {InvalidInputReason::kScaleOutOfRange, frame.range_source};
            return false;
        }
        if (body.mode == BodyMode::kPhysics && !frame.uniform_scale) {
            last_invalid_input = {InvalidInputReason::kNonUniformScale, frame.nonuniform_source};
            return false;
        }
    }
    return true;
}

void PhysicsWorld::Impl::SampleBones(std::span<const float> attributes) {
    for (const auto i : asset.pose_bones) {
        const auto& bone = asset.desc.bones[i];
        const auto parent_index = bone.parent_index;
        const auto& parent = parent_index < 0 ? root : frames[parent_index];
        const auto parent_pivot = parent_index < 0 ? Vec3::sZero() : ToVec(asset.desc.bones[parent_index].geom_pivot_px);
        const auto a = attributes.subspan(kBoneAttributeFloats * i, kBoneAttributeFloats);
        const Vec3 scale(a[6], a[7], a[8]);
        auto& f = frames[i];
        f.local_pos = (ToVec(bone.geom_pivot_px) - parent_pivot + Vec3(-a[3], a[4], a[5])) / 16;
        f.local_rot = Euler(a[0], a[1], a[2]);
        f.pose = {parent.pose.pos + parent.linear.Multiply3x3(f.local_pos),
                  (parent.pose.rot * f.local_rot).Normalized()};
        // A separately named motion reference may have nonuniformly scaled ancestors.
        f.linear = parent.linear.Multiply3x3(Mat44::sRotation(f.local_rot)).PreScaled(scale);
    }
}

const BoneFrame& PhysicsWorld::Impl::BodyFrame(size_t i) const {
    const auto bone = asset.desc.bodies[i].bone_index;
    return bone < 0 ? root : frames[bone];
}

RigidPose PhysicsWorld::Impl::AnimatedBody(size_t i, float scale) const {
    return Attach(BodyFrame(i).pose, scale, asset.desc.bodies[i]);
}

const RigidPose& PhysicsWorld::Impl::Reference(size_t i) const {
    const auto index = asset.desc.bodies[i].immobile_ref_bone_index;
    return index < 0 ? root.pose : frames[index].pose;
}

bool PhysicsWorld::Impl::RescaleBody(size_t i, float scale, bool keep_pivot) {
    auto& body = *bodies[i];
    const auto& desc = asset.desc.bodies[i];
    const Vec3 inertia = asset.base_inverse_inertia[i] / (scale * scale);
    if (body.IsDynamic() && (!Finite(inertia) || inertia.ReduceMin() <= 0)) return false;

    // Supported primitive shapes are centered. Adjust only the bound origin offset
    // so changing geometry leaves the solved bone pivot and both velocities intact.
    const auto bone_rotation = body.GetRotation() * ToQuat(desc.local_rot).Conjugated();
    const auto center = body.GetPosition() + bone_rotation *
        (ToVec(desc.local_pos) * (scale - body_states[i].current_scale));
    if (keep_pivot && !Finite(center)) return false;
    if (desc.shape_type != ShapeType::kNone) {
        if (!Finite(ToVec(desc.shape_params) * scale)) return false;
        ShapeRefC shape = asset.shapes[i];
        if (scale != 1) shape = new ScaledShape(shape, Vec3::sReplicate(scale));
        system.GetBodyInterfaceNoLock().SetShape(body.GetID(), shape, false, EActivation::DontActivate);
    }
    if (keep_pivot)
        system.GetBodyInterfaceNoLock().SetPosition(body.GetID(), center, EActivation::DontActivate);
    if (body.IsDynamic()) body.GetMotionProperties()->SetInverseInertia(inertia, Quat::sIdentity());
    body_states[i].current_scale = scale;
    return true;
}

bool PhysicsWorld::Impl::UpdateParts(bool reset) {
    auto& api = system.GetBodyInterfaceNoLock();
    for (size_t i = 0; i < bodies.size(); ++i) {
        auto& state = body_states[i];
        const auto& frame = BodyFrame(i);
        const auto& desc = asset.desc.bodies[i];
        const auto reason = frame.zero_scale ? BodyDisableReason::kZeroScale :
            (frame.hidden && desc.disable_when_hidden ? BodyDisableReason::kHidden : BodyDisableReason::kNone);
        const auto id = bodies[i]->GetID();
        const bool was_disabled = state.disable_reason != BodyDisableReason::kNone;
        state.disable_reason = reason;
        state.animation_scale = frame.scale;
        state.rescaled = false;
        if (reason != BodyDisableReason::kNone) {
            if (!was_disabled) {
                api.DeactivateBody(id);
                api.SetObjectLayer(id, kAnchor);
                api.InvalidateContactCache(id);
            }
            continue;
        }

        const bool reseed = reset || was_disabled;
        if (frame.scale != state.current_scale) {
            if (!RescaleBody(i, frame.scale, !reseed)) return false;
            state.rescaled = true;
        }
        if (reseed) {
            const auto pose = AnimatedBody(i, state.current_scale);
            if (!Finite(pose)) return false;
            api.SetPositionRotationAndVelocity(id, pose.pos, pose.rot, Vec3::sZero(), Vec3::sZero());
            api.InvalidateContactCache(id);
            if (bodies[i]->IsDynamic() && desc.immobile > 0) {
                const auto& reference = Reference(i);
                if (!Finite(reference)) return false;
                history[i] = {reference};
            }
            if (was_disabled) {
                api.SetObjectLayer(id, BodyLayer(desc));
                api.ActivateBody(id);
            }
        }
    }
    for (size_t i = 0; i < joints.size(); ++i) {
        auto& joint = *joints[i];
        const auto& desc = asset.desc.joints[i];
        const auto& a = body_states[desc.body_a];
        const auto& b = body_states[desc.body_b];
        if (a.rescaled || b.rescaled) {
            const auto change_anchor = [&](size_t end, uint16_t body, const Float3& anchor, float scale) {
                const auto next = ToVec(anchor) * scale;
                if (!Finite(next)) return false;
                auto previous = [&] {
                    return end == 0 ? joint.GetConstraintToBody1Matrix().GetTranslation() :
                                      joint.GetConstraintToBody2Matrix().GetTranslation();
                };
                const auto delta = previous() - next;
                if (!Finite(delta)) return false;
                // Read back Jolt's point so repeated scale changes do not accumulate roundoff.
                joint.NotifyShapeChanged(bodies[body]->GetID(), delta);
                native_points[i][end] = previous();
                return true;
            };
            if (a.rescaled) {
                const auto min = ToVec(desc.trans_min) * a.current_scale;
                const auto max = ToVec(desc.trans_max) * a.current_scale;
                if (!Finite(min) || !Finite(max) ||
                    !change_anchor(0, desc.body_a, desc.local_anchor_a, a.current_scale)) return false;
                joint.SetTranslationLimits(min, max);
            }
            if (b.rescaled && !change_anchor(1, desc.body_b, desc.local_anchor_b, b.current_scale)) return false;
        }
        const bool enabled = a.disable_reason == BodyDisableReason::kNone && b.disable_reason == BodyDisableReason::kNone;
        if (enabled && (reset || !joint.GetEnabled())) joint.ResetWarmStart();
        if (enabled != joint.GetEnabled()) joint.SetEnabled(enabled);
    }
    for (size_t i = 0; i < distance_joints.size(); ++i) {
        auto& joint = *distance_joints[i];
        const auto& desc = asset.desc.distance_joints[i];
        const auto& a = body_states[desc.body_a];
        const auto& b = body_states[desc.body_b];
        if (a.rescaled || b.rescaled) {
            const auto change_anchor = [&](size_t end, uint16_t body, const Float3& anchor, float scale) {
                const auto next = ToVec(anchor) * scale;
                if (!Finite(next)) return false;
                auto previous = [&] {
                    return end == 0 ? joint.GetConstraintToBody1Matrix().GetTranslation() :
                                      joint.GetConstraintToBody2Matrix().GetTranslation();
                };
                const auto delta = previous() - next;
                if (!Finite(delta)) return false;
                joint.NotifyShapeChanged(bodies[body]->GetID(), delta);
                distance_native_points[i][end] = previous();
                return true;
            };
            if (a.rescaled && !change_anchor(0, desc.body_a, desc.local_anchor_a, a.current_scale)) return false;
            if (b.rescaled && !change_anchor(1, desc.body_b, desc.local_anchor_b, b.current_scale)) return false;
            const float scale = std::sqrt(a.current_scale * b.current_scale);
            const float min_d = desc.min_distance * scale;
            const float max_d = desc.max_distance * scale;
            if (!std::isfinite(min_d) || !std::isfinite(max_d) || min_d > max_d) return false;
            joint.SetDistance(min_d, max_d);
        }
        const bool enabled = a.disable_reason == BodyDisableReason::kNone && b.disable_reason == BodyDisableReason::kNone;
        if (enabled && (reset || !joint.GetEnabled())) joint.ResetWarmStart();
        if (enabled != joint.GetEnabled()) joint.SetEnabled(enabled);
    }
    return true;
}

bool PhysicsWorld::Impl::PrepareStep(float dt, int substeps) {
    auto& api = system.GetBodyInterfaceNoLock();
    for (size_t i = 0; i < bodies.size(); ++i) {
        const auto& state = body_states[i];
        if (state.disable_reason != BodyDisableReason::kNone) continue;
        auto& body = *bodies[i];
        const auto& desc = asset.desc.bodies[i];
        if (desc.mode == BodyMode::kBone) {
            auto target = AnimatedBody(i, state.current_scale);
            if (!Finite(target)) return false;
            api.MoveKinematic(body.GetID(), target.pos, target.rot, dt);
            continue;
        }
        const auto index = desc.bone_index;
        const auto relative = index < 0 ? root.pose.rot :
            frames[index].pose.rot * ToQuat(asset.desc.bones[index].bind_rot_quat).Conjugated();
        const float upright = std::max(0.f, (relative * Vec3::sAxisY()).Dot(against_gravity));
        body.GetMotionProperties()->SetGravityFactor(against_gravity == Vec3::sZero() ? 0.f :
            desc.gravity_scale * (1 - desc.gravity_falloff * upright));
    }
    for (size_t i = 0; i < joints.size(); ++i) {
        const auto& joint = asset.desc.joints[i];
        if (joint.target_pose == TargetPose::kAnimation && joints[i]->GetEnabled()) {
            const auto a = AnimatedBody(joint.body_a, body_states[joint.body_a].current_scale);
            const auto b = AnimatedBody(joint.body_b, body_states[joint.body_b].current_scale);
            if (!Finite(a) || !Finite(b)) return false;
            const auto target = AnimationJointTarget(joint, a, b, native_points[i]);
            joints[i]->SetTargetPositionCS(target.pos);
            joints[i]->SetTargetOrientationCS(target.rot);
        }
    }
    for (auto i : followers) {
        if (body_states[i].disable_reason != BodyDisableReason::kNone) continue;
        auto& body = *bodies[i];
        const auto& desc = asset.desc.bodies[i];
        auto& h = history[i];
        const auto& next = Reference(i);
        const float alpha = desc.immobile;
        const Vec3 velocity = (next.pos - h.previous.pos) / dt;
        const Vec3 linear = body.GetLinearVelocity() + alpha * (velocity - h.velocity);
        h.target_velocity = alpha * velocity;
        h.substep_decay = std::exp(-desc.linear_decay_rate * (dt / substeps));
        const Quat delta = (next.rot * h.previous.rot.Conjugated()).Normalized();
        const Quat turn = Quat::sIdentity().SLERP(delta, alpha).Normalized();
        const auto arm = body.GetPosition() - h.previous.pos;
        const auto center = h.previous.pos + turn * arm;
        const auto transported = h.target_velocity + turn * (linear - h.target_velocity);
        if (!Finite(center) || !std::isfinite(transported.LengthSq())) return false;
        api.SetPositionAndRotation(body.GetID(), center, (turn * body.GetRotation()).Normalized(),
                                   EActivation::DontActivate);
        body.SetLinearVelocityClamped(transported);
        body.SetAngularVelocityClamped(turn * body.GetAngularVelocity());
        h.previous = next;
        h.velocity = velocity;
    }
    return true;
}

void PhysicsWorld::Impl::OnStep(const PhysicsStepListenerContext&) {
    for (auto i : followers) {
        if (body_states[i].disable_reason != BodyDisableReason::kNone) continue;
        auto& body = *bodies[i];
        const auto& h = history[i];
        body.SetLinearVelocityClamped(h.target_velocity + (body.GetLinearVelocity() - h.target_velocity) * h.substep_decay);
    }
}

bool PhysicsWorld::Impl::Finish(std::span<float> output) {
    for (const Body* b : bodies) {
        if (!Finite(b->GetCenterOfMassPosition()) || !Finite(b->GetRotation()) ||
            !Finite(b->GetLinearVelocity()) || !Finite(b->GetAngularVelocity())) return false;
    }
    size_t slot = 0;
    auto& api = system.GetBodyInterfaceNoLock();
    for (const auto i : asset.writeback_bones) {
        const int parent = asset.desc.bones[i].parent_index;
        const auto& frame = frames[i];
        if (!asset.dynamic_lineage[i]) {
            finals[i] = frame.pose;
            continue;
        }
        const bool parent_dynamic = parent >= 0 && asset.dynamic_lineage[parent];
        const auto& pf = parent < 0 ? root.pose : finals[parent];
        const float ps = parent < 0 ? 1.f : frames[parent].scale;
        // Preserve exact non-uniformly scaled attachment positions from purely animated ancestors.
        RigidPose animated = parent_dynamic
                                 ? RigidPose{pf.pos + pf.rot * (frame.local_pos * ps),
                                             (pf.rot * frame.local_rot).Normalized()}
                                 : frame.pose;
        const int index = asset.dynamic_body_by_bone[i];
        if (index < 0) {
            finals[i] = animated;
            continue;
        }
        const auto& state = body_states[index];
        if (state.disable_reason != BodyDisableReason::kNone) {
            finals[i] = animated;
            std::fill_n(staged.begin() + slot, kBoneDeltaFloats - 1, 0.f);
            staged[slot + kBoneDeltaFloats - 1] = 1.f;
            slot += kBoneDeltaFloats;
            continue;
        }
        const Body& body = *bodies[index];
        const auto& desc = asset.desc.bodies[index];
        const Quat solved = (body.GetRotation() * ToQuat(desc.local_rot).Conjugated()).Normalized();
        const Vec3 offset = solved * (ToVec(desc.local_pos) * state.current_scale);
        Vec3 translation = Vec3::sZero();
        Vec3 solved_pos = animated.pos;
        if (desc.mode == BodyMode::kPhysicsBone) {
            const auto center = animated.pos + offset;
            if (!Finite(center)) return false;
            // Snap only the center; integration and contact impulses retain their velocities.
            api.SetPosition(body.GetID(), center, EActivation::DontActivate);
        } else {
            solved_pos = body.GetPosition() - offset;
            translation = (pf.rot.Conjugated() * (solved_pos - animated.pos)) / ps;
        }
        const Quat rotation = (animated.rot.Conjugated() * solved).Normalized();
        if (!Finite(translation) || !Finite(rotation)) return false;
        finals[i] = {solved_pos, solved};
        const auto t = ToArray(translation);
        const auto q = ToArray(rotation);
        std::copy(t.begin(), t.end(), staged.begin() + slot);
        std::copy(q.begin(), q.end(), staged.begin() + slot + 3);
        slot += kBoneDeltaFloats;
    }
    std::copy(staged.begin(), staged.end(), output.begin());
    return true;
}

StepResult PhysicsWorld::Impl::Process(SampleAction action, const EntityRootTransform& sample, double dt,
                                        std::span<const float> attributes, std::span<float> output) {
    YSM_PROFILE_ZONE("YSM/C++/PhysicsWorld.Process");
    assert(attributes.size() == asset.desc.bones.size() * kBoneAttributeFloats);
    assert((action == SampleAction::kHold || action == SampleAction::kReuse) || output.size() == staged.size());
    auto finite = [](auto value) { return std::isfinite(value); };
    if (!std::isfinite(dt)) {
        last_invalid_input = {InvalidInputReason::kNonFiniteDt, -1};
        return StepResult::kInvalidInput;
    }
    if (!std::ranges::all_of(sample.position, finite) || !std::ranges::all_of(sample.rotation, finite)) {
        last_invalid_input = {InvalidInputReason::kNonFiniteRoot, -1};
        return StepResult::kInvalidInput;
    }
    for (size_t k = 0; k < attributes.size(); ++k) {
        if (!std::isfinite(attributes[k])) {
            last_invalid_input = {InvalidInputReason::kNonFiniteAttribute,
                                  static_cast<int32_t>(k / kBoneAttributeFloats)};
            return StepResult::kInvalidInput;
        }
    }
    if (!ValidateBoneScales(attributes)) return StepResult::kInvalidInput;
    if (action == SampleAction::kHold || action == SampleAction::kReuse) return StepResult::kSkipped;
    int substeps = 1;
    const float duration = static_cast<float>(dt);
    if (action == SampleAction::kAdvance) {
        if (!(duration > 0 && dt < 0.25)) {
            last_invalid_input = {InvalidInputReason::kInvalidDtRange, -1};
            return StepResult::kInvalidInput;
        }
        substeps = std::clamp(static_cast<int>(std::ceil(duration / 0.05f - 1e-6f)), 1, 4);
    }
    if (action == SampleAction::kReset) origin = sample.position;
    const DVec3 offset(sample.position[0] - origin[0], sample.position[1] - origin[1], sample.position[2] - origin[2]);
    Vec3 relative(offset);
    if (offset.LengthSq() > 64.0 * 64.0) {
        auto& api = system.GetBodyInterfaceNoLock();
        for (auto* body : bodies)
            api.SetPosition(body->GetID(), body->GetPosition() - relative, EActivation::DontActivate);
        for (auto i : followers) history[i].previous.pos -= relative;
        origin = sample.position;
        relative = Vec3::sZero();
    }
    root.pose = {relative, ToQuat(sample.rotation)};
    root.linear = Mat44::sRotation(root.pose.rot);
    SampleBones(attributes);
    const bool reset = action == SampleAction::kReset;
    if (!UpdateParts(reset)) return StepResult::kSolverFault;
    if (reset) {
        std::ranges::fill(output, 0.f);
        for (size_t i = 6; i < output.size(); i += kBoneDeltaFloats) output[i] = 1.f;
        last_invalid_input = {};
        return StepResult::kReset;
    }
    if (!PrepareStep(duration, substeps)) return StepResult::kSolverFault;
    TempAllocatorMalloc temp_allocator;
    const auto error = system.Update(duration, substeps, &temp_allocator, &jobs);
    if (error != EPhysicsUpdateError::None || !Finish(output)) return StepResult::kSolverFault;
    last_invalid_input = {};
    return StepResult::kOk;
}

PhysicsWorld::PhysicsWorld(std::shared_ptr<const PhysicsAsset> asset, WorldConfig config)
    : impl_(std::make_unique<Impl>(std::move(asset), config)) {}
PhysicsWorld::~PhysicsWorld() { SetDebugContactCapture(false); }
InputDiagnostic PhysicsWorld::LastInvalidInput() const { return impl_->last_invalid_input; }
StepResult PhysicsWorld::Process(SampleAction action, const EntityRootTransform& root, double dt,
                                 std::span<const float> attributes, std::span<float> output) {
    if (!impl_->capture) return impl_->Process(action, root, dt, attributes, output);
    auto& capture = *impl_->capture;
    if (action == SampleAction::kAdvance) capture.Begin();
    const auto result = impl_->Process(action, root, dt, attributes, output);
    if (action != SampleAction::kReuse || result != StepResult::kSkipped) capture.sampled = result == StepResult::kOk;
    return result;
}
}  // namespace ysm::physics
