#include "wire.h"

#include <java/entry.h>

namespace ysm::lib::storage_bridge {

absl::StatusOr<std::vector<std::string>> ReferenceKeys(const Database& db, jint size) {
    YSM_DECLARE_OR_RETURN(keys, Decode<proto::storage::ReferenceBatch>(db, size));
    if (keys.containers.empty() || keys.containers.size() > storage::kMaximumRows)
        return absl::InvalidArgumentError("Invalid reference batch"_sv);
    return std::move(keys.containers);
}

absl::StatusOr<std::vector<storage::CacheLocation>> Locations(const Database& db, jint size) {
    YSM_DECLARE_OR_RETURN(batch, Decode<proto::storage::CacheLocations>(db, size));
    if (batch.rows.empty() || batch.rows.size() > storage::kMaximumRows)
        return absl::InvalidArgumentError("Invalid location batch"_sv);
    std::vector<storage::CacheLocation> locations;
    locations.reserve(batch.rows.size());
    for (auto& row : batch.rows) locations.push_back({row.file_id, std::move(row.instance)});
    return locations;
}

void Fill(Reply& reply, std::vector<storage::CacheMatch> rows) {
    reply.matches.reserve(rows.size());
    for (auto& row : rows) {
        auto& match = reply.matches.emplace_back();
        if (row) match.file = proto::storage::CacheLocation{
            row->location.file_id, std::move(row->location.instance), std::move(row->content_hash)};
    }
}

void Fill(Reply& reply, std::vector<storage::ContentReferences> rows) {
    reply.references.reserve(rows.size());
    for (const auto& row : rows)
        reply.references.push_back({row.state, row.domains, row.incomplete_domains});
}

void Fill(Reply& reply, std::vector<storage::ExactFile> rows) {
    reply.locations.reserve(rows.size());
    for (auto& row : rows)
        reply.locations.push_back({row.location.file_id, std::move(row.location.instance), std::move(row.content_hash)});
}

YSM_JNI_ENTRY("Lcom/elfmcys/ysm/natives/storage/CacheStorageTypes;nDirectory(I)Ljava/lang/String;", (role)) {
    for (const auto& file : {storage::kCatalogFile, storage::kRemoteFile, storage::kBakeFile}) {
        if (file.role == role) {
            auto name = env->NewStringUTF(file.Directory().c_str());
            YSM_RETURN_IF_ERROR(CheckJni(env));
            return name;
        }
    }
    return absl::InvalidArgumentError("Unknown cache role"_sv);
}

void Encode(Database& db, storage::Result result) {
    db.phase = result.transaction;
    db.delivering = true;
    Reply reply;
    reply.count = 0;
    Serialize(db, result, reply);
}

void Serialize(Database& db, storage::Result result, Reply& reply) {
    reply.outcome = result.outcome;
    reply.failure = result.failure;
    reply.phase = result.transaction;
    struct_pb::to_pb(reply, db.reply);
}

absl::StatusOr<jobject> Borrow(JNIEnv_* env, Database& db) {
    if (db.reply.size() > INT32_MAX)
        return absl::ResourceExhaustedError("Storage result exceeds Java buffer size"_sv);
    auto buffer = env->NewDirectByteBuffer(db.reply.data(), static_cast<jlong>(db.reply.size()));
    YSM_RETURN_IF_ERROR(CheckJni(env));
    if (buffer) db.delivering = false;
    return buffer;
}

YSM_JNI_ENTRY("Lcom/elfmcys/ysm/natives/storage/NativeBusinessObject;nReserveRequest(JI)Ljava/nio/ByteBuffer;",
    (handle, size)) {
    YSM_DECLARE_OR_RETURN(db, java::AcquireOpaquePtr<Database>(handle));
    if (size <= 0) return absl::InvalidArgumentError("Invalid storage request size"_sv);
    if (size > db->request_capacity) {
        // No payload needs preserving. Publish the new address only after the JVM accepted the view.
        const auto growth = std::min<std::int64_t>(INT32_MAX, 2LL * db->request_capacity);
        const auto capacity = std::max<jint>({256, size, static_cast<jint>(growth)});
        auto request = std::make_unique<char[]>(capacity);
        auto view = env->NewDirectByteBuffer(request.get(), capacity);
        YSM_RETURN_IF_ERROR(CheckJni(env));
        if (!view) return absl::ResourceExhaustedError("Cannot borrow storage request buffer"_sv);
        db->request = std::move(request);
        db->request_capacity = capacity;
        return view;
    }
    return env->NewDirectByteBuffer(db->request.get(), db->request_capacity);
}

YSM_JNI_ENTRY("Lcom/elfmcys/ysm/natives/storage/StorageWire;nOpenReply(J)Ljava/nio/ByteBuffer;", (handle)) {
    YSM_DECLARE_OR_RETURN(db, java::AcquireOpaquePtr<Database>(handle));
    return Borrow(env, *db);
}

// A pre-JNI failure must not pick up a previous successful call's commit.
YSM_JNI_ENTRY("Lcom/elfmcys/ysm/natives/storage/StorageWire;nFailurePhase(JZ)I", (handle, borrowed), jint{-1}) {
    YSM_DECLARE_OR_RETURN(db, java::AcquireOpaquePtr<Database>(handle));
    if (!borrowed && !db->delivering) return static_cast<jint>(storage::TransactionPhase::kUnknown);
    db->delivering = false;
    return static_cast<jint>(std::exchange(db->phase, storage::TransactionPhase::kUnknown));
}

}  // namespace ysm::lib::storage_bridge
