#include "cache_queries.h"

#include <algorithm>
#include <bit>
#include <stdexcept>

#include <sqlite3.h>

namespace ysm::storage::detail {

std::int64_t SignedId(std::uint64_t value) { return std::bit_cast<std::int64_t>(value); }
std::uint64_t UnsignedId(SQLite::Statement& query, int column) {
    if (!query.getColumn(column).isInteger()) throw SQLite::Exception("Invalid integer ID", SQLITE_CORRUPT);
    return std::bit_cast<std::uint64_t>(query.getColumn(column).getInt64());
}
bool StoredBool(SQLite::Statement& query, int column) {
    const auto value = query.getColumn(column);
    if (!value.isInteger() || (value.getInt64() != 0 && value.getInt64() != 1))
        throw SQLite::Exception("Invalid stored boolean", SQLITE_CORRUPT);
    return value.getInt64() != 0;
}
void CheckInstance(std::string_view token) {
    CheckKey(token);
    if (token.size() != 36) throw std::invalid_argument("Invalid production token");
}
CacheLocation ReadLocation(SQLite::Statement& query, int column) {
    auto token = Text(query, column + 1);
    if (token.size() != 36) throw SQLite::Exception("Invalid production token", SQLITE_CORRUPT);
    return {UnsignedId(query, column), std::move(token)};
}
void BindLocation(SQLite::Statement& query, int column, const CacheLocation& location) {
    CheckInstance(location.instance);
    query.bind(column, SignedId(location.file_id)); BindText(query, column + 1, location.instance);
}

void CheckBatchSize(std::size_t rows) {
    if (rows == 0 || rows > kMaximumRows) throw std::invalid_argument("Invalid storage batch size");
}

void DeleteKeys(Connection& db, std::size_t rows, std::string_view predicate, std::string_view tuple,
    const CancellationState& cancelled, absl::FunctionRef<void(SQLite::Statement&, std::size_t, std::size_t)> bind) {
    std::size_t removed = 0;
    db.Batches(rows, std::string("DELETE FROM ").append(predicate), tuple, ")"_sv, cancelled,
        [&](SQLite::Statement& query, std::size_t offset, std::size_t count) {
            bind(query, offset, count);
            removed += query.exec();
        });
    if (removed == rows) return;
    // A peer may have removed the key or changed a conditional reference before we acquired the lock.
    // A matching row still present under the write lock means the deletion was skipped.
    db.Batches(rows, std::string("SELECT 1 FROM ").append(predicate), tuple, ") LIMIT 1"_sv, cancelled,
        [&](SQLite::Statement& query, std::size_t offset, std::size_t count) {
            bind(query, offset, count);
            if (query.executeStep()) throw SQLite::Exception("Incomplete reference deletion", SQLITE_CORRUPT);
        });
}

Values<std::uint64_t> AllocateFileIds(Connection& db, std::size_t count, bool has_objects,
    const CancellationState& cancelled) {
    return db.Run(cancelled, [&](Connection& connection) -> Values<std::uint64_t> {
        CheckBatchSize(count);
        connection.BeginWrite();
        auto& query = connection.Query("SELECT next_id,exhausted FROM allocator WHERE id=1"_sv);
        if (!query.executeStep()) throw SQLite::Exception("Missing allocator state", SQLITE_CORRUPT);
        auto next = UnsignedId(query, 0);
        bool exhausted = StoredBool(query, 1);
        query.reset();
        Values<std::uint64_t> output{.result = Success()};
        output.values.reserve(count);
        while (output.values.empty()) {
            if (cancelled.IsRequested()) throw SQLite::Exception("Allocation cancelled", SQLITE_INTERRUPT);
            if (exhausted) return {.result = Error(Failure::kCapacity, "Cache file ID space exhausted"_sv)};
            // Stop at the SQLite signed boundary so even the last unsigned range is one index scan.
            const auto end = SignedId(next) < 0 ? UINT64_MAX : static_cast<std::uint64_t>(INT64_MAX);
            const auto last = next + std::min<std::uint64_t>(count - 1, end - next);
            auto candidate = next;
            if (has_objects) {
                // A missing file can still be owned after a partial cleanup and allocator reconstruction.
                auto& owned = connection.Query("SELECT file_id FROM objects WHERE file_id BETWEEN ? AND ? "
                    "ORDER BY file_id"_sv);
                owned.bind(1, SignedId(next));
                owned.bind(2, SignedId(last));
                while (owned.executeStep()) {
                    const auto id = UnsignedId(owned, 0);
                    while (candidate < id) output.values.push_back(candidate++);
                    candidate = id + 1;
                }
            }
            while (candidate - next <= last - next) output.values.push_back(candidate++);
            exhausted = last == UINT64_MAX;
            next = exhausted ? last : last + 1;
        }
        auto& update = connection.Query("UPDATE allocator SET next_id=?,exhausted=? WHERE id=1"_sv);
        update.bind(1, SignedId(next));
        update.bind(2, static_cast<int>(exhausted));
        if (update.exec() != 1) throw SQLite::Exception("Missing allocator update", SQLITE_CORRUPT);
        connection.CommitWrite();
        return output;
    });
}

namespace {

void BindLocations(SQLite::Statement& query, std::span<const CacheLocation> locations) {
    int parameter = 1;
    for (const auto& location : locations) {
        BindLocation(query, parameter, location);
        parameter += 2;
    }
}

bool ChangeObjects(Connection& db, std::span<const CacheLocation> locations, const CancellationState& cancelled,
    std::string_view prefix, std::string_view suffix) {
    std::size_t changed = 0;
    db.Batches(locations.size(), prefix, "(?,?)"_sv, suffix, cancelled,
        [&](SQLite::Statement& query, std::size_t offset, std::size_t count) {
            BindLocations(query, locations.subspan(offset, count));
            changed += query.exec();
        });
    return changed == locations.size();
}

}  // namespace

Result RevokeObjects(Connection& db, std::span<const CacheLocation> locations, bool catalog,
    const CancellationState& cancelled) {
    return db.Run(cancelled, [&](Connection& connection) {
        CheckBatchSize(locations.size());
        connection.BeginWrite();
        // A stale token rejects the entire slice before the caller can delete a single file.
        if (!ChangeObjects(connection, locations, cancelled,
            "UPDATE objects SET reusable=0 WHERE (file_id,instance) IN (VALUES "_sv, ")"_sv))
            return Success(Outcome::kRejected);
        if (catalog) {
            ChangeObjects(connection, locations, cancelled,
                "UPDATE sources SET file_id=NULL,instance=NULL,observation=NULL,metadata_digest=NULL,diagnostic_count=0 "
                "WHERE file_id IS NOT NULL AND (file_id,instance) IN (VALUES "_sv, ")"_sv);
            // One production can have zero or many sources. Only absence of all links permits deletion.
            connection.Batches(locations.size(),
                "SELECT 1 FROM sources WHERE file_id IS NOT NULL AND (file_id,instance) IN (VALUES "_sv,
                "(?,?)"_sv, ") LIMIT 1"_sv, cancelled,
                [&](SQLite::Statement& query, std::size_t offset, std::size_t count) {
                    BindLocations(query, locations.subspan(offset, count));
                    if (query.executeStep()) throw SQLite::Exception("Incomplete source unlink", SQLITE_CORRUPT);
                });
        }
        connection.CommitWrite();
        return Success();
    });
}

Result ForgetObjects(Connection& db, std::span<const CacheLocation> locations, bool catalog,
    const CancellationState& cancelled) {
    return db.Run(cancelled, [&](Connection& connection) {
        CheckBatchSize(locations.size());
        connection.BeginWrite();
        if (!ChangeObjects(connection, locations, cancelled,
            "DELETE FROM objects WHERE reusable=0 AND (file_id,instance) IN (VALUES "_sv,
            catalog ? ") AND NOT EXISTS(SELECT 1 FROM sources WHERE file_id=objects.file_id "
                      "AND instance=objects.instance)"_sv : ")"_sv))
            return Success(Outcome::kRejected);
        connection.CommitWrite();
        return Success();
    });
}

void CheckCacheTables(SQLite::Database& db) {
    CheckTable(db, "exact"_sv, {{"kind"_sv, "INTEGER"_sv, 1, 1}, {"key"_sv, "TEXT"_sv, 1, 2},
        {"file_id"_sv, "INTEGER"_sv, 1, 0}, {"instance"_sv, "TEXT"_sv, 1, 0},
        {"content_hash"_sv, "TEXT"_sv, 0, 0}});
    CheckTable(db, "coverage"_sv, {{"id"_sv, "INTEGER"_sv, 0, 1}, {"complete"_sv, "INTEGER"_sv, 1, 0}});
    RequireLayout(Scalar(db, "SELECT count(*) FROM coverage WHERE id=1 AND complete IN(0,1)"_sv) == 1,
        "Missing source domain coverage"_sv);
}

static bool ValidDigest(std::string_view hash) {
    return hash.size() == 64 && hash.find_first_not_of("0123456789abcdef") == std::string_view::npos;
}

Values<CacheMatch> LookupCacheFiles(Connection& connection, ArtifactKind kind, std::span<const std::string> keys,
    const CancellationState& cancelled) {
    CheckBatchSize(keys.size());
    Values<CacheMatch> output{.result = Success(Outcome::kFound)};
    output.values.reserve(keys.size());
    // Explicit ordinals preserve duplicates and misses without depending on VALUES iteration order.
    connection.Exec("BEGIN"_sv);
    connection.Batches(keys.size(), "WITH keys(idx,key) AS (VALUES "_sv, "(?,?)"_sv,
        ") SELECT e.file_id,e.instance,e.content_hash FROM keys LEFT JOIN exact e "
        "ON e.kind=? AND e.key=keys.key ORDER BY keys.idx"_sv, cancelled,
        [&](SQLite::Statement& query, std::size_t offset, std::size_t count) {
            int parameter = 1;
            for (const auto& key : keys.subspan(offset, count)) {
                CheckKey(key);
                query.bind(parameter, parameter);
                BindText(query, parameter + 1, key);
                parameter += 2;
            }
            query.bind(parameter, static_cast<int>(kind));
            while (query.executeStep()) {
                if (query.getColumn(0).isNull()) {
                    output.values.emplace_back(std::nullopt);
                    continue;
                }
                auto digest = query.getColumn(2).isNull() ? std::string{} : Text(query, 2);
                if (kind == ArtifactKind::kPreview ? !ValidDigest(digest) : !query.getColumn(2).isNull())
                    throw SQLite::Exception("Invalid stored artifact digest", SQLITE_CORRUPT);
                output.values.push_back(ExactFile{ReadLocation(query), std::move(digest)});
            }
        });
    if (output.values.size() != keys.size()) throw SQLite::Exception("Invalid exact lookup count", SQLITE_CORRUPT);
    connection.Exec("COMMIT"_sv);
    return output;
}

void PublishCacheFiles(Connection& connection, ArtifactKind kind, std::span<const ExactPublication> files,
    const CancellationState& cancelled) {
    CheckBatchSize(files.size());
    connection.Batches(files.size(), "INSERT INTO exact(kind,key,file_id,instance,content_hash) VALUES "_sv,
        "(?1,?,?,?,?)"_sv, " ON CONFLICT(kind,key) DO UPDATE SET file_id=excluded.file_id,"
        "instance=excluded.instance,content_hash=excluded.content_hash"_sv, cancelled,
        [&](SQLite::Statement& query, std::size_t offset, std::size_t count) {
            query.bind(1, static_cast<int>(kind));
            int parameter = 2;
            for (const auto& file : files.subspan(offset, count)) {
                CheckKey(file.key);
                if (kind == ArtifactKind::kPreview ? !ValidDigest(file.content_hash) : !file.content_hash.empty())
                    throw std::invalid_argument("Invalid artifact digest");
                BindText(query, parameter, file.key);
                BindLocation(query, parameter + 1, file.location);
                if (file.content_hash.empty()) query.bind(parameter + 3);
                else BindText(query, parameter + 3, file.content_hash);
                parameter += 4;
            }
            RequireWrites(query, count);
        });
}

Values<ContentReferences> ReadReferences(Connection& connection, std::span<const std::string> containers,
    const CancellationState& cancelled, CStringView coverage_sql, CStringView reference_sql) {
    if (containers.empty() || containers.size() > kMaximumRows)
        throw std::invalid_argument("Invalid reference batch");
    for (const auto& container : containers) CheckKey(container);

    connection.Exec("BEGIN"_sv);
    auto& coverage = connection.Query(coverage_sql);
    if (!coverage.executeStep()) throw SQLite::Exception("Missing reference coverage", SQLITE_CORRUPT);
    const auto root_complete = StoredBool(coverage, 0);
    const auto domains = EventTime(coverage, 1), incomplete_scopes = EventTime(coverage, 2);
    if (incomplete_scopes >= domains) throw SQLite::Exception("Invalid reference coverage", SQLITE_CORRUPT);
    const auto incomplete = incomplete_scopes + !root_complete;
    coverage.reset();
    const auto absent = incomplete ? ReferenceState::kUnknown : ReferenceState::kUnreferenced;
    Values<ContentReferences> output{.result = Success(Outcome::kFound)};
    output.values.reserve(containers.size());
    connection.Batches(containers.size(), "WITH keys(idx,key) AS (VALUES "_sv, "(?,?)"_sv, reference_sql, cancelled,
        [&](SQLite::Statement& query, std::size_t offset, std::size_t count) {
            int parameter = 1;
            for (std::size_t i = offset; i < offset + count; ++i) {
                query.bind(parameter++, static_cast<int>(i));
                BindText(query, parameter++, containers[i]);
            }
            while (query.executeStep()) {
                if (UnsignedId(query, 0) != output.values.size())
                    throw SQLite::Exception("Unordered reference lookup result", SQLITE_CORRUPT);
                output.values.push_back({StoredBool(query, 1) ? ReferenceState::kReferenced : absent, domains, incomplete});
            }
        });
    if (output.values.size() != containers.size())
        throw SQLite::Exception("Incomplete reference lookup result", SQLITE_CORRUPT);
    if (cancelled.IsRequested()) return {.result = Error(Failure::kCancelled, "Operation cancelled"_sv)};
    connection.Exec("COMMIT"_sv);
    return output;
}

}  // namespace ysm::storage::detail
