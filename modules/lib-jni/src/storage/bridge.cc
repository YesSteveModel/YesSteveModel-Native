#include "bridge.h"

#include <bit>

#include <java/string.h>

namespace ysm::lib::storage_bridge {

absl::Status CheckJni(JNIEnv_* env) {
    return env->ExceptionCheck() ? absl::InternalError("JVM rejected storage carrier"_sv) : absl::OkStatus();
}
absl::StatusOr<std::string> TextInput(JNIEnv_* env, jstring value) {
    if (!value || env->GetStringLength(value) > 4096) return absl::InvalidArgumentError("Invalid storage text"_sv);
    auto text = java::StrToU8(env, value);
    YSM_RETURN_IF_ERROR(CheckJni(env));
    if (text.size() > 4096 || text.find('\0') != std::string::npos)
        return absl::InvalidArgumentError("Invalid storage text representation"_sv);
    return text;
}
absl::StatusOr<std::filesystem::path> PathInput(JNIEnv_* env, jstring value) {
    if (!value) return absl::InvalidArgumentError("Null business location"_sv);
    auto path = java::StrToPath(env, value);
    YSM_RETURN_IF_ERROR(CheckJni(env));
    return path;
}

std::uint64_t Id(jlong value) { return std::bit_cast<std::uint64_t>(value); }
std::optional<std::uint64_t> After(jboolean present, jlong value) {
    return present ? std::optional(Id(value)) : std::nullopt;
}

SchemaObserver::SchemaObserver(JNIEnv_* env, jobject observer) noexcept : env_(env), observer_(observer) {
    if (!observer_) return;
    auto type = java::LocalRef(env_, env_->GetObjectClass(observer_));
    if (type) accept_ = env_->GetMethodID(type.get(), "accept", "(I)V");
    if (env_->ExceptionCheck()) env_->ExceptionClear();
}

void SchemaObserver::operator()(int role) const noexcept {
    if (!accept_) return;
    env_->CallVoidMethod(observer_, accept_, static_cast<jint>(role));
    // Logging failure cannot reject a committed schema or prevent connection setup.
    if (env_->ExceptionCheck()) env_->ExceptionClear();
}

}  // namespace ysm::lib::storage_bridge
