#include "wire.h"

#include <algorithm>
#include <span>

#include <java/entry.h>
#include <storage/cache_remote.h>

namespace ysm::lib::storage_bridge {

YSM_JNI_ENTRY("Lcom/elfmcys/ysm/natives/storage/NativeCacheRemote;nAllocate(JIJ)Ljava/nio/ByteBuffer;", (handle, count, cancelled)) {
    YSM_DECLARE_OR_RETURN(owner, AcquireDatabase<storage::CacheRemote>(handle));
    YSM_DECLARE_OR_RETURN(token, java::AcquireOpaquePtr<CancellationState>(cancelled));
    return Complete(env, *owner.db, [&] { return owner->Allocate(*token, count); });
}

YSM_JNI_ENTRY("Lcom/elfmcys/ysm/natives/storage/NativeCacheRemote;nOpen(Ljava/lang/String;ZJLjava/util/function/IntConsumer;)J", (root, existing_only, cancelled, schema_committed), jlong{0}) {
    YSM_DECLARE_OR_RETURN(token, java::AcquireOpaquePtr<CancellationState>(cancelled));
    YSM_DECLARE_OR_RETURN(path, PathInput(env, root));
    return Open(env, [&] { return storage::CacheRemote::Open(path, *token, existing_only, SchemaObserver(env, schema_committed)); });
}

YSM_JNI_ENTRY("Lcom/elfmcys/ysm/natives/storage/NativeCacheRemote;nLookupExact(JILjava/lang/String;J)Ljava/nio/ByteBuffer;", (handle, kind, key, cancelled)) {
    YSM_DECLARE_OR_RETURN(owner, AcquireDatabase<storage::CacheRemote>(handle));
    YSM_DECLARE_OR_RETURN(token, java::AcquireOpaquePtr<CancellationState>(cancelled));
    YSM_DECLARE_OR_RETURN(text, TextInput(env, key));
    return Complete(env, *owner.db, [&] { return owner->LookupExact(static_cast<storage::ArtifactKind>(kind), text, *token); });
}

YSM_JNI_ENTRY("Lcom/elfmcys/ysm/natives/storage/NativeCacheRemote;nLookupExactMany(JIIJ)Ljava/nio/ByteBuffer;", (handle, kind, size, cancelled)) {
    YSM_DECLARE_OR_RETURN(owner, AcquireDatabase<storage::CacheRemote>(handle));
    YSM_DECLARE_OR_RETURN(token, java::AcquireOpaquePtr<CancellationState>(cancelled));
    YSM_DECLARE_OR_RETURN(keys, Decode<proto::storage::StorageKeys>(*owner.db, size));
    return Complete(env, *owner.db, [&] {
        return owner->LookupExactMany(static_cast<storage::ArtifactKind>(kind), keys.keys, *token);
    });
}

YSM_JNI_ENTRY("Lcom/elfmcys/ysm/natives/storage/NativeCacheRemote;nPublishExactMany(JIIJ)Ljava/nio/ByteBuffer;", (handle, kind, size, cancelled)) {
    YSM_DECLARE_OR_RETURN(owner, AcquireDatabase<storage::CacheRemote>(handle));
    YSM_DECLARE_OR_RETURN(token, java::AcquireOpaquePtr<CancellationState>(cancelled));
    return PublishExactMany(env, owner, kind, size, *token);
}

YSM_JNI_ENTRY("Lcom/elfmcys/ysm/natives/storage/NativeCacheRemote;nReferencesMany(JIJ)Ljava/nio/ByteBuffer;", (handle, size, cancelled)) {
    YSM_DECLARE_OR_RETURN(owner, AcquireDatabase<storage::CacheRemote>(handle));
    YSM_DECLARE_OR_RETURN(token, java::AcquireOpaquePtr<CancellationState>(cancelled));
    YSM_DECLARE_OR_RETURN(keys, ReferenceKeys(*owner.db, size));
    return Complete(env, *owner.db, [&] { return owner->ReferencesMany(keys, *token); });
}

YSM_JNI_ENTRY("Lcom/elfmcys/ysm/natives/storage/NativeCacheRemote;nPublishMetadata(JIJ)Ljava/nio/ByteBuffer;", (handle, size, cancelled)) {
    YSM_DECLARE_OR_RETURN(owner, AcquireDatabase<storage::CacheRemote>(handle));
    YSM_DECLARE_OR_RETURN(token, java::AcquireOpaquePtr<CancellationState>(cancelled));
    YSM_DECLARE_OR_RETURN(batch, Decode<proto::storage::RemoteMetadataBatch>(*owner.db, size));
    std::vector<storage::RemoteMetadata> rows;
    rows.reserve(batch.rows.size());
    for (auto& row : batch.rows)
        rows.push_back({{row.source, row.model, row.container}, {row.file.file_id, std::move(row.file.instance)}});
    return Complete(env, *owner.db, [&] { return owner->PublishMetadataMany(rows, *token); });
}

YSM_JNI_ENTRY("Lcom/elfmcys/ysm/natives/storage/NativeCacheRemote;nSetReferences(JIZJ)Ljava/nio/ByteBuffer;", (handle, size, present, cancelled)) {
    YSM_DECLARE_OR_RETURN(owner, AcquireDatabase<storage::CacheRemote>(handle));
    YSM_DECLARE_OR_RETURN(token, java::AcquireOpaquePtr<CancellationState>(cancelled));
    YSM_DECLARE_OR_RETURN(batch, Decode<proto::storage::CatalogSourceReferences>(*owner.db, size));
    std::vector<storage::SourceReference> rows;
    rows.reserve(batch.rows.size());
    for (const auto& row : batch.rows) rows.push_back({row.source, row.model, row.container});
    return Complete(env, *owner.db, [&] { return owner->SetReferences(rows, present, *token); });
}

YSM_JNI_ENTRY("Lcom/elfmcys/ysm/natives/storage/NativeCacheRemote;nSetReferencesComplete(JZJ)Ljava/nio/ByteBuffer;", (handle, complete, cancelled)) {
    YSM_DECLARE_OR_RETURN(owner, AcquireDatabase<storage::CacheRemote>(handle));
    YSM_DECLARE_OR_RETURN(token, java::AcquireOpaquePtr<CancellationState>(cancelled));
    return Complete(env, *owner.db, [&] { return owner->SetReferencesComplete(complete, *token); });
}

YSM_JNI_ENTRY("Lcom/elfmcys/ysm/natives/storage/NativeCacheRemote;nMaxUsage(JIJ)Ljava/nio/ByteBuffer;", (handle, size, cancelled)) {
    YSM_DECLARE_OR_RETURN(owner, AcquireDatabase<storage::CacheRemote>(handle));
    YSM_DECLARE_OR_RETURN(token, java::AcquireOpaquePtr<CancellationState>(cancelled));
    YSM_DECLARE_OR_RETURN(batch, Decode<proto::storage::RemoteUsageBatch>(*owner.db, size));
    std::vector<storage::RemoteUsage> rows;
    rows.reserve(batch.rows.size());
    for (const auto& row : batch.rows) rows.push_back({row.container, row.seconds});
    return Complete(env, *owner.db, [&] { return owner->MaxUsageMany(rows, *token); });
}

YSM_JNI_ENTRY("Lcom/elfmcys/ysm/natives/storage/NativeCacheRemote;nReadUsage(JLjava/lang/String;J)Ljava/nio/ByteBuffer;", (handle, container, cancelled)) {
    YSM_DECLARE_OR_RETURN(owner, AcquireDatabase<storage::CacheRemote>(handle));
    YSM_DECLARE_OR_RETURN(token, java::AcquireOpaquePtr<CancellationState>(cancelled));
    YSM_DECLARE_OR_RETURN(text, TextInput(env, container));
    return Complete(env, *owner.db, [&] { return owner->ReadUsage(text, *token); });
}

}  // namespace ysm::lib::storage_bridge
