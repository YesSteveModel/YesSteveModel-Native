// Generated from storage/storage.proto.
#pragma once
#include <proto/storage/storage.proto.enums.h>
#include <optional>
#include <ylt/struct_pb.hpp>

namespace ysm::proto::storage {

struct PreferenceRow {
    std::string model_id;
    std::string texture;
    std::optional<std::string> location;
    bool selected{};
};
YLT_REFL(PreferenceRow, model_id, texture, location, selected);

struct RoamingFields {
    std::vector<std::string> names;
    std::vector<iguana::fixed32_t> value_bits;
};
YLT_REFL(RoamingFields, names, value_bits);

struct PlayerPreference {
    uint64_t high{};
    uint64_t low{};
    PreferenceRow value;
};
YLT_REFL(PlayerPreference, high, low, value);

struct PlayerRoaming {
    uint64_t high{};
    uint64_t low{};
    std::string model_id;
    StorageRoamingWrite mode{};
    RoamingFields fields;
};
YLT_REFL(PlayerRoaming, high, low, model_id, mode, fields);

struct PreferenceBatch {
    std::vector<PlayerPreference> selections;
    std::vector<PlayerPreference> textures;
    std::vector<PlayerPreference> favourites;
    std::vector<PlayerRoaming> roaming;
};
YLT_REFL(PreferenceBatch, selections, textures, favourites, roaming);

struct CacheLocation {
    uint64_t file_id{};
    std::string instance;
    std::string content_hash;
};
YLT_REFL(CacheLocation, file_id, instance, content_hash);

struct CacheLocations {
    std::vector<CacheLocation> rows;
};
YLT_REFL(CacheLocations, rows);

struct CacheMatch {
    std::optional<CacheLocation> file;
};
YLT_REFL(CacheMatch, file);

struct ExactPublication {
    std::string key;
    CacheLocation file;
};
YLT_REFL(ExactPublication, key, file);

struct ExactPublications {
    std::vector<ExactPublication> rows;
};
YLT_REFL(ExactPublications, rows);

struct RemoteMetadata {
    std::string source;
    CacheLocation file;
    std::string model;
    std::string container;
};
YLT_REFL(RemoteMetadata, source, file, model, container);

struct RemoteMetadataBatch {
    std::vector<RemoteMetadata> rows;
};
YLT_REFL(RemoteMetadataBatch, rows);

struct RemoteUsage {
    std::string container;
    int64_t seconds{};
};
YLT_REFL(RemoteUsage, container, seconds);

struct RemoteUsageBatch {
    std::vector<RemoteUsage> rows;
};
YLT_REFL(RemoteUsageBatch, rows);

struct BakePartition {
    StorageBakeKind kind{};
    std::string cache_version;
    std::string container;
    std::string binding;
    std::string purpose;
};
YLT_REFL(BakePartition, kind, cache_version, container, binding, purpose);

struct BakeKey {
    BakePartition partition;
    std::string exact;
    std::string abi;
    std::string capability;
    std::string engine_package;
    std::string compilation;
    std::string frozen;
};
YLT_REFL(BakeKey, partition, exact, abi, capability, engine_package, compilation, frozen);

struct BakeObject {
    CacheLocation location;
    BakeKey key;
};
YLT_REFL(BakeObject, location, key);

struct BakeKeys {
    std::vector<BakeKey> keys;
};
YLT_REFL(BakeKeys, keys);

struct BakeObjects {
    std::vector<BakeObject> rows;
};
YLT_REFL(BakeObjects, rows);

struct CatalogDiagnostic {
    DiagnosticKind kind{};
    std::string location;
    std::string detail;
    int32_t segment_index{};
    int32_t source_offset{};
};
YLT_REFL(CatalogDiagnostic, kind, location, detail, segment_index, source_offset);

struct CatalogConverted {
    uint64_t file_id{};
    std::string instance;
    std::string scope;
    std::string cache_version;
    std::string model;
    std::string container;
    bool reusable{};
};
YLT_REFL(CatalogConverted, file_id, instance, scope, cache_version, model, container, reusable);

struct CatalogSource {
    std::string source;
    std::string model;
    std::string container;
    std::optional<CatalogConverted> converted;
    std::string observation;
    std::string metadata_digest;
    std::vector<CatalogDiagnostic> diagnostics;
};
YLT_REFL(CatalogSource, source, model, container, converted, observation, metadata_digest, diagnostics);

struct CatalogSourceReference {
    std::string source;
    std::string model;
    std::string container;
};
YLT_REFL(CatalogSourceReference, source, model, container);

struct CatalogSources {
    std::vector<CatalogSource> rows;
};
YLT_REFL(CatalogSources, rows);

struct CatalogSourceReferences {
    std::vector<CatalogSourceReference> rows;
};
YLT_REFL(CatalogSourceReferences, rows);

struct CatalogScope {
    std::string scope;
    bool complete{};
};
YLT_REFL(CatalogScope, scope, complete);

struct CatalogMaintenance {
    std::optional<int64_t> last_success_utc;
    uint64_t reset_revision{};
    bool pending_all{};
};
YLT_REFL(CatalogMaintenance, last_success_utc, reset_revision, pending_all);

struct StorageKeys {
    std::vector<std::string> keys;
};
YLT_REFL(StorageKeys, keys);

struct ReferenceBatch {
    std::vector<std::string> containers;
};
YLT_REFL(ReferenceBatch, containers);

struct ReferenceRow {
    StorageReferenceState state{};
    int64_t domains{};
    int64_t incomplete_domains{};
};
YLT_REFL(ReferenceRow, state, domains, incomplete_domains);

struct StorageReply {
    std::optional<StorageOutcome> outcome;
    std::optional<StorageFailure> failure;
    std::optional<TransactionPhase> phase;
    std::optional<uint32_t> count;
    std::optional<uint64_t> number;
    std::vector<ReferenceRow> references;
    std::vector<PreferenceRow> preferences;
    std::vector<RoamingFields> roaming;
    std::vector<std::string> model_ids;
    std::vector<CacheLocation> locations;
    std::vector<BakeObject> bake_objects;
    std::vector<CatalogSource> sources;
    std::vector<CatalogConverted> converted;
    std::vector<CatalogScope> scopes;
    std::vector<CatalogMaintenance> maintenance;
    std::vector<CacheMatch> matches;
    std::vector<uint64_t> file_ids;
};
YLT_REFL(StorageReply, outcome, failure, phase, count, number, references, preferences, roaming, model_ids, locations, bake_objects, sources, converted, scopes, maintenance, matches, file_ids);

}
