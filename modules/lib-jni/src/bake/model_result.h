#pragma once

#include <c_string_view.h>
#include <gfx/bake/baked_model.h>
#include <java/array.h>
#include <java/opaque_ptr.h>
#include <java/ref.h>

namespace ysm::lib::bake {
namespace detail {
struct ModelRelease {
    JavaVM* vm;
    jobject observer;
    jmethodID run;

    void operator()(gfx::bake::BakedModel* model) const noexcept {
        delete model;
        JNIEnv* env = nullptr;
        // Java's handle and model-state owners release their references from JNI.
        if (vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_8) != JNI_OK)
            return;
        auto pending = java::LocalRef(env, env->ExceptionOccurred());
        if (pending)
            env->ExceptionClear();
        env->CallVoidMethod(observer, run);
        if (env->ExceptionCheck())
            env->ExceptionClear();
        env->DeleteGlobalRef(observer);
        if (pending)
            env->Throw(pending.get());
    }
};
}  // namespace detail
inline absl::StatusOr<jlong> DeliverModel(
    JNIEnv_* env, std::unique_ptr<gfx::bake::BakedModel> model,
    jshortArray sorted_bone_indices_array, jobject on_release = nullptr) {
    if (env->ExceptionCheck()) {
        return absl::CancelledError("Model delivery has a pending exception."_sv);
    }
    YSM_RETURN_IF_ERROR(java::WriteShortArray(
        env, sorted_bone_indices_array, model->Bones().sorted_bone_indices));
    if (env->ExceptionCheck()) {
        return absl::CancelledError("Model mapping delivery failed."_sv);
    }
    if (on_release) {
        JavaVM* vm = nullptr;
        auto type = java::LocalRef(env, env->GetObjectClass(on_release));
        auto run = type ? env->GetMethodID(type.get(), "run", "()V") : nullptr;
        if (run && env->GetJavaVM(&vm) == JNI_OK) {
            if (auto observer = env->NewGlobalRef(on_release); observer) {
                auto owner = std::shared_ptr<gfx::bake::BakedModel>(
                    model.release(), detail::ModelRelease{vm, observer, run});
                return java::ShareOpaquePtr(owner);
            }
        }
        if (env->ExceptionCheck())
            env->ExceptionClear();
    }
    return java::MakeOpaquePtr<gfx::bake::BakedModel>(std::move(*model));
}
}  // namespace ysm::lib::bake
