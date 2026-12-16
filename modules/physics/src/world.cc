#include "world_impl.h"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <limits>
#include <mutex>
#include <numbers>

#include <Jolt/Core/JobSystemSingleThreaded.h>
#include <Jolt/Core/TempAllocator.h>
#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Collision/Shape/ScaledShape.h>

#include "joints.h"
#include "profile.h"

namespace ysm::physics {
namespace {
using namespace JPH;

// Update runs jobs inline and releases its handles before returning. A world can
// migrate between workers, so retain one page per overlapping update, not per thread.
struct JobContext {
    JobSystemSingleThreaded jobs{cMaxPhysicsJobs};
    std::unique_ptr<JobContext> next;
};

EPhysicsUpdateError UpdateSystem(PhysicsSystem& system, float duration, int substeps) {
    // First use follows InitializePhysics, so idle pages are freed before Jolt teardown.
    static std::mutex mutex;
    static std::unique_ptr<JobContext> idle;
    std::unique_ptr<JobContext> context;
    {
        std::lock_guard lock(mutex);
        if (idle) {
            context = std::move(idle);
            idle = std::move(context->next);
        }
    }
    if (!context) context = std::make_unique<JobContext>();
    TempAllocatorMalloc allocator;
    const auto error = system.Update(duration, substeps, &allocator, &context->jobs);
    // An exception may leave unfinished jobs. Only recycle after a normal return.
    {
        std::lock_guard lock(mutex);
        context->next = std::move(idle);
        idle = std::move(context);
    }
    return error;
}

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
      frames(layout.bones.size()), finals(layout.bones.size()), history(asset.desc.bodies.size()),
      staged(kBoneDeltaFloats * layout.dynamic_bones.size()) {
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
            const auto& bone = layout.bones[desc.bone_index];
            bind = {ToVec(bone.bind_pos_m), ToQuat(bone.bind_rot_quat)};
        }
        const auto initial = Attach(bind, 1, desc);
        const bool dynamic = desc.mode != BodyMode::kBone;
        BodyCreationSettings body(asset.shapes[i], initial.pos, initial.rot,
                                  dynamic ? EMotionType::Dynamic : EMotionType::Kinematic, BodyLayer(desc));
        body.mUserData = i;
        body.mCollisionGroup = CollisionGroup(layout.filter, 0, i);
        body.mAllowSleeping = false;
        body.mLinearDamping = layout.follows[i] ? 0 : desc.linear_decay_rate;
        body.mAngularDamping = desc.angular_decay_rate;
        body.mFriction = desc.friction;
        body.mRestitution = desc.restitution;
        if (dynamic) {
            body.mOverrideMassProperties = EOverrideMassProperties::MassAndInertiaProvided;
            body.mMassPropertiesOverride = asset.mass_properties[i];
            if (layout.follows[i]) followers.push_back(static_cast<uint16_t>(i));
        }
        auto* created = api.CreateBody(body);
        if (!created) throw WorldCreationFailure{};
        bodies.push_back(created);
        api.AddBody(created->GetID(), EActivation::Activate);
    }
    for (const auto& desc : asset.desc.joints) {
        native_points[joints.size()] = {ToVec(desc.local_anchor_a), ToVec(desc.local_anchor_b)};
        auto joint = CreateJoint(desc, *bodies[desc.body_a], *bodies[desc.body_b]);
        const int child = layout.hard_limit_children[joints.size()];
        using End = SixDOFConstraint::EHardLimitChild;
        if (child >= 0) {
            joint->SetHardLimitChild(child == desc.body_b ? End::Body2 : End::Body1);
            const int bone = asset.desc.bodies[child].bone_index;
            joint->SetConstraintPriority(bone >= 0 ? uint32_t(bone) : uint32_t(layout.bones.size()));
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

void PhysicsWorld::Impl::SampleBones(std::span<const float> attributes) {
    for (const auto i : layout.pose_bones) {
        const auto& bone = layout.bones[i];
        const auto parent_index = bone.parent_index;
        const auto& parent = parent_index < 0 ? root : frames[parent_index];
        const auto parent_pivot = parent_index < 0 ? Vec3::sZero() : ToVec(layout.bones[parent_index].geom_pivot_px);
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

float PhysicsWorld::Impl::GravityFactor(const RigidBodyDesc& desc, const BoneFrame& frame) const {
    const auto index = desc.bone_index;
    const auto relative = index < 0 ? root.pose.rot :
        frame.pose.rot * ToQuat(layout.bones[index].bind_rot_quat).Conjugated();
    const float upright = std::max(0.f, (relative * Vec3::sAxisY()).Dot(against_gravity));
    return against_gravity == Vec3::sZero() ? 0.f : desc.gravity_scale * (1 - desc.gravity_falloff * upright);
}

StepResult PhysicsWorld::Impl::UpdateParts(bool reset, float dt, std::span<const float> parameters) {
    if (!parameters.empty()) ApplyBodyParameters(parameters);
    auto& api = system.GetBodyInterfaceNoLock();
    for (size_t i = 0; i < bodies.size(); ++i) {
        auto& state = body_states[i];
        const auto& frame = BodyFrame(i);
        const auto& desc = body_values[i];
        const auto reason = !desc.active ? BodyDisableReason::kAuthor : frame.zero_scale ? BodyDisableReason::kZeroScale :
            (frame.hidden && desc.disable_when_hidden ? BodyDisableReason::kHidden : BodyDisableReason::kNone);
        const auto id = bodies[i]->GetID();
        const bool was_disabled = state.disable_reason != BodyDisableReason::kNone;
        // A paused endpoint still contributes its animation scale to the distance window.
        state.rescaled = state.animation_scale != frame.scale;
        state.animation_scale = frame.scale;
        if (reason != BodyDisableReason::kNone) {
            state.disable_reason = reason;
            if (!was_disabled) {
                api.DeactivateBody(id);
                api.SetObjectLayer(id, kAnchor);
                api.InvalidateContactCache(id);
            }
            continue;
        }

        const bool reseed = reset || was_disabled;
        if (frame.scale != state.current_scale) {
            if (!RescaleBody(i, frame.scale, !reseed)) return StepResult::kSolverFault;
            state.rescaled = true;
        }
        if (desc.mode != BodyMode::kBone) {
            const float factor = GravityFactor(desc, frame);
            if (!Finite(system.GetGravity() * factor)) {
                last_invalid_input = {InvalidInputReason::kNonFiniteParameter, -1};
                return StepResult::kInvalidInput;
            }
            bodies[i]->GetMotionProperties()->SetGravityFactor(factor);
        }
        if (reseed) {
            const auto pose = AnimatedBody(i, state.current_scale);
            if (!Finite(pose)) return StepResult::kSolverFault;
            api.SetPositionRotationAndVelocity(id, pose.pos, pose.rot, Vec3::sZero(), Vec3::sZero());
            api.InvalidateContactCache(id);
            if (layout.follows[i]) {
                const auto& reference = Reference(i);
                if (!Finite(reference)) return StepResult::kSolverFault;
                history[i] = {reference};
            }
            if (was_disabled) {
                api.SetObjectLayer(id, BodyLayer(desc));
                api.ActivateBody(id);
                state.disable_reason = BodyDisableReason::kNone;
            }
        } else if (desc.mode == BodyMode::kBone) {
            const auto target = AnimatedBody(i, state.current_scale);
            if (!Finite(target)) return StepResult::kSolverFault;
            api.MoveKinematic(id, target.pos, target.rot, dt);
        }
    }
    const auto update_anchors = [&](auto& joint, const auto& desc, auto& points) {
        const auto& a = body_states[desc.body_a];
        const auto& b = body_states[desc.body_b];
        const auto change = [&](size_t end, uint16_t body, const Float3& anchor, float scale) {
            const auto next = ToVec(anchor) * scale;
            const auto read = [&] {
                return end == 0 ? joint.GetConstraintToBody1Matrix().GetTranslation() :
                                  joint.GetConstraintToBody2Matrix().GetTranslation();
            };
            const auto delta = read() - next;
            if (!Finite(delta)) return false;
            // Read back Jolt's point so repeated scale changes do not accumulate roundoff.
            joint.NotifyShapeChanged(bodies[body]->GetID(), delta);
            points[end] = read();
            return true;
        };
        // Reset may follow a rejected sample that updated only some constraints.
        return (!(a.rescaled || reset) || change(0, desc.body_a, desc.local_anchor_a, a.current_scale)) &&
               (!(b.rescaled || reset) || change(1, desc.body_b, desc.local_anchor_b, b.current_scale));
    };
    const auto set_participation = [&](auto& joint, const auto& desc) {
        const bool enabled = desc.active && body_states[desc.body_a].disable_reason == BodyDisableReason::kNone &&
                             body_states[desc.body_b].disable_reason == BodyDisableReason::kNone;
        if (enabled && (reset || !joint.GetEnabled())) joint.ResetWarmStart();
        if (enabled != joint.GetEnabled()) joint.SetEnabled(enabled);
        return enabled;
    };
    for (size_t i = 0; i < joints.size(); ++i) {
        auto& joint = *joints[i];
        const auto& desc = joint_values[i];
        const auto& a = body_states[desc.body_a];
        const auto& b = body_states[desc.body_b];
        if (reset || a.rescaled || b.rescaled) {
            if (!update_anchors(joint, desc, native_points[i])) return StepResult::kSolverFault;
            if (reset || a.rescaled) {
                const auto min = ToVec(desc.trans_min) * a.current_scale;
                const auto max = ToVec(desc.trans_max) * a.current_scale;
                if (!Finite(min) || !Finite(max)) return StepResult::kSolverFault;
                joint.SetTranslationLimits(min, max);
            }
        }
        if (joint_values.Dynamic(i)) ApplyJointParameters(i, parameters);
        if (!set_participation(joint, desc)) continue;
        const bool moving = desc.limit_pose == TargetPose::kAnimation;
        const bool follow = desc.target_pose == TargetPose::kAnimation;
        if (!moving && !follow) {
            if (joint_values.Dynamic(i)) {
                joint.SetTargetPositionCS(Vec3::sZero());
                joint.SetTargetOrientationCS(Quat::sIdentity());
            }
            continue;
        }
        const auto target = AnimationJointTarget(desc, AnimatedBody(desc.body_a, a.current_scale),
                                                AnimatedBody(desc.body_b, b.current_scale), native_points[i]);
        if (!Finite(target)) return StepResult::kSolverFault;
        if (moving) {
            // The limits move even with the motors off. Rest remains in the original binding frame.
            joint.SetConstraintOrientation1((ToQuat(desc.local_frame_a) * target.rot).Normalized());
            joint.SetTargetOrientationCS(follow ? Quat::sIdentity() : target.rot.Conjugated());
        } else {
            joint.SetTargetPositionCS(target.pos);
            joint.SetTargetOrientationCS(target.rot);
        }
    }
    for (size_t i = 0; i < distance_joints.size(); ++i) {
        auto& joint = *distance_joints[i];
        const bool dynamic = distance_values.Dynamic(i);
        if (dynamic) ApplyDistanceParameters(i, parameters);
        const auto& desc = distance_values[i];
        const auto& a = body_states[desc.body_a];
        const auto& b = body_states[desc.body_b];
        const bool rescale = reset || a.rescaled || b.rescaled;
        if (rescale && !update_anchors(joint, desc, distance_native_points[i])) return StepResult::kSolverFault;
        if (dynamic || rescale) {
            const float scale = std::sqrt(a.animation_scale * b.animation_scale);
            const float min_d = desc.min_distance * scale;
            const float max_d = desc.max_distance * scale;
            if (!std::isfinite(max_d)) {
                last_invalid_input = {InvalidInputReason::kNonFiniteParameter, -1};
                return StepResult::kInvalidInput;
            }
            if (joint.GetMinDistance() != min_d || joint.GetMaxDistance() != max_d)
                joint.SetDistance(min_d, max_d);
        }
        set_participation(joint, desc);
    }
    return StepResult::kOk;
}

bool PhysicsWorld::Impl::PrepareStep(float dt, int substeps) {
    auto& api = system.GetBodyInterfaceNoLock();
    for (auto i : followers) {
        if (body_states[i].disable_reason != BodyDisableReason::kNone) continue;
        auto& body = *bodies[i];
        const auto& desc = body_values[i];
        auto& h = history[i];
        const auto& next = Reference(i);
        const float alpha = desc.immobile;
        const Vec3 velocity = (next.pos - h.previous.pos) / dt;
        h.target_velocity = alpha * velocity;
        h.substep_decay = std::exp(-desc.linear_decay_rate * (dt / substeps));
        // Jolt adds gravity after OnStep. Decay that increment too, so relative
        // damping reduces to Jolt's (v + g * h) * retention at zero follow.
        auto& motion = *body.GetMotionProperties();
        motion.SetGravityFactor(motion.GetGravityFactor() * h.substep_decay);
        if (alpha == 0) {
            h.previous = next;
            h.velocity = velocity;
            continue;
        }
        const Vec3 linear = body.GetLinearVelocity() + alpha * (velocity - h.velocity);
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

bool PhysicsWorld::Impl::Finish(std::span<const float> attributes, std::span<float> output) {
    for (const Body* b : bodies) {
        if (!Finite(b->GetCenterOfMassPosition()) || !Finite(b->GetRotation()) ||
            !Finite(b->GetLinearVelocity()) || !Finite(b->GetAngularVelocity())) return false;
    }
    size_t slot = 0;
    auto& api = system.GetBodyInterfaceNoLock();
    for (const auto i : layout.writeback_bones) {
        const int parent = layout.bones[i].parent_index;
        auto& frame = frames[i];
        if (!layout.dynamic_lineage[i]) {
            finals[i] = frame.pose;
            continue;
        }
        const bool parent_dynamic = parent >= 0 && layout.dynamic_lineage[parent];
        const auto& pf = parent < 0 ? root.pose : finals[parent];
        const auto& parent_frame = parent < 0 ? root : frames[parent];
        const float ps = parent_frame.scale;
        auto animated = frame.pose;
        if (parent_dynamic) {
            const auto offset = parent_frame.uniform_scale ? pf.rot * (frame.local_pos * ps)
                                                           : parent_frame.linear.Multiply3x3(frame.local_pos);
            animated = {pf.pos + offset, (pf.rot * frame.local_rot).Normalized()};
        }
        const int index = layout.dynamic_body_by_bone[i];
        finals[i] = animated;
        Vec3 translation = Vec3::sZero();
        Quat rotation = Quat::sIdentity();
        if (index >= 0 && body_states[index].disable_reason == BodyDisableReason::kNone) {
            const Body& body = *bodies[index];
            const auto& desc = asset.desc.bodies[index];
            const Quat solved = (body.GetRotation() * ToQuat(desc.local_rot).Conjugated()).Normalized();
            const Vec3 offset = solved * (ToVec(desc.local_pos) * body_states[index].current_scale);
            if (desc.mode == BodyMode::kPhysicsBone) {
                const auto center = animated.pos + offset;
                if (!Finite(center)) return false;
                // Snap only the center; integration and contact impulses retain their velocities.
                api.SetPosition(body.GetID(), center, EActivation::DontActivate);
            } else {
                finals[i].pos = body.GetPosition() - offset;
                translation = (pf.rot.Conjugated() * (finals[i].pos - animated.pos)) / ps;
            }
            finals[i].rot = solved;
            rotation = (animated.rot.Conjugated() * solved).Normalized();
            if (!Finite(translation) || !Finite(rotation)) return false;
        }
        if (!frame.uniform_scale) {
            // Extract applies local rotation, physics delta, then per-axis scale. Descendant pivots
            // need that same basis even through intermediate bones without bodies.
            const auto basis = parent_dynamic && parent_frame.uniform_scale
                                   ? Mat44::sRotation(pf.rot).PreScaled(Vec3::sReplicate(ps))
                                   : parent_frame.linear;
            const auto scale = attributes.subspan(kBoneAttributeFloats * i + 6, 3);
            frame.linear = basis.Multiply3x3(Mat44::sRotation(frame.local_rot * rotation))
                               .PreScaled(Vec3(scale[0], scale[1], scale[2]));
        }
        if (index < 0) continue;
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
                                        std::span<const float> attributes, std::span<float> output,
                                        std::span<const float> parameters) {
    YSM_PROFILE_ZONE("YSM/C++/PhysicsWorld.Process");
    assert(attributes.size() == layout.bones.size() * kBoneAttributeFloats);
    assert((action == SampleAction::kHold || action == SampleAction::kReuse) || output.size() == staged.size());
    last_invalid_input = layout.ValidateInput(asset.desc.bodies, sample, dt, attributes, frames);
    if (last_invalid_input.reason != InvalidInputReason::kNone) return StepResult::kInvalidInput;
    if (action == SampleAction::kHold || action == SampleAction::kReuse) return StepResult::kSkipped;
    assert(parameters.size() == layout.slots.size());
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
    const auto parts = UpdateParts(reset, duration, parameters);
    if (parts != StepResult::kOk) return parts;
    if (reset) {
        std::ranges::fill(output, 0.f);
        for (size_t i = 6; i < output.size(); i += kBoneDeltaFloats) output[i] = 1.f;
        return StepResult::kReset;
    }
    if (!PrepareStep(duration, substeps)) return StepResult::kSolverFault;
    const auto error = UpdateSystem(system, duration, substeps);
    if (error != EPhysicsUpdateError::None || !Finish(attributes, output)) return StepResult::kSolverFault;
    return StepResult::kOk;
}

YSM_PIMPL_DEFINITION(PhysicsWorld)

PhysicsWorld::PhysicsWorld(std::shared_ptr<const PhysicsAsset> asset, WorldConfig config)
    : YSM_PIMPL_CONSTRUCT(std::move(asset), config) {}
PhysicsWorld::~PhysicsWorld() { SetDebugContactCapture(false); }
InputDiagnostic PhysicsWorld::LastInvalidInput() const { return Pimpl().last_invalid_input; }
StepResult PhysicsWorld::Process(SampleAction action, const EntityRootTransform& root, double dt,
                                 std::span<const float> attributes, std::span<float> output,
                                 std::span<const float> parameters) {
    auto& impl = Pimpl();
    if (!impl.capture) return impl.Process(action, root, dt, attributes, output, parameters);
    auto& capture = *impl.capture;
    if (action == SampleAction::kAdvance) capture.Begin();
    const auto result = impl.Process(action, root, dt, attributes, output, parameters);
    if (action != SampleAction::kReuse || result != StepResult::kSkipped) capture.sampled = result == StepResult::kOk;
    return result;
}
}  // namespace ysm::physics
