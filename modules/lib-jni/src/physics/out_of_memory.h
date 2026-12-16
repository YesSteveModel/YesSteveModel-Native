#pragma once

#include <absl/status/status.h>
#include <java/ref.h>

namespace ysm::lib::physics_bridge {
inline absl::Status OutOfMemory(JNIEnv_* env) {
    if (!env->ExceptionCheck()) {
        auto type = java::LocalRef(env, env->FindClass("java/lang/OutOfMemoryError"));
        if (type) env->ThrowNew(type.get(), "Native physics allocation failed");
    }
    // Empty status messages use Abseil's inline code representation even under allocator exhaustion.
    return absl::ResourceExhaustedError("");
}
}
