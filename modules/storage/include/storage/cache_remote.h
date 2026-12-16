#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <string_view>
#include <utility>

#include <cancellation.h>
#include <pimpl.h>
#include <storage/cache_types.h>
#include <storage/result.h>

namespace ysm::storage {

struct RemoteUsage {
    std::string_view container;
    std::int64_t seconds;
};

struct RemoteMetadata {
    SourceReference reference;
    CacheLocation location;
};

// Roots below are the new CACHE/f directory, already created and guarded by
// the caller. The Java owner serializes complete operations and close.
class CacheRemote final {
public:
    // Maintenance requires existing source authority; absence must not initialize an empty replacement.
    static std::pair<std::unique_ptr<CacheRemote>, Result> Open(
        const std::filesystem::path& root, const CancellationState& cancelled, bool existing_only = false,
        SchemaCommitted schema_committed = kIgnoreSchemaCommit);
    ~CacheRemote();
    Values<std::uint64_t> Allocate(const CancellationState& cancelled, std::size_t count = 1);
    Values<CacheMatch> LookupExactMany(ArtifactKind kind, std::span<const std::string> keys,
        const CancellationState& cancelled);
    Result PublishExactMany(ArtifactKind kind, std::span<const ExactPublication> files,
        const CancellationState& cancelled);
    Values<ExactFile> LookupExact(ArtifactKind kind, std::string_view key, const CancellationState& cancelled);
    Result PublishExact(ArtifactKind kind, std::string_view key, const CacheLocation& location, std::string_view content_hash,
        const CancellationState& cancelled);
    Result PublishMetadataMany(std::span<const RemoteMetadata> rows, const CancellationState& cancelled);
    Result SetReferences(std::span<const SourceReference> rows, bool present, const CancellationState& cancelled);
    Result MaxUsageMany(std::span<const RemoteUsage> rows, const CancellationState& cancelled);
    Result PublishMetadata(std::string_view source, const CacheLocation& location, std::string_view model,
        std::string_view container, const CancellationState& cancelled);
    Result SetReference(std::string_view source, std::string_view model, std::string_view container,
        bool present, const CancellationState& cancelled);
    Result SetReferencesComplete(bool complete, const CancellationState& cancelled);
    Values<ContentReferences> References(std::string_view container,
        const CancellationState& cancelled);
    // One snapshot, in input order. A failed batch has no reference rows.
    Values<ContentReferences> ReferencesMany(std::span<const std::string> containers,
        const CancellationState& cancelled);
    Result MaxUsage(std::string_view container, std::int64_t utc_seconds, const CancellationState& cancelled);
    Values<std::int64_t> ReadUsage(std::string_view container, const CancellationState& cancelled);
    CacheRemote(const CacheRemote&) = delete;
    CacheRemote& operator=(const CacheRemote&) = delete;
private:
    CacheRemote();
    YSM_PIMPL_DECLARE(Impl, sizeof(void*))
};

}  // namespace ysm::storage
