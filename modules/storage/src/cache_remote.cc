#include <storage/cache_remote.h>

#include "cache_queries.h"

#include <array>
#include <stdexcept>

namespace ysm::storage {

using detail::BindText;
using detail::CheckCacheTables;
using detail::CheckKey;
using detail::CheckTable;
using detail::Connection;
using detail::EventTime;
using detail::Layout;
using detail::OpenState;
using detail::ReadReferences;
using detail::Success;

namespace {

void CheckRemoteTables(SQLite::Database& db) {
    CheckCacheTables(db);
    CheckTable(db, "content_refs"_sv, {{"source"_sv, "TEXT"_sv, 1, 1}, {"model"_sv, "TEXT"_sv, 1, 0}, {"container"_sv, "TEXT"_sv, 1, 0}});
    CheckTable(db, "usage"_sv, {{"container"_sv, "TEXT"_sv, 1, 1}, {"seconds"_sv, "INTEGER"_sv, 1, 0}});
}

constexpr Layout kLayout{
    .file = kRemoteFile,
    .revision = 1,
    .journal_mode = "wal"_sv,
    .schema = "CREATE TABLE exact(kind INTEGER NOT NULL,key TEXT NOT NULL,file_id INTEGER NOT NULL,"
            "instance TEXT NOT NULL,content_hash TEXT,PRIMARY KEY(kind,key)) STRICT;"
            "CREATE TABLE content_refs(source TEXT PRIMARY KEY,model TEXT NOT NULL,container TEXT NOT NULL) STRICT;"
            "CREATE INDEX content_sources ON content_refs(container);"
            "CREATE TABLE coverage(id INTEGER PRIMARY KEY CHECK(id=1),complete INTEGER NOT NULL CHECK(complete IN(0,1))) STRICT;"
            "INSERT INTO coverage VALUES(1,0);"
            "CREATE TABLE usage(container TEXT PRIMARY KEY,seconds INTEGER NOT NULL) STRICT;"_sv,
    .validate_tables = CheckRemoteTables,
};

void CheckRemoteKind(ArtifactKind kind) {
    if (kind != ArtifactKind::kMetadata && kind != ArtifactKind::kChunk && kind != ArtifactKind::kPreview)
        throw std::invalid_argument("Artifact does not belong to remote cache storage");
}
void ChangeReferences(Connection& db, std::span<const SourceReference> rows, bool present,
    const CancellationState& cancelled) {
    detail::CheckBatchSize(rows.size());
    const auto bind = [&](SQLite::Statement& query, std::size_t offset, std::size_t count) {
        int parameter = 1;
        for (const auto& row : rows.subspan(offset, count)) {
            CheckKey(row.source); CheckKey(row.model); CheckKey(row.container);
            BindText(query, parameter++, row.source);
            BindText(query, parameter++, row.model);
            BindText(query, parameter++, row.container);
        }
    };
    if (!present) {
        detail::DeleteKeys(db, rows.size(), "content_refs WHERE (source,model,container) IN (VALUES "_sv,
            "(?,?,?)"_sv, cancelled, bind);
        return;
    }
    db.Batches(rows.size(), "INSERT INTO content_refs(source,model,container) VALUES "_sv, "(?,?,?)"_sv,
        " ON CONFLICT(source) DO UPDATE SET model=excluded.model,container=excluded.container"_sv, cancelled,
        [&](SQLite::Statement& query, std::size_t offset, std::size_t count) {
            bind(query, offset, count);
            detail::RequireWrites(query, count);
        });
}

Values<std::int64_t> ReadCacheUsage(Connection& connection, std::string_view container) {
    CheckKey(container);
    auto& query = connection.Query("SELECT seconds FROM usage WHERE container=?"_sv); BindText(query, 1, container);
    if (!query.executeStep()) return {.result = Success(Outcome::kMissing)};
    return {.result = Success(Outcome::kFound), .values = {EventTime(query, 0)}};
}

}  // namespace

class CacheRemote::Impl { public: std::unique_ptr<Connection> connection; };
YSM_PIMPL_DEFINITION(CacheRemote)
CacheRemote::CacheRemote() = default;
CacheRemote::~CacheRemote() = default;
std::pair<std::unique_ptr<CacheRemote>, Result> CacheRemote::Open(
    const std::filesystem::path& root, const CancellationState& cancelled, bool existing_only, SchemaCommitted schema_committed) {
    auto owner = std::unique_ptr<CacheRemote>(new CacheRemote());
    auto [connection, result] = OpenState(root, kLayout, cancelled, schema_committed, false, existing_only);
    if (!connection) return {nullptr, result};
    owner->Pimpl().connection = std::move(connection);

    return {std::move(owner), result};
}

Values<std::uint64_t> CacheRemote::Allocate(const CancellationState& cancelled, std::size_t count) {
    return detail::AllocateFileIds(*Pimpl().connection, count, false, cancelled);
}

Values<CacheMatch> CacheRemote::LookupExactMany(ArtifactKind kind, std::span<const std::string> keys,
    const CancellationState& cancelled) {
    return Pimpl().connection->Run(cancelled, [&](Connection& connection) {
        CheckRemoteKind(kind);
        return detail::LookupCacheFiles(connection, kind, keys, cancelled);
    });
}
Values<ExactFile> CacheRemote::LookupExact(ArtifactKind kind, std::string_view key, const CancellationState& cancelled) {
    auto result = LookupExactMany(kind, std::array{std::string(key)}, cancelled);
    if (result.values.empty()) return {.result = result.result};
    if (!result.values.front()) return {.result = Success(Outcome::kMissing)};
    return {.result = result.result, .values = {std::move(*result.values.front())}};
}
Result CacheRemote::PublishExactMany(ArtifactKind kind, std::span<const ExactPublication> files,
    const CancellationState& cancelled) {
    return Pimpl().connection->Run(cancelled, [&](Connection& connection) {
        CheckRemoteKind(kind);
        connection.BeginWrite();
        detail::PublishCacheFiles(connection, kind, files, cancelled);
        connection.CommitWrite();
        return Success();
    });
}
Result CacheRemote::PublishExact(ArtifactKind kind, std::string_view key, const CacheLocation& location,
    std::string_view content_hash, const CancellationState& cancelled) {
    return PublishExactMany(kind, std::array{ExactPublication{key, location, content_hash}}, cancelled);
}

Result CacheRemote::PublishMetadata(std::string_view source, const CacheLocation& location, std::string_view model,
    std::string_view container, const CancellationState& cancelled) {
    return PublishMetadataMany(std::array{RemoteMetadata{{source, model, container}, location}}, cancelled);
}
Result CacheRemote::PublishMetadataMany(std::span<const RemoteMetadata> rows, const CancellationState& cancelled) {
    return Pimpl().connection->Run(cancelled, [&](Connection& connection) {
        detail::CheckBatchSize(rows.size());
        std::vector<ExactPublication> files;
        std::vector<SourceReference> references;
        files.reserve(rows.size());
        references.reserve(rows.size());
        for (const auto& row : rows) {
            files.push_back({row.reference.source, row.location, {}});
            references.push_back(row.reference);
        }
        connection.BeginWrite();
        detail::PublishCacheFiles(connection, ArtifactKind::kMetadata, files, cancelled);
        ChangeReferences(connection, references, true, cancelled);
        connection.CommitWrite();
        return Success();
    });
}
Result CacheRemote::SetReference(std::string_view source, std::string_view model, std::string_view container,
    bool present, const CancellationState& cancelled) {
    return SetReferences(std::array{SourceReference{source, model, container}}, present, cancelled);
}
Result CacheRemote::SetReferences(std::span<const SourceReference> rows, bool present,
    const CancellationState& cancelled) {
    return Pimpl().connection->Run(cancelled, [&](Connection& connection) {
        connection.BeginWrite();
        ChangeReferences(connection, rows, present, cancelled);
        connection.CommitWrite();
        return Success();
    });
}
Result CacheRemote::SetReferencesComplete(bool complete, const CancellationState& cancelled) {
    return Pimpl().connection->Run(cancelled, [&](Connection& connection) {
        auto& query = connection.Query("UPDATE coverage SET complete=? WHERE id=1"_sv);
        query.bind(1, static_cast<int>(complete)); connection.Write(query); return Success();
    });
}
Values<ContentReferences> CacheRemote::References(std::string_view container,
    const CancellationState& cancelled) {
    return ReferencesMany(std::array{std::string(container)}, cancelled);
}
Values<ContentReferences> CacheRemote::ReferencesMany(std::span<const std::string> containers,
    const CancellationState& cancelled) {
    return Pimpl().connection->Run(cancelled, [&](Connection& connection) {
        return ReadReferences(connection, containers, cancelled, "SELECT complete,1,0 FROM coverage WHERE id=1"_sv,
            ") SELECT idx,EXISTS(SELECT 1 FROM content_refs WHERE container=keys.key) FROM keys ORDER BY idx"_sv);
    });
}
Result CacheRemote::MaxUsage(std::string_view container, std::int64_t utc_seconds, const CancellationState& cancelled) {
    return MaxUsageMany(std::array{RemoteUsage{container, utc_seconds}}, cancelled);
}
Result CacheRemote::MaxUsageMany(std::span<const RemoteUsage> rows, const CancellationState& cancelled) {
    return Pimpl().connection->Run(cancelled, [&](Connection& connection) {
        detail::CheckBatchSize(rows.size());
        connection.BeginWrite();
        connection.Batches(rows.size(), "INSERT INTO usage(container,seconds) VALUES "_sv, "(?,?)"_sv,
            " ON CONFLICT(container) DO UPDATE SET seconds=max(seconds,excluded.seconds)"_sv,
            cancelled, [&](SQLite::Statement& query, std::size_t offset, std::size_t count) {
                int parameter = 1;
                for (const auto& row : rows.subspan(offset, count)) {
                    CheckKey(row.container);
                    if (row.seconds < 0) throw std::invalid_argument("Negative usage event time");
                    BindText(query, parameter++, row.container);
                    query.bind(parameter++, row.seconds);
                }
                detail::RequireWrites(query, count);
            });
        connection.CommitWrite();
        return Success();
    });
}
Values<std::int64_t> CacheRemote::ReadUsage(std::string_view container, const CancellationState& cancelled) {
    return Pimpl().connection->Run(cancelled, [&](Connection& connection) { return ReadCacheUsage(connection, container); });
}

}  // namespace ysm::storage
