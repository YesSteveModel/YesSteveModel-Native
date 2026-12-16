#include "wire.h"

#include <java/entry.h>

namespace ysm::lib::storage_bridge {

namespace {

storage::BakePartition Partition(const proto::storage::BakePartition& value) {
    return {value.kind, value.cache_version, value.container, value.binding, value.purpose};
}

storage::BakeKey Key(const proto::storage::BakeKey& value) {
    return {Partition(value.partition), value.exact, value.abi, value.capability, value.engine_package,
        value.compilation, value.frozen};
}

proto::storage::CacheLocation Location(const storage::CacheLocation& value) {
    return {value.file_id, value.instance, {}};
}

proto::storage::BakeKey Key(const storage::BakeKey& value) {
    const auto& partition = value.partition;
    return {{partition.kind, partition.cache_version, partition.container,
        partition.binding, partition.purpose}, value.exact, value.abi, value.capability, value.engine_package,
        value.compilation, value.frozen};
}

}  // namespace

void Fill(Reply& reply, std::vector<storage::CacheLocation> rows) {
    reply.locations.reserve(rows.size());
    for (const auto& row : rows) reply.locations.push_back(Location(row));
}

void Fill(Reply& reply, std::vector<storage::BakeObject> rows) {
    reply.bake_objects.reserve(rows.size());
    for (const auto& row : rows) reply.bake_objects.push_back({Location(row.location), Key(row.key)});
}

YSM_JNI_ENTRY("Lcom/elfmcys/ysm/natives/storage/NativeBakeIndex;nAllocate(JIJ)Ljava/nio/ByteBuffer;", (handle, count, cancelled)) {
    YSM_DECLARE_OR_RETURN(owner, AcquireDatabase<storage::BakeIndex>(handle));
    YSM_DECLARE_OR_RETURN(token, java::AcquireOpaquePtr<CancellationState>(cancelled));
    return Complete(env, *owner.db, [&] { return owner->Allocate(*token, count); });
}

YSM_JNI_ENTRY("Lcom/elfmcys/ysm/natives/storage/NativeBakeIndex;nOpen(Ljava/lang/String;ZJLjava/util/function/IntConsumer;)J", (root, read_only, cancelled, schema_committed), jlong{0}) {
    YSM_DECLARE_OR_RETURN(token, java::AcquireOpaquePtr<CancellationState>(cancelled));
    YSM_DECLARE_OR_RETURN(path, PathInput(env, root));
    return Open(env, [&] { return storage::BakeIndex::Open(path, read_only, *token, SchemaObserver(env, schema_committed)); });
}

YSM_JNI_ENTRY("Lcom/elfmcys/ysm/natives/storage/NativeBakeIndex;nPageObjects(JZJJ)Ljava/nio/ByteBuffer;", (handle, has_after, after, cancelled)) {
    YSM_DECLARE_OR_RETURN(owner, AcquireDatabase<storage::BakeIndex>(handle));
    YSM_DECLARE_OR_RETURN(token, java::AcquireOpaquePtr<CancellationState>(cancelled));
    return Complete(env, *owner.db, [&] { return owner->PageObjects(After(has_after, after), *token); });
}

YSM_JNI_ENTRY("Lcom/elfmcys/ysm/natives/storage/NativeBakeIndex;nRevoke(JIJ)Ljava/nio/ByteBuffer;", (handle, size, cancelled)) {
    YSM_DECLARE_OR_RETURN(owner, AcquireDatabase<storage::BakeIndex>(handle));
    YSM_DECLARE_OR_RETURN(token, java::AcquireOpaquePtr<CancellationState>(cancelled));
    YSM_DECLARE_OR_RETURN(rows, Locations(*owner.db, size));
    return Complete(env, *owner.db, [&] { return owner->RevokeMany(rows, *token); });
}

YSM_JNI_ENTRY("Lcom/elfmcys/ysm/natives/storage/NativeBakeIndex;nForget(JIJ)Ljava/nio/ByteBuffer;", (handle, size, cancelled)) {
    YSM_DECLARE_OR_RETURN(owner, AcquireDatabase<storage::BakeIndex>(handle));
    YSM_DECLARE_OR_RETURN(token, java::AcquireOpaquePtr<CancellationState>(cancelled));
    YSM_DECLARE_OR_RETURN(rows, Locations(*owner.db, size));
    return Complete(env, *owner.db, [&] { return owner->ForgetMany(rows, *token); });
}

YSM_JNI_ENTRY("Lcom/elfmcys/ysm/natives/storage/NativeBakeIndex;nLookupExactMany(JIJ)Ljava/nio/ByteBuffer;", (handle, size, cancelled)) {
    YSM_DECLARE_OR_RETURN(owner, AcquireDatabase<storage::BakeIndex>(handle));
    YSM_DECLARE_OR_RETURN(token, java::AcquireOpaquePtr<CancellationState>(cancelled));
    YSM_DECLARE_OR_RETURN(batch, Decode<proto::storage::BakeKeys>(*owner.db, size));
    std::vector<storage::BakeKey> keys;
    keys.reserve(batch.keys.size());
    for (const auto& key : batch.keys) keys.push_back(Key(key));
    return Complete(env, *owner.db, [&] { return owner->LookupExactMany(keys, *token); });
}

YSM_JNI_ENTRY("Lcom/elfmcys/ysm/natives/storage/NativeBakeIndex;nLookupExact(JIJ)Ljava/nio/ByteBuffer;", (handle, size, cancelled)) {
    YSM_DECLARE_OR_RETURN(owner, AcquireDatabase<storage::BakeIndex>(handle));
    YSM_DECLARE_OR_RETURN(token, java::AcquireOpaquePtr<CancellationState>(cancelled));
    YSM_DECLARE_OR_RETURN(value, Decode<proto::storage::BakeKey>(*owner.db, size));
    return Complete(env, *owner.db, [&] { return owner->LookupExact(Key(value), *token); });
}

YSM_JNI_ENTRY("Lcom/elfmcys/ysm/natives/storage/NativeBakeIndex;nHasPartition(JIJ)Ljava/nio/ByteBuffer;", (handle, size, cancelled)) {
    YSM_DECLARE_OR_RETURN(owner, AcquireDatabase<storage::BakeIndex>(handle));
    YSM_DECLARE_OR_RETURN(token, java::AcquireOpaquePtr<CancellationState>(cancelled));
    YSM_DECLARE_OR_RETURN(value, Decode<proto::storage::BakePartition>(*owner.db, size));
    return Complete(env, *owner.db, [&] {
        auto result = owner->HasPartition(Partition(value), *token);
        storage::Values<std::uint64_t> output{.result = result.result};
        for (const auto value : result.values) output.values.push_back(value);
        return output;
    });
}

YSM_JNI_ENTRY("Lcom/elfmcys/ysm/natives/storage/NativeBakeIndex;nOwnsFile(JJJ)Ljava/nio/ByteBuffer;", (handle, id, cancelled)) {
    YSM_DECLARE_OR_RETURN(owner, AcquireDatabase<storage::BakeIndex>(handle));
    YSM_DECLARE_OR_RETURN(token, java::AcquireOpaquePtr<CancellationState>(cancelled));
    return Complete(env, *owner.db, [&] {
        auto result = owner->OwnsFile(Id(id), *token);
        storage::Values<std::uint64_t> output{.result = result.result};
        for (const auto value : result.values) output.values.push_back(value);
        return output;
    });
}

YSM_JNI_ENTRY("Lcom/elfmcys/ysm/natives/storage/NativeBakeIndex;nPublish(JIJ)Ljava/nio/ByteBuffer;", (handle, size, cancelled)) {
    YSM_DECLARE_OR_RETURN(owner, AcquireDatabase<storage::BakeIndex>(handle));
    YSM_DECLARE_OR_RETURN(token, java::AcquireOpaquePtr<CancellationState>(cancelled));
    YSM_DECLARE_OR_RETURN(batch, Decode<proto::storage::BakeObjects>(*owner.db, size));
    std::vector<storage::BakeObject> rows;
    rows.reserve(batch.rows.size());
    for (auto& row : batch.rows)
        rows.push_back({{row.location.file_id, std::move(row.location.instance)}, Key(row.key)});
    return Complete(env, *owner.db, [&] { return owner->PublishMany(rows, *token); });
}

}  // namespace ysm::lib::storage_bridge
