#pragma once

#include <java/array.h>

namespace ysm::lib {
inline absl::StatusOr<jlong> DeliverAssetHandle(
    JNIEnv_* env, jobjectArray failure, absl::StatusOr<jlong> result) {
    if (!result.ok() && !env->ExceptionCheck()) [[unlikely]] {
        // Protobuf names use standard UTF-8, not JNI's modified UTF-8.
        auto detail = java::ByteArray(env, result.status().message());
        if (detail && !env->ExceptionCheck()) {
            env->SetObjectArrayElement(failure, 0, detail.get());
        }
    }
    return result;
}
}  // namespace ysm::lib
