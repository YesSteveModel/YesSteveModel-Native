#include <java/array.h>
#include <java/buffer.h>
#include <java/entry.h>
#include <java/opaque_ptr.h>

#include "compiled_spec.h"
#include "out_of_memory.h"

namespace ysm::lib::physics_bridge {
using namespace ysm::physics;
namespace {
struct World {
    explicit World(const std::shared_ptr<const PhysicsAsset>& asset)
        : simulation(asset), attributes(asset->BoneCount() * kBoneAttributeFloats),
          deltas(asset->DynamicBoneIndices().size() * kBoneDeltaFloats) {}

    PhysicsWorld simulation;
    // Region copies keep JVM arrays unpinned throughout Jolt updates.
    std::vector<float> attributes, deltas;
};
}  // namespace

YSM_JNI_ENTRY(
    "Lcom/elfmcys/ysm/natives/render/NativePhysicsAsset;nCreate(Ljava/lang/Object;J[SIII)J",
    (source, flags, indices, bodies, joints, distance_joints)) try {
    const auto slots = env->GetArrayLength(indices);
    YSM_DECLARE_OR_RETURN(bytes, (java::BufferInput<true, true>::Get(env, source, flags)));
    YSM_DECLARE_OR_RETURN(desc, DecodeCompiledSpec(bytes, slots));
    YSM_ASSERT(desc.bodies.size() == size_t(bodies) && desc.joints.size() == size_t(joints) &&
                   desc.distance_joints.size() == size_t(distance_joints),
               absl::InvalidArgumentError("Mismatched physics asset counts"));
    auto asset = std::make_shared<const PhysicsAsset>(std::move(desc));
    const auto sorted = asset->DynamicBoneIndices();
    YSM_ASSERT(sorted.size() == size_t(slots), absl::InvalidArgumentError("Mismatched dynamic bone count"));
    YSM_RETURN_IF_ERROR(java::WriteShortArray<true>(env, indices, sorted));
    if (env->ExceptionCheck()) return jlong{0};
    return java::ShareOpaquePtr(asset);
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

YSM_JNI_ENTRY("Lcom/elfmcys/ysm/natives/render/NativePhysicsWorld;nProcess(JIDDDDFFFF[F[F)I",
              (ptr, action, dt, x, y, z, qx, qy, qz, qw, attributes, output), jint{-1}) try {
    YSM_DECLARE_OR_RETURN(world, java::CastOpaquePtr<World>(ptr));
    YSM_ASSERT(size_t(env->GetArrayLength(attributes)) == world->attributes.size(),
               absl::InvalidArgumentError("Mismatched physics bone attributes"));
    if (!world->attributes.empty()) {
        env->GetFloatArrayRegion(attributes, 0, static_cast<jsize>(world->attributes.size()), world->attributes.data());
        if (env->ExceptionCheck()) return jint{-1};
    }
    const auto result = world->simulation.Process(static_cast<SampleAction>(action),
        {{x, y, z}, {qx, qy, qz, qw}}, dt, world->attributes, world->deltas);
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
    const auto diag = world->simulation.LastInvalidInput();
    const uint64_t packed = (uint64_t(static_cast<uint8_t>(diag.reason)) << 32) | uint32_t(diag.bone_index);
    return static_cast<jlong>(packed);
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

YSM_JNI_ENTRY("Lcom/elfmcys/ysm/natives/render/NativePhysicsWorld;nSnapshot(J[F[J[J)I",
              (ptr, output, observed, touching), jint{-1}) try {
    YSM_DECLARE_OR_RETURN(world, java::CastOpaquePtr<World>(ptr));
    const auto snapshot = world->simulation.ReadDebugSnapshot();
    YSM_ASSERT(snapshot.contacts.has_value(), absl::FailedPreconditionError("Physics debug capture is disabled"));
    const auto& contacts = *snapshot.contacts;
    constexpr size_t kBodyStride = 14, kJointStride = 22, kDistanceJointStride = 11;
    const size_t value_count = kBodyStride * snapshot.bodies.size() + kJointStride * snapshot.joints.size() +
                               kDistanceJointStride * snapshot.distance_joints.size();
    YSM_ASSERT(output && observed && touching && size_t(env->GetArrayLength(output)) == value_count &&
                   size_t(env->GetArrayLength(observed)) == contacts.observed.size() &&
                   size_t(env->GetArrayLength(touching)) == contacts.touching.size(),
               absl::InvalidArgumentError("Mismatched physics debug output arrays"));
    std::vector<float> values;
    values.reserve(value_count);
    for (const auto& body : snapshot.bodies) {
        values.push_back(static_cast<float>(body.mode));
        values.push_back(static_cast<float>(body.shape_type));
        values.append_range(body.shape_params);
        values.append_range(body.position);
        values.append_range(body.rotation);
        values.push_back(body.effective_scale);
        values.push_back(static_cast<float>(body.disable_reason));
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
    }
    for (const auto& joint : snapshot.distance_joints) {
        values.push_back(joint.body_a);
        values.push_back(joint.body_b);
        values.append_range(joint.anchor_a);
        values.append_range(joint.anchor_b);
        values.push_back(joint.min_distance);
        values.push_back(joint.max_distance);
        values.push_back(joint.enabled ? 1.f : 0.f);
    }
    YSM_RETURN_IF_ERROR(java::WriteFloatArray<true>(env, output, values));
    if (env->ExceptionCheck()) return jint{-1};
    YSM_RETURN_IF_ERROR(java::WriteLongArray<true>(env, observed, contacts.observed));
    if (env->ExceptionCheck()) return jint{-1};
    YSM_RETURN_IF_ERROR(java::WriteLongArray<true>(env, touching, contacts.touching));
    if (env->ExceptionCheck()) return jint{-1};
    return contacts.sampled ? jint{1} : jint{0};
} catch (const std::bad_alloc&) {
    return OutOfMemory(env);
}
}  // namespace ysm::lib::physics_bridge
