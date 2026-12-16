#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include <c_string_view.h>
#include <java/opaque_ptr.h>
#include <java/ref.h>
#include <scope_guard.h>
#include <storage/bake_index.h>
#include <storage/cache_catalog.h>
#include <storage/cache_remote.h>
#include <storage/coordinator.h>
#include <storage/database_file.h>
#include <storage/player_data.h>

namespace ysm::lib::storage_bridge {

// NativeBusinessObject serializes requests, borrowed replies and close per handle.
// Keep transport state out of the SQLite implementation and alive even on failed opens.
struct Database {
    std::variant<std::monostate, std::unique_ptr<storage::PlayerData>, std::unique_ptr<storage::Coordinator>,
        std::unique_ptr<storage::CacheCatalog>,
        std::unique_ptr<storage::CacheRemote>, std::unique_ptr<storage::BakeIndex>> store;
    // Java caches a direct view of this allocation. Only nReserveRequest may replace it.
    std::unique_ptr<char[]> request;
    jint request_capacity = 0;
    std::string reply;
    storage::TransactionPhase phase = storage::TransactionPhase::kUnknown;
    bool delivering = false;
};

template <typename T>
struct Access {
    std::shared_ptr<Database> db;
    T* store;
    T* operator->() const { return store; }
};

template <typename T>
absl::StatusOr<Access<T>> AcquireDatabase(jlong handle) {
    YSM_DECLARE_OR_RETURN(db, java::AcquireOpaquePtr<Database>(handle));
    db->phase = storage::TransactionPhase::kUnknown;
    db->delivering = false;
    auto store = std::get_if<std::unique_ptr<T>>(&db->store);
    if (!store) return absl::InvalidArgumentError("Wrong storage database role"_sv);
    return Access<T>{std::move(db), store->get()};
}

absl::Status CheckJni(JNIEnv_* env);
absl::StatusOr<std::string> TextInput(JNIEnv_* env, jstring value);
absl::StatusOr<std::filesystem::path> PathInput(JNIEnv_* env, jstring value);

std::uint64_t Id(jlong value);
std::optional<std::uint64_t> After(jboolean present, jlong value);

class SchemaObserver {
public:
    SchemaObserver(JNIEnv_* env, jobject observer) noexcept;
    void operator()(int role) const noexcept;
private:
    JNIEnv_* env_;
    jobject observer_;
    jmethodID accept_ = nullptr;
};

void Encode(Database& db, storage::Result result);
absl::StatusOr<jobject> Borrow(JNIEnv_* env, Database& db);

template <typename Function>
absl::StatusOr<jlong> Open(JNIEnv_* env, Function&& function) {
    const auto handle = java::MakeOpaquePtr<Database>();
    auto cleanup = ScopeGuard([&] { java::DestroyOpaquePtr(handle); });
    YSM_DECLARE_OR_RETURN(db, java::AcquireOpaquePtr<Database>(handle));
    auto [owner, result] = function();
    if (owner) db->store = std::move(owner);
    else if (result.outcome == storage::Outcome::kFound)
        return absl::InternalError("Successful storage open has no owner"_sv);
    Encode(*db, result);
    YSM_RETURN_IF_ERROR(CheckJni(env));
    cleanup.Release();
    return handle;
}

absl::StatusOr<std::vector<std::string>> ReferenceKeys(const Database& db, jint size);

}  // namespace ysm::lib::storage_bridge
