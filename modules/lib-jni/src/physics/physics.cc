#include <format>

#include <c_string_view.h>
#include <java/array.h>
#include <java/buffer.h>
#include <java/entry.h>
#include <java/opaque_ptr.h>

#include "../asset_result.h"
#include "compiled_spec.h"
#include "out_of_memory.h"

namespace ysm::lib::physics_bridge {
using namespace ysm::physics;
namespace {
struct World {
    explicit World(const std::shared_ptr<const PhysicsAsset>& asset)
        : simulation(asset), attributes(asset->BoneCount() * kBoneAttributeFloats),
          deltas(asset->DynamicBoneIndices().size() * kBoneDeltaFloats), parameters(asset->ParameterCount()) {}

    PhysicsWorld simulation;
    // Region copies keep JVM arrays unpinned throughout Jolt updates.
    std::vector<float> attributes, deltas, parameters;
};

template <class Binding>
absl::StatusOr<jlong> Prepare(JNIEnv_* env, AssetDesc desc, jshortArray indices) try {
    auto binding = std::make_shared<const Binding>(std::move(desc));
    const auto sorted = binding->DynamicBoneIndices();
    YSM_ASSERT(sorted.size() == size_t(env->GetArrayLength(indices)),
               absl::InvalidArgumentError("Mismatched physics writeback indices"_sv));
    YSM_RETURN_IF_ERROR(java::WriteShortArray<true>(env, indices, sorted));
    if (env->ExceptionCheck()) [[unlikely]] return jlong{0};
    return java::ShareOpaquePtr(binding);
} catch (const ConfigurationFailure&) {
    return absl::InvalidArgumentError("Unrepresentable static physics configuration"_sv);
}

absl::StatusOr<jlong> CreateBinding(JNIEnv_* env, jobject source, jlong flags, jshortArray indices, jint bones,
                                    jint bodies, jint joints, jint distance_joints, jint parameters, jint initial) {
    const auto dynamic_bones = env->GetArrayLength(indices);
    YSM_DECLARE_OR_RETURN(bytes, (java::BufferInput<true, true>::Get(env, source, flags)));
    YSM_DECLARE_OR_RETURN(desc, DecodeCompiledSpec(bytes, dynamic_bones));
    YSM_ASSERT((bones == -1 || desc.bones.size() == size_t(bones)) &&
                   desc.bodies.size() == size_t(bodies) && desc.joints.size() == size_t(joints) &&
                   desc.distance_joints.size() == size_t(distance_joints) &&
                   desc.slots.size() == size_t(parameters) && desc.initial_slots.size() == size_t(initial),
               absl::InvalidArgumentError(std::format(
                   "Mismatched physics binding counts (expected/actual): bones {}/{}, bodies {}/{}, joints {}/{}, "
                   "distance joints {}/{}, parameters {}/{}, initial {}/{}"_sv,
                   bones, desc.bones.size(), bodies, desc.bodies.size(), joints, desc.joints.size(), distance_joints,
                   desc.distance_joints.size(), parameters, desc.slots.size(), initial, desc.initial_slots.size())));
    if (initial) return Prepare<PhysicsTemplate>(env, std::move(desc), indices);
    return Prepare<PhysicsAsset>(env, std::move(desc), indices);
}

jlong PackDiagnostic(InputDiagnostic diag) {
    return static_cast<jlong>((uint64_t(static_cast<uint8_t>(diag.reason)) << 32) | uint32_t(diag.bone_index));
}

template <class Binding>
absl::Status WriteLayout(JNIEnv_* env, jlong ptr, jintArray parents, jfloatArray pivots, jintArray bindings,
                         jintArray children) {
    YSM_DECLARE_OR_RETURN(binding, java::CastOpaquePtr<const Binding>(ptr));
    const auto bones = binding->Bones();
    const auto bodies = binding->Bodies();
    const auto constrained = binding->HardLimitChildren();
    YSM_ASSERT(size_t(env->GetArrayLength(parents)) == bones.size() &&
                   size_t(env->GetArrayLength(pivots)) == 3 * bones.size() &&
                   size_t(env->GetArrayLength(bindings)) == 2 * bodies.size() &&
                   size_t(env->GetArrayLength(children)) == constrained.size(),
               absl::InvalidArgumentError("Mismatched physics layout arrays"_sv));
    YSM_RETURN_IF_ERROR(java::WriteIntArray<true>(env, parents, bones, &BoneBindDesc::parent_index));
    if (env->ExceptionCheck()) [[unlikely]] return OkStatus();
    std::vector<float> meters;
    meters.reserve(3 * bones.size());
    for (const auto& bone : bones) {
        for (const auto pixel : bone.geom_pivot_px) meters.push_back(pixel / 16.f);
    }
    YSM_RETURN_IF_ERROR(java::WriteFloatArray<true>(env, pivots, meters));
    if (env->ExceptionCheck()) [[unlikely]] return OkStatus();
    std::vector<int32_t> indices;
    indices.reserve(2 * bodies.size());
    for (const auto& body : bodies) {
        indices.push_back(body.bone_index);
        indices.push_back(body.immobile_ref_bone_index);
    }
    YSM_RETURN_IF_ERROR(java::WriteIntArray<true>(env, bindings, indices));
    if (env->ExceptionCheck()) [[unlikely]] return OkStatus();
    return java::WriteIntArray<true>(env, children, constrained);
}
}  // namespace

YSM_JNI_ENTRY(
    "Lcom/elfmcys/ysm/natives/render/NativePhysicsBinding;nCreate(Ljava/lang/Object;J[SIIIIII[[B)J",
    (source, flags, indices, bones, bodies, joints, distance_joints, parameters, initial, failure)) try {
    return DeliverAssetHandle(env, failure,
                              CreateBinding(env, source, flags, indices, bones, bodies, joints, distance_joints,
                                            parameters, initial));
} catch (const std::bad_alloc&) {
    return OutOfMemory(env);
}

YSM_JNI_ENTRY("Lcom/elfmcys/ysm/natives/render/NativePhysicsBinding;nLayout(JZ[I[F[I[I)Z",
              (ptr, unresolved, parents, pivots, bindings, children)) try {
    if (unresolved) return WriteLayout<PhysicsTemplate>(env, ptr, parents, pivots, bindings, children);
    return WriteLayout<PhysicsAsset>(env, ptr, parents, pivots, bindings, children);
} catch (const std::bad_alloc&) {
    return OutOfMemory(env);
}

YSM_JNI_ENTRY("Lcom/elfmcys/ysm/natives/render/NativePhysicsTemplate;nResolve(J[F)J",
              (ptr, values), jlong{-1}) try {
    YSM_DECLARE_OR_RETURN(binding, java::CastOpaquePtr<const PhysicsTemplate>(ptr));
    YSM_ASSERT(values && size_t(env->GetArrayLength(values)) == binding->InitialCount(),
               absl::InvalidArgumentError("Mismatched initial physics parameters"_sv));
    std::vector<float> batch(binding->InitialCount());
    YSM_RETURN_IF_ERROR(java::ReadFloatArray<true>(env, values, batch));
    if (env->ExceptionCheck()) [[unlikely]] return jlong{-1};
    return java::ShareOpaquePtr(binding->Resolve(batch));
} catch (const ConfigurationFailure&) {
    return jlong{0};
} catch (const std::bad_alloc&) {
    return OutOfMemory(env);
}

YSM_JNI_ENTRY("Lcom/elfmcys/ysm/natives/render/NativePhysicsTemplate;nValidate(JDDDDFFFF[F)J",
              (ptr, dt, x, y, z, qx, qy, qz, qw, attributes), jlong{-1}) try {
    YSM_DECLARE_OR_RETURN(binding, java::CastOpaquePtr<const PhysicsTemplate>(ptr));
    const auto count = binding->BoneCount() * kBoneAttributeFloats;
    YSM_ASSERT(attributes && size_t(env->GetArrayLength(attributes)) == count,
               absl::InvalidArgumentError("Mismatched physics bone attributes"_sv));
    std::vector<float> pose(count);
    YSM_RETURN_IF_ERROR(java::ReadFloatArray<true>(env, attributes, pose));
    if (env->ExceptionCheck()) [[unlikely]] return jlong{-1};
    return PackDiagnostic(binding->ValidateInput({{x, y, z}, {qx, qy, qz, qw}}, dt, pose));
} catch (const std::bad_alloc&) {
    return OutOfMemory(env);
}

YSM_JNI_ENTRY("Lcom/elfmcys/ysm/natives/render/NativePhysicsWorld;nCreate(J)J", (asset_ptr)) try {
    YSM_DECLARE_OR_RETURN(asset, java::CastOpaquePtr<const PhysicsAsset>(asset_ptr));
    return java::MakeOpaquePtr<World>(asset);
} catch (const WorldCreationFailure&) {
    return jlong{0};
} catch (const std::bad_alloc&) {
    return OutOfMemory(env);
}

YSM_JNI_ENTRY("Lcom/elfmcys/ysm/natives/render/NativePhysicsWorld;nProcess(JIDDDDFFFF[F[F[F)I",
              (ptr, action, dt, x, y, z, qx, qy, qz, qw, attributes, parameters, output), jint{-1}) try {
    YSM_DECLARE_OR_RETURN(world, java::CastOpaquePtr<World>(ptr));
    const auto sample = static_cast<SampleAction>(action);
    std::span<float> batch;
    if (sample == SampleAction::kReset || sample == SampleAction::kAdvance) batch = world->parameters;
    YSM_ASSERT((parameters ? size_t(env->GetArrayLength(parameters)) : 0) == batch.size(),
               absl::InvalidArgumentError("Mismatched physics parameters"_sv));
    if (!batch.empty()) {
        env->GetFloatArrayRegion(parameters, 0, static_cast<jsize>(batch.size()), batch.data());
        if (env->ExceptionCheck()) [[unlikely]] return jint{-1};
    }
    YSM_ASSERT(size_t(env->GetArrayLength(attributes)) == world->attributes.size(),
               absl::InvalidArgumentError("Mismatched physics bone attributes"_sv));
    if (!world->attributes.empty()) {
        env->GetFloatArrayRegion(attributes, 0, static_cast<jsize>(world->attributes.size()), world->attributes.data());
        if (env->ExceptionCheck()) [[unlikely]] return jint{-1};
    }
    const auto result = world->simulation.Process(sample, {{x, y, z}, {qx, qy, qz, qw}}, dt,
                                                  world->attributes, world->deltas, batch);
    // Reset's identity sample is shared by all worlds of the same immutable asset.
    if (result == StepResult::kOk) {
        YSM_RETURN_IF_ERROR(java::WriteFloatArray<true>(env, output, world->deltas));
    }
    return static_cast<jint>(result);
} catch (const std::bad_alloc&) {
    return OutOfMemory(env);
}

YSM_JNI_ENTRY("Lcom/elfmcys/ysm/natives/render/NativePhysicsWorld;nLastInvalidInput(J)J", (ptr), jlong{0}) try {
    YSM_DECLARE_OR_RETURN(world, java::CastOpaquePtr<World>(ptr));
    return PackDiagnostic(world->simulation.LastInvalidInput());
} catch (const std::bad_alloc&) {
    return OutOfMemory(env);
}

YSM_JNI_ENTRY("Lcom/elfmcys/ysm/natives/render/NativePhysicsWorld;nSetDebugContactCapture(JZ)V",
              (ptr, enabled)) try {
    YSM_DECLARE_OR_RETURN(world, java::CastOpaquePtr<World>(ptr));
    world->simulation.SetDebugContactCapture(enabled != JNI_FALSE);
    return OkStatus();
} catch (const std::bad_alloc&) {
    return OutOfMemory(env);
}

YSM_JNI_ENTRY("Lcom/elfmcys/ysm/natives/render/NativePhysicsWorld;nSnapshot(J[F[J[J[F)I",
              (ptr, output, observed, touching, gravity_factors), jint{-1}) try {
    YSM_DECLARE_OR_RETURN(world, java::CastOpaquePtr<World>(ptr));
    const auto snapshot = world->simulation.ReadDebugSnapshot(gravity_factors != nullptr);
    if (!snapshot.contacts) return jint{-2};
    const auto& contacts = *snapshot.contacts;
    constexpr size_t kBodyStride = 23, kJointStride = 52, kDistanceJointStride = 15;
    const size_t value_count = snapshot.gravity.size() + kBodyStride * snapshot.bodies.size() +
                               kJointStride * snapshot.joints.size() + kDistanceJointStride * snapshot.distance_joints.size();
    YSM_ASSERT(output && observed && touching && size_t(env->GetArrayLength(output)) == value_count &&
                   (!gravity_factors || size_t(env->GetArrayLength(gravity_factors)) == snapshot.bodies.size()) &&
                   size_t(env->GetArrayLength(observed)) == contacts.observed.size() &&
                   size_t(env->GetArrayLength(touching)) == contacts.touching.size(),
               absl::InvalidArgumentError("Mismatched physics debug output arrays"_sv));
    std::vector<float> values;
    values.reserve(value_count);
    values.append_range(snapshot.gravity);
    for (const auto& body : snapshot.bodies) {
        values.push_back(static_cast<float>(body.mode));
        values.push_back(static_cast<float>(body.shape_type));
        values.append_range(body.shape_params);
        values.append_range(body.position);
        values.append_range(body.rotation);
        values.push_back(body.effective_scale);
        values.push_back(static_cast<float>(body.disable_reason));
        values.push_back(body.active ? 1.f : 0.f);
        values.append_range(std::array{body.gravity_scale, body.gravity_falloff, body.immobile,
                                       body.linear_decay_rate, body.angular_decay_rate, body.friction, body.restitution});
        values.push_back(body.mass);
    }
    for (const auto& joint : snapshot.joints) {
        values.push_back(joint.body_a);
        values.push_back(joint.body_b);
        values.push_back(static_cast<float>(joint.limit));
        values.append_range(joint.anchor_a);
        values.append_range(joint.anchor_b);
        values.append_range(joint.frame_a);
        values.append_range(joint.animation_target_axis);
        values.push_back(joint.enabled ? 1.f : 0.f);
        values.push_back(static_cast<float>(joint.hard_limit_child));
        values.append_range(std::array{joint.twist, joint.swing_y, joint.swing_z, joint.axis_angle});
        values.push_back(static_cast<float>(joint.disable_reason));
        values.push_back(joint.active ? 1.f : 0.f);
        values.push_back(static_cast<float>(joint.target_pose));
        values.push_back(joint.cone_half_angle);
        values.append_range(joint.lin_spring_p1);
        values.append_range(joint.lin_spring_p2);
        values.append_range(joint.ang_spring_p1);
        values.append_range(joint.ang_spring_p2);
        values.append_range(joint.target_position_cs);
        values.append_range(joint.target_rotation_cs);
        values.append_range(joint.rot_limit);
        values.push_back(joint.translation_locked ? 1.f : 0.f);
    }
    for (const auto& joint : snapshot.distance_joints) {
        values.push_back(joint.body_a);
        values.push_back(joint.body_b);
        values.append_range(joint.anchor_a);
        values.append_range(joint.anchor_b);
        values.push_back(joint.min_distance);
        values.push_back(joint.max_distance);
        values.push_back(joint.enabled ? 1.f : 0.f);
        values.push_back(static_cast<float>(joint.disable_reason));
        values.push_back(joint.active ? 1.f : 0.f);
        values.push_back(joint.spring_p1);
        values.push_back(joint.spring_p2);
    }
    YSM_RETURN_IF_ERROR(java::WriteFloatArray<true>(env, output, values));
    if (env->ExceptionCheck()) [[unlikely]] return jint{-1};
    YSM_RETURN_IF_ERROR(java::WriteLongArray<true>(env, observed, contacts.observed));
    if (env->ExceptionCheck()) [[unlikely]] return jint{-1};
    YSM_RETURN_IF_ERROR(java::WriteLongArray<true>(env, touching, contacts.touching));
    if (gravity_factors && !env->ExceptionCheck()) {
        YSM_RETURN_IF_ERROR(java::WriteFloatArray<true>(env, gravity_factors, snapshot.gravity_factors));
    }
    if (env->ExceptionCheck()) [[unlikely]] return jint{-1};
    return contacts.sampled ? jint{1} : jint{0};
} catch (const std::bad_alloc&) {
    return OutOfMemory(env);
}
}  // namespace ysm::lib::physics_bridge
