#pragma once

#include "bridge.h"

#include <proto/storage/storage.proto.h>

namespace ysm::lib::storage_bridge {

template <typename Message>
absl::StatusOr<Message> Decode(const Database& db, jint size) {
    if (size < 0 || size > db.request_capacity)
        return absl::InvalidArgumentError("Invalid storage request length"_sv);
    if (size == 0) return Message{};
    // Bytes beyond the encoded length can belong to an earlier request.
    const std::string_view input(db.request.get(), static_cast<std::size_t>(size));
    Message message{};
    try {
        struct_pb::from_pb(message, input);
    } catch (const std::bad_alloc&) {
        throw;
    } catch (const std::exception&) {
        return absl::InvalidArgumentError("Invalid storage protobuf"_sv);
    }
    return message;
}

absl::StatusOr<std::vector<storage::CacheLocation>> Locations(const Database& db, jint size);

using Reply = proto::storage::StorageReply;
void Fill(Reply& reply, std::vector<storage::PlayerFact> rows);
void Fill(Reply& reply, std::vector<storage::RoamingFields> rows);
void Fill(Reply& reply, std::vector<std::string> rows);
void Fill(Reply& reply, std::vector<storage::CacheLocation> rows);
void Fill(Reply& reply, std::vector<storage::ExactFile> rows);
void Fill(Reply& reply, std::vector<storage::CacheMatch> rows);
void Fill(Reply& reply, std::vector<storage::BakeObject> rows);
void Fill(Reply& reply, std::vector<storage::CacheSource> rows);
void Fill(Reply& reply, std::vector<storage::ConvertedObject> rows);
void Fill(Reply& reply, std::vector<storage::CacheMaintenance> rows);
void Fill(Reply& reply, std::vector<storage::CacheScope> rows);
void Fill(Reply& reply, std::vector<storage::ContentReferences> rows);
void Serialize(Database& db, storage::Result result, Reply& reply);

template <typename T>
void Encode(Database& db, storage::Values<T> values) {
    // Record the transaction before any conversion or serialization can allocate.
    db.phase = values.result.transaction;
    db.delivering = true;
    Reply reply;
    reply.count = static_cast<std::uint32_t>(values.values.size());
    if constexpr (std::integral<T>) {
        if (reply.count == 1) reply.number = static_cast<std::uint64_t>(values.values.front());
        else if (reply.count != 0) reply.file_ids.assign(values.values.begin(), values.values.end());
    } else {
        Fill(reply, std::move(values.values));
    }
    Serialize(db, values.result, reply);
}

template <typename Function>
absl::StatusOr<jobject> Complete(JNIEnv_* env, Database& db, Function&& function) {
    Encode(db, function());
    return Borrow(env, db);
}

template <typename Index>
absl::StatusOr<jobject> PublishExactMany(JNIEnv_* env, const Access<Index>& owner, jint kind, jint size,
    const CancellationState& cancelled) {
    YSM_DECLARE_OR_RETURN(batch, Decode<proto::storage::ExactPublications>(*owner.db, size));
    std::vector<storage::ExactPublication> files;
    files.reserve(batch.rows.size());
    for (auto& row : batch.rows)
        files.push_back({row.key, {row.file.file_id, std::move(row.file.instance)}, row.file.content_hash});
    return Complete(env, *owner.db, [&] {
        return owner->PublishExactMany(static_cast<storage::ArtifactKind>(kind), files, cancelled);
    });
}

}  // namespace ysm::lib::storage_bridge
