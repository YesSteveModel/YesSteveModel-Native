#include <storage/cache_catalog.h>

#include "cache_queries.h"

#include <absl/container/flat_hash_set.h>
#include <algorithm>
#include <array>
#include <limits>
#include <stdexcept>
#include <sqlite3.h>

namespace ysm::storage {

using detail::BindLocation;
using detail::BindText;
using detail::CheckCacheTables;
using detail::CheckInstance;
using detail::CheckKey;
using detail::CheckTable;
using detail::Connection;
using detail::Error;
using detail::EventTime;
using detail::Layout;
using detail::OpenState;
using detail::ReadLocation;
using detail::ReadObjectPage;
using detail::ReadReferences;
using detail::RequireLayout;
using detail::Scalar;
using detail::SignedId;
using detail::StoredBool;
using detail::Success;
using detail::Text;
using detail::UnsignedId;

namespace {

void CheckCatalogTables(SQLite::Database& db) {
    CheckCacheTables(db);
    CheckTable(db, "scopes"_sv, {{"scope"_sv, "TEXT"_sv, 1, 1}, {"complete"_sv, "INTEGER"_sv, 1, 0}});
    CheckTable(db, "objects"_sv, {{"file_id"_sv, "INTEGER"_sv, 0, 1}, {"instance"_sv, "TEXT"_sv, 1, 0}, {"scope"_sv, "TEXT"_sv, 1, 0},
        {"cache_version"_sv, "TEXT"_sv, 1, 0}, {"model"_sv, "TEXT"_sv, 1, 0}, {"container"_sv, "TEXT"_sv, 1, 0}, {"reusable"_sv, "INTEGER"_sv, 1, 0}});
    CheckTable(db, "sources"_sv, {{"scope"_sv, "TEXT"_sv, 1, 1}, {"source"_sv, "TEXT"_sv, 1, 2}, {"model"_sv, "TEXT"_sv, 1, 0},
        {"container"_sv, "TEXT"_sv, 1, 0}, {"file_id"_sv, "INTEGER"_sv, 0, 0}, {"instance"_sv, "TEXT"_sv, 0, 0},
        {"observation"_sv, "TEXT"_sv, 0, 0}, {"metadata_digest"_sv, "TEXT"_sv, 0, 0},
        {"diagnostic_count"_sv, "INTEGER"_sv, 1, 0}});
    CheckTable(db, "source_diagnostics"_sv, {{"scope"_sv, "TEXT"_sv, 1, 1}, {"source"_sv, "TEXT"_sv, 1, 2},
        {"ordinal"_sv, "INTEGER"_sv, 1, 3}, {"kind"_sv, "TEXT"_sv, 1, 0}, {"location"_sv, "TEXT"_sv, 1, 0},
        {"detail"_sv, "TEXT"_sv, 1, 0}, {"segment_index"_sv, "INTEGER"_sv, 1, 0},
        {"source_offset"_sv, "INTEGER"_sv, 1, 0}}, false, true);
    RequireLayout(Scalar(db, "SELECT count(*) FROM sqlite_schema WHERE type='trigger' AND tbl_name='sources' "
        "AND name='discard_diagnostics'"_sv) == 1, "Missing source diagnostic invalidation"_sv);
    RequireLayout(Scalar(db, "SELECT count(*) FROM pragma_foreign_key_list('source_diagnostics') "
        "WHERE \"table\"='sources' AND on_delete='CASCADE'"_sv) == 2,
        "Missing source diagnostic relationship"_sv);
    RequireLayout(Scalar(db, "SELECT count(*) FROM pragma_foreign_key_list('sources') WHERE \"table\"='objects'"_sv) == 2,
        "Missing converted object relationship"_sv);
    CheckTable(db, "maintenance"_sv, {{"id"_sv, "INTEGER"_sv, 0, 1}, {"last_success"_sv, "INTEGER"_sv, 0, 0},
        {"reset_revision"_sv, "INTEGER"_sv, 1, 0}, {"pending_all"_sv, "INTEGER"_sv, 1, 0}});
    RequireLayout(Scalar(db, "SELECT count(*) FROM maintenance WHERE id=1 AND pending_all IN(0,1)"_sv) == 1,
        "Missing maintenance state"_sv);
}

constexpr Layout kLayout{
    .file = kCatalogFile,
    .revision = 1,
    .journal_mode = "wal"_sv,
    .schema = "CREATE TABLE exact(kind INTEGER NOT NULL,key TEXT NOT NULL,file_id INTEGER NOT NULL,"
            "instance TEXT NOT NULL,content_hash TEXT,PRIMARY KEY(kind,key)) STRICT;"
            "CREATE TABLE scopes(scope TEXT PRIMARY KEY,complete INTEGER NOT NULL CHECK(complete IN(0,1))) STRICT;"
            "CREATE TABLE objects(file_id INTEGER PRIMARY KEY,instance TEXT NOT NULL,scope TEXT NOT NULL,"
            "cache_version TEXT NOT NULL,model TEXT NOT NULL,container TEXT NOT NULL,"
            "reusable INTEGER NOT NULL CHECK(reusable IN(0,1)),UNIQUE(file_id,instance)) STRICT;"
            "CREATE TABLE sources(scope TEXT NOT NULL REFERENCES scopes(scope),source TEXT NOT NULL,"
            "model TEXT NOT NULL,container TEXT NOT NULL,file_id INTEGER,instance TEXT,"
            "observation TEXT CHECK(length(observation)=64),metadata_digest TEXT CHECK(length(metadata_digest)=64),"
            "diagnostic_count INTEGER NOT NULL DEFAULT 0 CHECK(diagnostic_count>=0),"
            "PRIMARY KEY(scope,source),FOREIGN KEY(file_id,instance) REFERENCES objects(file_id,instance),"
            "CHECK((file_id IS NULL)=(instance IS NULL) AND (file_id IS NULL)=(metadata_digest IS NULL)),"
            "CHECK(file_id IS NOT NULL OR (observation IS NULL AND diagnostic_count=0))) STRICT;"
            "CREATE TABLE source_diagnostics(scope TEXT NOT NULL,source TEXT NOT NULL,ordinal INTEGER NOT NULL,"
            "kind TEXT NOT NULL,location TEXT NOT NULL,detail TEXT NOT NULL,segment_index INTEGER NOT NULL,"
            "source_offset INTEGER NOT NULL,PRIMARY KEY(scope,source,ordinal),"
            "FOREIGN KEY(scope,source) REFERENCES sources(scope,source) ON DELETE CASCADE) STRICT, WITHOUT ROWID;"
            "CREATE TRIGGER discard_diagnostics AFTER UPDATE OF diagnostic_count ON sources WHEN OLD.diagnostic_count>0 "
            "BEGIN DELETE FROM source_diagnostics WHERE scope=OLD.scope AND source=OLD.source; END;"
            "CREATE INDEX content_sources ON sources(container);"
            "CREATE INDEX source_location ON sources(file_id,instance) WHERE file_id IS NOT NULL;"
            "CREATE TABLE coverage(id INTEGER PRIMARY KEY CHECK(id=1),complete INTEGER NOT NULL CHECK(complete IN(0,1))) STRICT;"
            "INSERT INTO coverage VALUES(1,0);"
            "CREATE TABLE maintenance(id INTEGER PRIMARY KEY CHECK(id=1),last_success INTEGER,"
            "reset_revision INTEGER NOT NULL,pending_all INTEGER NOT NULL CHECK(pending_all IN(0,1))) STRICT;"
            "INSERT INTO maintenance VALUES(1,NULL,0,0);"_sv,
    .validate_tables = CheckCatalogTables,
};

void CheckCatalogKind(ArtifactKind kind) {
    if (kind != ArtifactKind::kPreview)
        throw std::invalid_argument("Derived or remote artifact does not belong to the cache catalog");
}
ConvertedObject ReadConverted(SQLite::Statement& query, int column = 0) {
    return {ReadLocation(query, column), Text(query, column + 2), Text(query, column + 3),
        Text(query, column + 4), Text(query, column + 5), StoredBool(query, column + 6)};
}
std::int32_t DiagnosticPosition(SQLite::Statement& query, int column) {
    const auto value = query.getColumn(column).getInt64();
    if (value < -1 || value > INT32_MAX) throw SQLite::Exception("Invalid diagnostic position", SQLITE_CORRUPT);
    return static_cast<std::int32_t>(value);
}
void ReadSources(SQLite::Statement& rows, std::string_view scope, std::vector<CacheSource>& output,
    std::size_t diagnostic_budget = std::numeric_limits<std::size_t>::max()) {
    // The parent key limit is applied before this join. Never split a source's diagnostics across pages.
    std::size_t bytes = 0;
    bool more = rows.executeStep();
    while (more) {
        CacheSource value{Text(rows, 0), Text(rows, 1), Text(rows, 2), std::nullopt};
        if (!rows.getColumn(3).isNull()) value.observation = Text(rows, 3);
        if (!rows.getColumn(4).isNull()) value.metadata_digest = Text(rows, 4);
        if (!rows.getColumn(5).isNull()) {
            auto object = ReadConverted(rows, 7);
            if (object.location.file_id != UnsignedId(rows, 5) || object.location.instance != Text(rows, 6) ||
                !object.reusable || object.model != value.model || object.container != value.container ||
                object.scope != scope)
                throw SQLite::Exception("Broken source object relationship", SQLITE_CORRUPT);
            value.converted = std::move(object);
        } else if (!rows.getColumn(6).isNull()) {
            throw SQLite::Exception("Incomplete source object relationship", SQLITE_CORRUPT);
        }
        const auto count = rows.getColumn(14).getInt64();
        do {
            if (!rows.getColumn(15).isNull()) {
                if (rows.getColumn(15).getInt64() != static_cast<std::int64_t>(value.diagnostics.size()))
                    throw SQLite::Exception("Noncontiguous diagnostic sequence", SQLITE_CORRUPT);
                const auto& diagnostic = value.diagnostics.emplace_back(Text(rows, 16), detail::Utf8Text(rows, 17),
                    detail::Utf8Text(rows, 18), DiagnosticPosition(rows, 19), DiagnosticPosition(rows, 20));
                bytes += diagnostic.kind.size() + diagnostic.location.size() + diagnostic.detail.size();
                if (bytes > diagnostic_budget && !output.empty()) return;
            }
            more = rows.executeStep();
        } while (more && Text(rows, 0) == value.source);
        if (count != static_cast<std::int64_t>(value.diagnostics.size()))
            throw SQLite::Exception("Incomplete diagnostic sequence", SQLITE_CORRUPT);
        output.push_back(std::move(value));
    }
}

constexpr auto kSelectSources =
    "SELECT s.source,s.model,s.container,s.observation,s.metadata_digest,s.file_id,s.instance,"
    "o.file_id,o.instance,o.scope,o.cache_version,o.model,o.container,o.reusable,s.diagnostic_count,"
    "d.ordinal,d.kind,d.location,d.detail,d.segment_index,d.source_offset FROM sources s "
    "LEFT JOIN objects o ON s.file_id=o.file_id AND s.instance=o.instance "
    "LEFT JOIN source_diagnostics d ON d.scope=s.scope AND d.source=s.source "
    "WHERE s.scope=?1 AND s.source IN ("_sv;

CacheMaintenance ReadMaintenanceState(Connection& connection) {
    auto& query = connection.Query("SELECT last_success,reset_revision,pending_all FROM maintenance WHERE id=1"_sv);
    if (!query.executeStep()) throw SQLite::Exception("Missing maintenance state", SQLITE_CORRUPT);
    CacheMaintenance state;
    if (!query.getColumn(0).isNull()) state.last_success_utc = EventTime(query, 0);
    state.reset_revision = UnsignedId(query, 1); state.pending_all = StoredBool(query, 2);
    return state;
}

}  // namespace

class CacheCatalog::Impl { public: std::unique_ptr<Connection> connection; };
YSM_PIMPL_DEFINITION(CacheCatalog)
CacheCatalog::CacheCatalog() = default;
CacheCatalog::~CacheCatalog() = default;
std::pair<std::unique_ptr<CacheCatalog>, Result> CacheCatalog::Open(
    const std::filesystem::path& root, const CancellationState& cancelled, bool existing_only, SchemaCommitted schema_committed) {
    auto owner = std::unique_ptr<CacheCatalog>(new CacheCatalog());
    auto [connection, result] = OpenState(root, kLayout, cancelled, schema_committed, false, existing_only);
    if (!connection) return {nullptr, result};
    owner->Pimpl().connection = std::move(connection);

    return {std::move(owner), result};
}

Values<std::uint64_t> CacheCatalog::Allocate(const CancellationState& cancelled, std::size_t count) {
    return detail::AllocateFileIds(*Pimpl().connection, count, true, cancelled);
}

Values<CacheMatch> CacheCatalog::LookupExactMany(ArtifactKind kind, std::span<const std::string> keys,
    const CancellationState& cancelled) {
    return Pimpl().connection->Run(cancelled, [&](Connection& connection) {
        CheckCatalogKind(kind);
        return detail::LookupCacheFiles(connection, kind, keys, cancelled);
    });
}
Values<ExactFile> CacheCatalog::LookupExact(ArtifactKind kind, std::string_view key, const CancellationState& cancelled) {
    auto result = LookupExactMany(kind, std::array{std::string(key)}, cancelled);
    if (result.values.empty()) return {.result = result.result};
    if (!result.values.front()) return {.result = Success(Outcome::kMissing)};
    return {.result = result.result, .values = {std::move(*result.values.front())}};
}
Result CacheCatalog::PublishExactMany(ArtifactKind kind, std::span<const ExactPublication> files,
    const CancellationState& cancelled) {
    return Pimpl().connection->Run(cancelled, [&](Connection& connection) {
        CheckCatalogKind(kind);
        connection.BeginWrite();
        detail::PublishCacheFiles(connection, kind, files, cancelled);
        connection.CommitWrite();
        return Success();
    });
}
Result CacheCatalog::PublishExact(ArtifactKind kind, std::string_view key, const CacheLocation& location,
    std::string_view content_hash, const CancellationState& cancelled) {
    return PublishExactMany(kind, std::array{ExactPublication{key, location, content_hash}}, cancelled);
}

Values<CacheSource> CacheCatalog::LookupSource(std::string_view scope, std::string_view source,
    const CancellationState& cancelled) {
    return LookupSources(scope, std::array{std::string(source)}, cancelled);
}
Values<CacheSource> CacheCatalog::LookupSources(std::string_view scope, std::span<const std::string> sources,
    const CancellationState& cancelled) {
    return Pimpl().connection->Run(cancelled, [&](Connection& connection) {
        CheckKey(scope);
        if (sources.empty() || sources.size() > kMaximumRows)
            throw std::invalid_argument("Invalid source lookup batch");
        Values<CacheSource> output{.result = Success(Outcome::kFound)};
        connection.Exec("BEGIN"_sv);
        connection.Batches(sources.size(), kSelectSources, "?"_sv, ") ORDER BY s.source,d.ordinal"_sv, cancelled,
            [&](SQLite::Statement& query, std::size_t offset, std::size_t count) {
                BindText(query, 1, scope);
                for (std::size_t i = 0; i < count; ++i) {
                    CheckKey(sources[offset + i]);
                    BindText(query, static_cast<int>(i) + 2, sources[offset + i]);
                }
                ReadSources(query, scope, output.values);
            });
        connection.Exec("COMMIT"_sv);
        if (output.values.empty()) output.result = Success(Outcome::kMissing);
        return output;
    });
}
Values<CacheSource> CacheCatalog::PageSources(std::string_view scope, std::string_view after_source,
    const CancellationState& cancelled) {
    return Pimpl().connection->Run(cancelled, [&](Connection& connection) {
        CheckKey(scope); CheckKey(after_source);
        static const auto sql = std::string(kSelectSources).append(
            "SELECT source FROM sources WHERE scope=?1 AND source>?2 ORDER BY source LIMIT 64) "
            "ORDER BY s.source,d.ordinal");
        auto& query = connection.Query(sql);
        BindText(query, 1, scope); BindText(query, 2, after_source);
        Values<CacheSource> output{.result = Success(Outcome::kFound)};
        ReadSources(query, scope, output.values, 1024 * 1024);
        return output;
    });
}
Result CacheCatalog::PublishSource(std::string_view scope, const CacheSource& source, const CancellationState& cancelled) {
    return PublishSources(scope, std::span(&source, 1), cancelled);
}
Result CacheCatalog::PublishSources(std::string_view scope, std::span<const CacheSource> sources,
    const CancellationState& cancelled) {
    return Pimpl().connection->Run(cancelled, [&](Connection& connection) {
        CheckKey(scope);
        if (scope.empty() || sources.empty() || sources.size() > kMaximumRows)
            throw std::invalid_argument("Invalid source publication batch");
        absl::flat_hash_set<std::string_view> keys;
        std::vector<std::reference_wrapper<const ConvertedObject>> objects;
        std::size_t diagnostic_count = 0;
        for (const auto& source : sources) {
            CheckKey(source.source); CheckKey(source.model); CheckKey(source.container);
            if (source.source.empty() || !keys.insert(source.source).second)
                throw std::invalid_argument("Empty or duplicate source key");
            if (source.converted ? source.metadata_digest.size() != 64 ||
                    (!source.observation.empty() && source.observation.size() != 64)
                : !source.metadata_digest.empty() || !source.observation.empty() || !source.diagnostics.empty())
                throw std::invalid_argument("Invalid converted source evidence");
            if (source.converted) {
                const auto& object = *source.converted;
                CheckKey(object.cache_version); CheckInstance(object.location.instance);
                if (object.scope != scope || object.model != source.model || object.container != source.container ||
                    !object.reusable)
                    throw std::invalid_argument("Converted source identity mismatch");
                objects.emplace_back(object);
            }
            diagnostic_count += source.diagnostics.size();
        }

        connection.BeginWrite();
        auto& domain = connection.Query("INSERT INTO scopes(scope,complete) VALUES(?,0) ON CONFLICT(scope) DO NOTHING"_sv);
        BindText(domain, 1, scope); domain.exec();
        // Multiple sources may reference the same immutable production. A collision or revoked token must
        // reject the whole batch, including any objects already inserted by earlier slices.
        std::size_t matched = 0;
        connection.Batches(objects.size(),
            "INSERT INTO objects(scope,file_id,instance,cache_version,model,container,reusable) VALUES"_sv,
            "(?1,?,?,?,?,?,1)"_sv,
            " ON CONFLICT(file_id) DO UPDATE SET reusable=1 WHERE objects.reusable=1 "
            "AND objects.instance=excluded.instance AND objects.scope=excluded.scope "
            "AND objects.cache_version=excluded.cache_version AND objects.model=excluded.model "
            "AND objects.container=excluded.container"_sv, cancelled,
            [&](SQLite::Statement& query, std::size_t offset, std::size_t count) {
                BindText(query, 1, scope);
                int p = 2;
                for (std::size_t i = 0; i < count; ++i) {
                    const auto& object = objects[offset + i].get();
                    BindLocation(query, p, object.location); p += 2;
                    BindText(query, p++, object.cache_version);
                    BindText(query, p++, object.model);
                    BindText(query, p++, object.container);
                }
                matched += query.exec();
            });
        if (matched != objects.size()) return Success(Outcome::kRejected);

        connection.Batches(sources.size(),
            "INSERT INTO sources(scope,source,model,container,file_id,instance,observation,metadata_digest,diagnostic_count) VALUES"_sv,
            "(?1,?,?,?,?,?,?,?,?)"_sv,
            " ON CONFLICT(scope,source) DO UPDATE SET model=excluded.model,container=excluded.container,"
            "file_id=excluded.file_id,instance=excluded.instance,observation=excluded.observation,"
            "metadata_digest=excluded.metadata_digest,diagnostic_count=excluded.diagnostic_count"_sv, cancelled,
            [&](SQLite::Statement& query, std::size_t offset, std::size_t count) {
                BindText(query, 1, scope);
                int p = 2;
                for (const auto& source : sources.subspan(offset, count)) {
                    BindText(query, p++, source.source); BindText(query, p++, source.model);
                    BindText(query, p++, source.container);
                    if (source.converted) BindLocation(query, p, source.converted->location);
                    else { query.bind(p); query.bind(p + 1); }
                    p += 2;
                    if (source.observation.empty()) query.bind(p++);
                    else BindText(query, p++, source.observation);
                    if (source.converted) BindText(query, p++, source.metadata_digest);
                    else query.bind(p++);
                    query.bind(p++, static_cast<std::int64_t>(source.diagnostics.size()));
                }
                detail::RequireWrites(query, count);
            });
        std::size_t parent = 0, ordinal = 0;
        connection.Batches(diagnostic_count,
            "INSERT INTO source_diagnostics(scope,source,ordinal,kind,location,detail,segment_index,source_offset) VALUES"_sv,
            "(?1,?,?,?,?,?,?,?)"_sv, ""_sv, cancelled,
            [&](SQLite::Statement& query, std::size_t, std::size_t count) {
                BindText(query, 1, scope);
                int p = 2;
                for (std::size_t i = 0; i < count; ++i) {
                    while (ordinal == sources[parent].diagnostics.size()) { ++parent; ordinal = 0; }
                    const auto& diagnostic = sources[parent].diagnostics[ordinal];
                    BindText(query, p++, sources[parent].source);
                    query.bind(p++, static_cast<std::int64_t>(ordinal++));
                    BindText(query, p++, diagnostic.kind);
                    query.bind(p++, diagnostic.location);
                    query.bind(p++, diagnostic.detail);
                    query.bind(p++, diagnostic.segment_index);
                    query.bind(p++, diagnostic.source_offset);
                }
                detail::RequireWrites(query, count);
            });
        if (cancelled.IsRequested()) return Error(Failure::kCancelled, "Operation cancelled"_sv);
        connection.CommitWrite();
        return Success();
    });
}
Result CacheCatalog::PublishSourceReferences(std::string_view scope, std::span<const SourceReference> sources,
    const CancellationState& cancelled) {
    return Pimpl().connection->Run(cancelled, [&](Connection& connection) {
        CheckKey(scope);
        if (scope.empty() || sources.empty() || sources.size() > kMaximumRows)
            throw std::invalid_argument("Invalid source reference batch");
        for (const auto& source : sources) {
            CheckKey(source.source); CheckKey(source.model); CheckKey(source.container);
            if (source.source.empty()) throw std::invalid_argument("Empty source key");
        }
        // Compare the final value of each key with the snapshot, even if a batch restores an earlier value.
        absl::flat_hash_set<std::string_view> seen;
        std::vector<SourceReference> requested;
        for (auto it = sources.rbegin(); it != sources.rend(); ++it)
            if (seen.insert(it->source).second) requested.push_back(*it);
        std::ranges::reverse(requested);
        connection.BeginWrite();
        auto& domain = connection.Query("INSERT INTO scopes(scope,complete) VALUES(?,0) ON CONFLICT(scope) DO NOTHING"_sv);
        BindText(domain, 1, scope);
        domain.exec();
        // An unchanged direct reference must not fire update triggers. Select only the needed
        // changes under this write lock, so an ignored change cannot be mistaken for an unchanged row.
        std::vector<SourceReference> changes;
        connection.Batches(requested.size(), "WITH requested(i,source,model,container) AS (VALUES "_sv,
            "(?,?,?,?)"_sv, ") SELECT i FROM requested r WHERE NOT EXISTS (SELECT 1 FROM sources s "
            "WHERE s.scope=? AND s.source=r.source AND s.model=r.model AND s.container=r.container "
            "AND s.file_id IS NULL) ORDER BY i"_sv, cancelled,
            [&](SQLite::Statement& query, std::size_t offset, std::size_t count) {
                int p = 1;
                for (auto i = offset; i < offset + count; ++i) {
                    query.bind(p++, static_cast<int>(i));
                    BindText(query, p++, requested[i].source);
                    BindText(query, p++, requested[i].model);
                    BindText(query, p++, requested[i].container);
                }
                BindText(query, p, scope);
                while (query.executeStep()) changes.push_back(requested[query.getColumn(0).getInt()]);
            });
        connection.Batches(changes.size(), "INSERT INTO sources(scope,source,model,container) VALUES"_sv,
            "(?1,?,?,?)"_sv, " ON CONFLICT(scope,source) DO UPDATE SET model=excluded.model,"
            "container=excluded.container,file_id=NULL,instance=NULL,observation=NULL,metadata_digest=NULL,diagnostic_count=0"_sv,
            cancelled, [&](SQLite::Statement& query, std::size_t offset, std::size_t count) {
                BindText(query, 1, scope);
                int p = 2;
                for (const auto& source : std::span(changes).subspan(offset, count)) {
                    BindText(query, p++, source.source);
                    BindText(query, p++, source.model);
                    BindText(query, p++, source.container);
                }
                detail::RequireWrites(query, count);
            });
        if (cancelled.IsRequested()) return Error(Failure::kCancelled, "Operation cancelled"_sv);
        connection.CommitWrite();
        return Success();
    });
}
Result CacheCatalog::SetScopeComplete(std::string_view scope, bool complete, const CancellationState& cancelled) {
    return SetScopesComplete(std::array{std::string(scope)}, complete, cancelled);
}
Result CacheCatalog::SetScopesComplete(std::span<const std::string> scopes, bool complete, const CancellationState& cancelled) {
    return Pimpl().connection->Run(cancelled, [&](Connection& connection) {
        if (scopes.empty() || scopes.size() > kMaximumRows)
            throw std::invalid_argument("Invalid scope batch");
        for (const auto& scope : scopes) {
            CheckKey(scope);
            if (scope.empty()) throw std::invalid_argument("Empty source scope");
        }
        connection.BeginWrite();
        connection.Batches(scopes.size(), "INSERT INTO scopes(complete,scope) VALUES"_sv,
            "(?1,?)"_sv, " ON CONFLICT(scope) DO UPDATE SET complete=excluded.complete"_sv, cancelled,
            [&](SQLite::Statement& query, std::size_t offset, std::size_t count) {
                query.bind(1, static_cast<int>(complete));
                int p = 2;
                for (const auto& scope : scopes.subspan(offset, count)) BindText(query, p++, scope);
                detail::RequireWrites(query, count);
            });
        connection.CommitWrite();
        return Success();
    });
}
Result CacheCatalog::SetReferencesComplete(bool complete, const CancellationState& cancelled) {
    return Pimpl().connection->Run(cancelled, [&](Connection& connection) {
        auto& query = connection.Query("UPDATE coverage SET complete=? WHERE id=1"_sv);
        query.bind(1, static_cast<int>(complete)); connection.Write(query); return Success();
    });
}
Values<CacheScope> CacheCatalog::PageScopes(std::string_view after_scope, const CancellationState& cancelled) {
    return Pimpl().connection->Run(cancelled, [&](Connection& connection) {
        CheckKey(after_scope);
        auto& query = connection.Query("SELECT scope,complete FROM scopes WHERE scope>? ORDER BY scope LIMIT 64"_sv);
        BindText(query, 1, after_scope);
        Values<CacheScope> output{.result = Success(Outcome::kFound)};
        while (query.executeStep()) output.values.push_back({Text(query, 0), StoredBool(query, 1)});
        return output;
    });
}
Result CacheCatalog::FinishScan(std::string_view scope, std::span<const std::string> obsolete_sources,
    const CancellationState& cancelled) {
    return Pimpl().connection->Run(cancelled, [&](Connection& connection) {
        CheckKey(scope);
        if (obsolete_sources.size() > kMaximumRows) throw std::invalid_argument("Source retirement exceeds bound");
        connection.BeginWrite();
        detail::DeleteKeys(connection, obsolete_sources.size(), "sources WHERE scope=? AND source IN ("_sv,
            "?"_sv, cancelled, [&](SQLite::Statement& query, std::size_t offset, std::size_t count) {
                BindText(query, 1, scope);
                int p = 2;
                for (const auto& source : obsolete_sources.subspan(offset, count)) {
                    CheckKey(source);
                    BindText(query, p++, source);
                }
            });
        connection.CommitWrite(); return Success();
    });
}
Values<ContentReferences> CacheCatalog::References(std::string_view container,
    const CancellationState& cancelled) {
    return ReferencesMany(std::array{std::string(container)}, cancelled);
}
Values<ContentReferences> CacheCatalog::ReferencesMany(std::span<const std::string> containers,
    const CancellationState& cancelled) {
    return Pimpl().connection->Run(cancelled, [&](Connection& connection) {
        return ReadReferences(connection, containers, cancelled,
            "SELECT complete,1+(SELECT count(*) FROM scopes),(SELECT count(*) FROM scopes WHERE complete=0) "
            "FROM coverage WHERE id=1"_sv,
            ") SELECT idx,EXISTS(SELECT 1 FROM sources WHERE container=keys.key) FROM keys ORDER BY idx"_sv);
    });
}
Values<ConvertedObject> CacheCatalog::PageConverted(std::optional<std::uint64_t> after_id,
    const CancellationState& cancelled) {
    return Pimpl().connection->Run(cancelled, [&](Connection& connection) {
        auto& query = connection.Query("SELECT file_id,instance,scope,cache_version,model,container,reusable FROM objects "
            "WHERE file_id BETWEEN ?1 AND ?2 ORDER BY file_id LIMIT ?3"_sv);
        Values<ConvertedObject> output{.result = Success(Outcome::kFound)};
        ReadObjectPage(connection, query, after_id, [&](SQLite::Statement& row) {
            output.values.push_back(ReadConverted(row));
        });
        return output;
    });
}
Values<ConvertedObject> CacheCatalog::PageConvertedScope(std::string_view scope, std::optional<std::uint64_t> after_id,
    const CancellationState& cancelled) {
    return Pimpl().connection->Run(cancelled, [&](Connection& connection) {
        CheckKey(scope);
        auto& query = connection.Query("SELECT file_id,instance,scope,cache_version,model,container,reusable FROM objects "
            "WHERE file_id BETWEEN ?1 AND ?2 AND scope=?4 ORDER BY file_id LIMIT ?3"_sv);
        BindText(query, 4, scope);
        Values<ConvertedObject> output{.result = Success(Outcome::kFound)};
        ReadObjectPage(connection, query, after_id, [&](SQLite::Statement& row) {
            output.values.push_back(ReadConverted(row));
        });
        return output;
    });
}
Values<bool> CacheCatalog::OwnsFile(std::uint64_t file_id, const CancellationState& cancelled) {
    return Pimpl().connection->Run(cancelled, [&](Connection& connection) -> Values<bool> {
        auto& query = connection.Query("SELECT EXISTS(SELECT 1 FROM objects WHERE file_id=?)"_sv);
        query.bind(1, SignedId(file_id)); query.executeStep();
        return {.result = Success(Outcome::kFound), .values = {StoredBool(query, 0)}};
    });
}
Result CacheCatalog::RevokeConverted(const CacheLocation& location, const CancellationState& cancelled) {
    return RevokeConverted(std::span(&location, 1), cancelled);
}
Result CacheCatalog::RevokeConverted(std::span<const CacheLocation> locations, const CancellationState& cancelled) {
    return detail::RevokeObjects(*Pimpl().connection, locations, true, cancelled);
}
Result CacheCatalog::ForgetConverted(const CacheLocation& location, const CancellationState& cancelled) {
    return ForgetConverted(std::span(&location, 1), cancelled);
}
Result CacheCatalog::ForgetConverted(std::span<const CacheLocation> locations, const CancellationState& cancelled) {
    return detail::ForgetObjects(*Pimpl().connection, locations, true, cancelled);
}
Values<CacheMaintenance> CacheCatalog::ReadMaintenance(const CancellationState& cancelled) {
    return Pimpl().connection->Run(cancelled, [&](Connection& connection) -> Values<CacheMaintenance> {
        return {.result = Success(Outcome::kFound), .values = {ReadMaintenanceState(connection)}};
    });
}
Result CacheCatalog::ResetMaintenance(bool request_all, const CancellationState& cancelled) {
    return Pimpl().connection->Run(cancelled, [&](Connection& connection) {
        connection.BeginWrite();
        const auto state = ReadMaintenanceState(connection);
        if (state.reset_revision == (std::numeric_limits<std::uint64_t>::max)())
            return Error(Failure::kCapacity, "Cache maintenance revision exhausted"_sv);
        auto& query = connection.Query("UPDATE maintenance SET last_success=NULL,reset_revision=?,pending_all=? WHERE id=1"_sv);
        query.bind(1, SignedId(state.reset_revision + 1)); query.bind(2, static_cast<int>(request_all || state.pending_all)); query.exec();
        connection.CommitWrite(); return Success();
    });
}
Result CacheCatalog::CompleteMaintenance(std::uint64_t accepted_revision, std::int64_t utc_seconds,
    const CancellationState& cancelled) {
    return Pimpl().connection->Run(cancelled, [&](Connection& connection) {
        if (utc_seconds < 0) throw std::invalid_argument("Negative maintenance completion time");
        auto& query = connection.Query("UPDATE maintenance SET last_success=?,pending_all=0 WHERE id=1 AND reset_revision=? RETURNING id"_sv);
        query.bind(1, utc_seconds); query.bind(2, SignedId(accepted_revision));
        const bool found = connection.WriteReturningOne(query, "Multiple maintenance records"_sv);
        return Success(found ? Outcome::kCommitted : Outcome::kRejected);
    });
}

}  // namespace ysm::storage
