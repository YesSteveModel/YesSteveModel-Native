#include "wire.h"

#include <java/entry.h>

namespace ysm::lib::storage_bridge {
namespace {

proto::storage::CatalogConverted Converted(const storage::ConvertedObject& object) {
    return {object.location.file_id, object.location.instance, object.scope, object.cache_version,
        object.model, object.container, object.reusable};
}

// SQLite retains readable diagnostic names independently of their wire numbers.
using proto::storage::DiagnosticKind;
constexpr std::pair<DiagnosticKind, std::string_view> kDiagnosticNames[] = {
    {DiagnosticKind::kUnknownAudio, "UNKNOWN_AUDIO"},
    {DiagnosticKind::kInvalidAudio, "INVALID_AUDIO"},
    {DiagnosticKind::kMolangSyntaxDegraded, "MOLANG_SYNTAX_DEGRADED"},
    {DiagnosticKind::kPhysicsMode2Unanchored, "PHYSICS_MODE2_UNANCHORED"},
    {DiagnosticKind::kImageRecompressionFailed, "IMAGE_RECOMPRESSION_FAILED"},
};

std::string StoredName(DiagnosticKind kind) {
    for (auto [code, name] : kDiagnosticNames)
        if (kind == code) return std::string(name);
    throw std::invalid_argument("Unknown diagnostic kind");
}

DiagnosticKind WireKind(std::string_view stored) {
    for (auto [code, name] : kDiagnosticNames)
        if (stored == name) return code;
    return DiagnosticKind::kUnspecified;
}

storage::CacheSource ReadSource(proto::storage::CatalogSource row) {
    storage::CacheSource value{std::move(row.source), std::move(row.model), std::move(row.container),
        std::nullopt, std::move(row.observation), std::move(row.metadata_digest)};
    if (row.converted) {
        auto& item = *row.converted;
        value.converted = storage::ConvertedObject{{item.file_id, std::move(item.instance)}, std::move(item.scope),
            std::move(item.cache_version), std::move(item.model), std::move(item.container), item.reusable};
    }
    value.diagnostics.reserve(row.diagnostics.size());
    for (auto& item : row.diagnostics)
        value.diagnostics.push_back({StoredName(item.kind), std::move(item.location), std::move(item.detail),
            item.segment_index, item.source_offset});
    return value;
}

}  // namespace

void Fill(Reply& reply, std::vector<storage::CacheSource> rows) {
    reply.sources.reserve(rows.size());
    for (auto& value : rows) {
        auto& row = reply.sources.emplace_back();
        row.source = std::move(value.source);
        row.model = std::move(value.model);
        row.container = std::move(value.container);
        if (value.converted) row.converted = Converted(*value.converted);
        row.observation = std::move(value.observation);
        row.metadata_digest = std::move(value.metadata_digest);
        row.diagnostics.reserve(value.diagnostics.size());
        for (auto& item : value.diagnostics)
            row.diagnostics.push_back({WireKind(item.kind), std::move(item.location), std::move(item.detail),
                item.segment_index, item.source_offset});
    }
}

void Fill(Reply& reply, std::vector<storage::ConvertedObject> rows) {
    for (const auto& value : rows) reply.converted.push_back(Converted(value));
}

void Fill(Reply& reply, std::vector<storage::CacheMaintenance> rows) {
    for (const auto& value : rows)
        reply.maintenance.push_back({value.last_success_utc, value.reset_revision, value.pending_all});
}

void Fill(Reply& reply, std::vector<storage::CacheScope> rows) {
    for (const auto& value : rows) reply.scopes.push_back({value.scope, value.complete});
}

YSM_JNI_ENTRY("Lcom/elfmcys/ysm/natives/storage/NativeCacheCatalog;nAllocate(JIJ)Ljava/nio/ByteBuffer;", (handle, count, cancelled)) {
    YSM_DECLARE_OR_RETURN(owner, AcquireDatabase<storage::CacheCatalog>(handle));
    YSM_DECLARE_OR_RETURN(token, java::AcquireOpaquePtr<CancellationState>(cancelled));
    return Complete(env, *owner.db, [&] { return owner->Allocate(*token, count); });
}

YSM_JNI_ENTRY("Lcom/elfmcys/ysm/natives/storage/NativeCacheCatalog;nOpen(Ljava/lang/String;ZJLjava/util/function/IntConsumer;)J", (root, existing_only, cancelled, schema_committed), jlong{0}) {
    YSM_DECLARE_OR_RETURN(token, java::AcquireOpaquePtr<CancellationState>(cancelled));
    YSM_DECLARE_OR_RETURN(path, PathInput(env, root));
    return Open(env, [&] { return storage::CacheCatalog::Open(path, *token, existing_only, SchemaObserver(env, schema_committed)); });
}

YSM_JNI_ENTRY("Lcom/elfmcys/ysm/natives/storage/NativeCacheCatalog;nLookupExact(JILjava/lang/String;J)Ljava/nio/ByteBuffer;", (handle, kind, key, cancelled)) {
    YSM_DECLARE_OR_RETURN(owner, AcquireDatabase<storage::CacheCatalog>(handle));
    YSM_DECLARE_OR_RETURN(token, java::AcquireOpaquePtr<CancellationState>(cancelled));
    YSM_DECLARE_OR_RETURN(text, TextInput(env, key));
    return Complete(env, *owner.db, [&] { return owner->LookupExact(static_cast<storage::ArtifactKind>(kind), text, *token); });
}

YSM_JNI_ENTRY("Lcom/elfmcys/ysm/natives/storage/NativeCacheCatalog;nLookupExactMany(JIIJ)Ljava/nio/ByteBuffer;", (handle, kind, size, cancelled)) {
    YSM_DECLARE_OR_RETURN(owner, AcquireDatabase<storage::CacheCatalog>(handle));
    YSM_DECLARE_OR_RETURN(token, java::AcquireOpaquePtr<CancellationState>(cancelled));
    YSM_DECLARE_OR_RETURN(keys, Decode<proto::storage::StorageKeys>(*owner.db, size));
    return Complete(env, *owner.db, [&] {
        return owner->LookupExactMany(static_cast<storage::ArtifactKind>(kind), keys.keys, *token);
    });
}

YSM_JNI_ENTRY("Lcom/elfmcys/ysm/natives/storage/NativeCacheCatalog;nPublishExactMany(JIIJ)Ljava/nio/ByteBuffer;", (handle, kind, size, cancelled)) {
    YSM_DECLARE_OR_RETURN(owner, AcquireDatabase<storage::CacheCatalog>(handle));
    YSM_DECLARE_OR_RETURN(token, java::AcquireOpaquePtr<CancellationState>(cancelled));
    return PublishExactMany(env, owner, kind, size, *token);
}

YSM_JNI_ENTRY("Lcom/elfmcys/ysm/natives/storage/NativeCacheCatalog;nLookupSources(JLjava/lang/String;IJ)Ljava/nio/ByteBuffer;", (handle, scope, size, cancelled)) {
    YSM_DECLARE_OR_RETURN(owner, AcquireDatabase<storage::CacheCatalog>(handle));
    YSM_DECLARE_OR_RETURN(token, java::AcquireOpaquePtr<CancellationState>(cancelled));
    YSM_DECLARE_OR_RETURN(scope_text, TextInput(env, scope));
    YSM_DECLARE_OR_RETURN(batch, Decode<proto::storage::StorageKeys>(*owner.db, size));
    return Complete(env, *owner.db, [&] { return owner->LookupSources(scope_text, batch.keys, *token); });
}

YSM_JNI_ENTRY("Lcom/elfmcys/ysm/natives/storage/NativeCacheCatalog;nPageSources(JLjava/lang/String;Ljava/lang/String;J)Ljava/nio/ByteBuffer;", (handle, scope, source, cancelled)) {
    YSM_DECLARE_OR_RETURN(owner, AcquireDatabase<storage::CacheCatalog>(handle));
    YSM_DECLARE_OR_RETURN(token, java::AcquireOpaquePtr<CancellationState>(cancelled));
    YSM_DECLARE_OR_RETURN(scope_text, TextInput(env, scope));
    YSM_DECLARE_OR_RETURN(source_text, TextInput(env, source));
    return Complete(env, *owner.db, [&] { return owner->PageSources(scope_text, source_text, *token); });
}

YSM_JNI_ENTRY("Lcom/elfmcys/ysm/natives/storage/NativeCacheCatalog;nPublishSources(JLjava/lang/String;IJ)Ljava/nio/ByteBuffer;",
    (handle, scope, size, cancelled)) {
    YSM_DECLARE_OR_RETURN(owner, AcquireDatabase<storage::CacheCatalog>(handle));
    YSM_DECLARE_OR_RETURN(token, java::AcquireOpaquePtr<CancellationState>(cancelled));
    YSM_DECLARE_OR_RETURN(scope_text, TextInput(env, scope));
    YSM_DECLARE_OR_RETURN(batch, Decode<proto::storage::CatalogSources>(*owner.db, size));
    std::vector<storage::CacheSource> sources;
    sources.reserve(batch.rows.size());
    for (auto& row : batch.rows) sources.push_back(ReadSource(std::move(row)));
    return Complete(env, *owner.db, [&] { return owner->PublishSources(scope_text, sources, *token); });
}

YSM_JNI_ENTRY("Lcom/elfmcys/ysm/natives/storage/NativeCacheCatalog;nPublishSourceReferences(JLjava/lang/String;IJ)Ljava/nio/ByteBuffer;",
    (handle, scope, size, cancelled)) {
    YSM_DECLARE_OR_RETURN(owner, AcquireDatabase<storage::CacheCatalog>(handle));
    YSM_DECLARE_OR_RETURN(token, java::AcquireOpaquePtr<CancellationState>(cancelled));
    YSM_DECLARE_OR_RETURN(scope_text, TextInput(env, scope));
    YSM_DECLARE_OR_RETURN(batch, Decode<proto::storage::CatalogSourceReferences>(*owner.db, size));
    std::vector<storage::SourceReference> sources;
    sources.reserve(batch.rows.size());
    for (const auto& row : batch.rows) sources.push_back({row.source, row.model, row.container});
    return Complete(env, *owner.db, [&] { return owner->PublishSourceReferences(scope_text, sources, *token); });
}

YSM_JNI_ENTRY("Lcom/elfmcys/ysm/natives/storage/NativeCacheCatalog;nSetScopesComplete(JIZJ)Ljava/nio/ByteBuffer;", (handle, size, complete, cancelled)) {
    YSM_DECLARE_OR_RETURN(owner, AcquireDatabase<storage::CacheCatalog>(handle));
    YSM_DECLARE_OR_RETURN(token, java::AcquireOpaquePtr<CancellationState>(cancelled));
    YSM_DECLARE_OR_RETURN(batch, Decode<proto::storage::StorageKeys>(*owner.db, size));
    return Complete(env, *owner.db, [&] { return owner->SetScopesComplete(batch.keys, complete, *token); });
}

YSM_JNI_ENTRY("Lcom/elfmcys/ysm/natives/storage/NativeCacheCatalog;nFinishScan(JLjava/lang/String;IJ)Ljava/nio/ByteBuffer;", (handle, scope, size, cancelled)) {
    YSM_DECLARE_OR_RETURN(owner, AcquireDatabase<storage::CacheCatalog>(handle));
    YSM_DECLARE_OR_RETURN(token, java::AcquireOpaquePtr<CancellationState>(cancelled));
    YSM_DECLARE_OR_RETURN(text, TextInput(env, scope));
    YSM_DECLARE_OR_RETURN(batch, Decode<proto::storage::StorageKeys>(*owner.db, size));
    return Complete(env, *owner.db, [&] { return owner->FinishScan(text, batch.keys, *token); });
}

YSM_JNI_ENTRY("Lcom/elfmcys/ysm/natives/storage/NativeCacheCatalog;nReferencesMany(JIJ)Ljava/nio/ByteBuffer;", (handle, size, cancelled)) {
    YSM_DECLARE_OR_RETURN(owner, AcquireDatabase<storage::CacheCatalog>(handle));
    YSM_DECLARE_OR_RETURN(token, java::AcquireOpaquePtr<CancellationState>(cancelled));
    YSM_DECLARE_OR_RETURN(keys, ReferenceKeys(*owner.db, size));
    return Complete(env, *owner.db, [&] { return owner->ReferencesMany(keys, *token); });
}

YSM_JNI_ENTRY("Lcom/elfmcys/ysm/natives/storage/NativeCacheCatalog;nPageConverted(JZJJ)Ljava/nio/ByteBuffer;", (handle, has_after, after, cancelled)) {
    YSM_DECLARE_OR_RETURN(owner, AcquireDatabase<storage::CacheCatalog>(handle));
    YSM_DECLARE_OR_RETURN(token, java::AcquireOpaquePtr<CancellationState>(cancelled));
    return Complete(env, *owner.db, [&] { return owner->PageConverted(After(has_after, after), *token); });
}

YSM_JNI_ENTRY("Lcom/elfmcys/ysm/natives/storage/NativeCacheCatalog;nRevokeConverted(JIJ)Ljava/nio/ByteBuffer;", (handle, size, cancelled)) {
    YSM_DECLARE_OR_RETURN(owner, AcquireDatabase<storage::CacheCatalog>(handle));
    YSM_DECLARE_OR_RETURN(token, java::AcquireOpaquePtr<CancellationState>(cancelled));
    YSM_DECLARE_OR_RETURN(locations, Locations(*owner.db, size));
    return Complete(env, *owner.db, [&] { return owner->RevokeConverted(locations, *token); });
}

YSM_JNI_ENTRY("Lcom/elfmcys/ysm/natives/storage/NativeCacheCatalog;nForgetConverted(JIJ)Ljava/nio/ByteBuffer;", (handle, size, cancelled)) {
    YSM_DECLARE_OR_RETURN(owner, AcquireDatabase<storage::CacheCatalog>(handle));
    YSM_DECLARE_OR_RETURN(token, java::AcquireOpaquePtr<CancellationState>(cancelled));
    YSM_DECLARE_OR_RETURN(locations, Locations(*owner.db, size));
    return Complete(env, *owner.db, [&] { return owner->ForgetConverted(locations, *token); });
}

YSM_JNI_ENTRY("Lcom/elfmcys/ysm/natives/storage/NativeCacheCatalog;nReadMaintenance(JJ)Ljava/nio/ByteBuffer;", (handle, cancelled)) {
    YSM_DECLARE_OR_RETURN(owner, AcquireDatabase<storage::CacheCatalog>(handle));
    YSM_DECLARE_OR_RETURN(token, java::AcquireOpaquePtr<CancellationState>(cancelled));
    return Complete(env, *owner.db, [&] { return owner->ReadMaintenance(*token); });
}

YSM_JNI_ENTRY("Lcom/elfmcys/ysm/natives/storage/NativeCacheCatalog;nResetMaintenance(JZJ)Ljava/nio/ByteBuffer;", (handle, all, cancelled)) {
    YSM_DECLARE_OR_RETURN(owner, AcquireDatabase<storage::CacheCatalog>(handle));
    YSM_DECLARE_OR_RETURN(token, java::AcquireOpaquePtr<CancellationState>(cancelled));
    return Complete(env, *owner.db, [&] { return owner->ResetMaintenance(all, *token); });
}

YSM_JNI_ENTRY("Lcom/elfmcys/ysm/natives/storage/NativeCacheCatalog;nCompleteMaintenance(JJJJ)Ljava/nio/ByteBuffer;", (handle, revision, utc, cancelled)) {
    YSM_DECLARE_OR_RETURN(owner, AcquireDatabase<storage::CacheCatalog>(handle));
    YSM_DECLARE_OR_RETURN(token, java::AcquireOpaquePtr<CancellationState>(cancelled));
    return Complete(env, *owner.db, [&] { return owner->CompleteMaintenance(Id(revision), utc, *token); });
}

YSM_JNI_ENTRY("Lcom/elfmcys/ysm/natives/storage/NativeCacheCatalog;nOwnsFile(JJJ)Ljava/nio/ByteBuffer;", (handle, id, cancelled)) {
    YSM_DECLARE_OR_RETURN(owner, AcquireDatabase<storage::CacheCatalog>(handle));
    YSM_DECLARE_OR_RETURN(token, java::AcquireOpaquePtr<CancellationState>(cancelled));
    return Complete(env, *owner.db, [&] {
        auto result = owner->OwnsFile(Id(id), *token);
        storage::Values<std::uint64_t> output{.result = result.result};
        for (const auto value : result.values) output.values.push_back(value);
        return output;
    });
}

YSM_JNI_ENTRY("Lcom/elfmcys/ysm/natives/storage/NativeCacheCatalog;nPageScopes(JLjava/lang/String;J)Ljava/nio/ByteBuffer;", (handle, after, cancelled)) {
    YSM_DECLARE_OR_RETURN(owner, AcquireDatabase<storage::CacheCatalog>(handle));
    YSM_DECLARE_OR_RETURN(token, java::AcquireOpaquePtr<CancellationState>(cancelled));
    YSM_DECLARE_OR_RETURN(text, TextInput(env, after));
    return Complete(env, *owner.db, [&] { return owner->PageScopes(text, *token); });
}

YSM_JNI_ENTRY("Lcom/elfmcys/ysm/natives/storage/NativeCacheCatalog;nPageConvertedScope(JLjava/lang/String;ZJJ)Ljava/nio/ByteBuffer;", (handle, scope, has_after, after, cancelled)) {
    YSM_DECLARE_OR_RETURN(owner, AcquireDatabase<storage::CacheCatalog>(handle));
    YSM_DECLARE_OR_RETURN(token, java::AcquireOpaquePtr<CancellationState>(cancelled));
    YSM_DECLARE_OR_RETURN(text, TextInput(env, scope));
    return Complete(env, *owner.db, [&] { return owner->PageConvertedScope(text, After(has_after, after), *token); });
}

YSM_JNI_ENTRY("Lcom/elfmcys/ysm/natives/storage/NativeCacheCatalog;nSetReferencesComplete(JZJ)Ljava/nio/ByteBuffer;", (handle, complete, cancelled)) {
    YSM_DECLARE_OR_RETURN(owner, AcquireDatabase<storage::CacheCatalog>(handle));
    YSM_DECLARE_OR_RETURN(token, java::AcquireOpaquePtr<CancellationState>(cancelled));
    return Complete(env, *owner.db, [&] { return owner->SetReferencesComplete(complete, *token); });
}

}  // namespace ysm::lib::storage_bridge
