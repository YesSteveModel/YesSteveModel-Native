#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <optional>

#include <proto/storage/storage.proto.enums.h>

namespace ysm::storage {

// IDs carry uint64 bit patterns through SQLite INTEGER and JNI long. They are
// addresses only; the independent instance token qualifies a production.
struct CacheLocation {
    std::uint64_t file_id = 0;
    std::string instance;
    bool operator==(const CacheLocation&) const = default;
};

struct ExactFile {
    CacheLocation location;
    std::string content_hash;
};

using CacheMatch = std::optional<ExactFile>;

struct ExactPublication {
    std::string_view key;
    CacheLocation location;
    std::string_view content_hash;
};

using ArtifactKind = proto::storage::StorageArtifactKind;

struct SourceReference {
    std::string_view source;
    std::string_view model;
    std::string_view container;
};

using ReferenceState = proto::storage::StorageReferenceState;
struct ContentReferences {
    ReferenceState state;
    std::int64_t domains = 0;
    std::int64_t incomplete_domains = 0;
};

}  // namespace ysm::storage
