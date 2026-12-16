// Generated from storage/storage.proto.
#pragma once
#include <cstdint>

namespace ysm::proto::storage {

enum class StorageOutcome : std::int32_t {
    kFound = 0,
    kMissing = 1,
    kCommitted = 2,
    kRejected = 3,
    kFailed = 4,
    kCancelled = 5,
};

enum class StorageFailure : std::int32_t {
    kNone = 0,
    kResourceBusy = 1,
    kCapacity = 2,
    kAccessIo = 3,
    kIncompatible = 4,
    kContent = 5,
    kClosed = 6,
    kCancelled = 7,
    kInternal = 8,
};

enum class TransactionPhase : std::int32_t {
    kNotCommitted = 0,
    kCommitted = 1,
    kRolledBack = 2,
    kUnknown = 3,
};

enum class StorageReferenceState : std::int32_t {
    kReferenced = 0,
    kUnreferenced = 1,
    kUnknown = 2,
};

enum class StorageBakeKind : std::int32_t {
    kGeometry = 0,
    kAnimation = 1,
};

enum class StorageRoamingWrite : std::int32_t {
    kPatch = 0,
    kReplace = 1,
    kClear = 2,
    kFill = 3,
};

enum class StorageArtifactKind : std::int32_t {
    kUnspecified = 0,
    kMetadata = 2,
    kChunk = 3,
    kPreview = 4,
};

enum class DatabaseRole : std::int32_t {
    kUnspecified = 0,
    kPlayerData = 1,
    kAdmission = 6,
    kConsumers = 7,
    kCatalog = 9,
    kRemote = 10,
    kBake = 11,
};

enum class DiagnosticKind : std::int32_t {
    kUnspecified = 0,
    kUnknownAudio = 1,
    kInvalidAudio = 2,
    kMolangSyntaxDegraded = 3,
    kPhysicsMode2Unanchored = 4,
    kImageRecompressionFailed = 5,
};

}
