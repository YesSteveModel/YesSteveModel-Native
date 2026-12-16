#include <storage/bake_index.h>

#include "cache_queries.h"

#include <algorithm>
#include <stdexcept>
#include <sqlite3.h>

namespace ysm::storage {

using detail::BindLocation;
using detail::BindText;
using detail::CheckInstance;
using detail::CheckKey;
using detail::CheckTable;
using detail::Connection;
using detail::Error;
using detail::Layout;
using detail::OpenState;
using detail::ReadLocation;
using detail::ReadObjectPage;
using detail::RequireLayout;
using detail::Scalar;
using detail::SignedId;
using detail::StoredBool;
using detail::Success;
using detail::Text;

namespace {

void CheckBakeTables(SQLite::Database& db) {
    CheckTable(db, "objects"_sv, {{"file_id"_sv, "INTEGER"_sv, 0, 1}, {"instance"_sv, "TEXT"_sv, 1, 0},
        {"kind"_sv, "INTEGER"_sv, 1, 0}, {"cache_version"_sv, "TEXT"_sv, 1, 0}, {"container"_sv, "TEXT"_sv, 1, 0},
        {"binding"_sv, "TEXT"_sv, 1, 0}, {"purpose"_sv, "TEXT"_sv, 1, 0}, {"exact_key"_sv, "TEXT"_sv, 1, 0},
        {"abi"_sv, "TEXT"_sv, 1, 0}, {"capability"_sv, "TEXT"_sv, 1, 0},
        {"engine_package"_sv, "TEXT"_sv, 1, 0}, {"compilation"_sv, "TEXT"_sv, 1, 0}, {"frozen"_sv, "TEXT"_sv, 1, 0},
        {"reusable"_sv, "INTEGER"_sv, 1, 0}});
    RequireLayout(Scalar(db, "SELECT count(*) FROM pragma_index_list('objects') WHERE name='reusable_key' AND \"unique\"=1 AND partial=1"_sv) == 1,
        "Missing bake exact identity index"_sv);
}

constexpr Layout kLayout{
    .file = kBakeFile,
    .revision = 1,
    .journal_mode = "delete"_sv,
    .schema = "CREATE TABLE objects(file_id INTEGER PRIMARY KEY,instance TEXT NOT NULL,kind INTEGER NOT NULL,"
            "cache_version TEXT NOT NULL,container TEXT NOT NULL,binding TEXT NOT NULL,purpose TEXT NOT NULL,"
            "exact_key TEXT NOT NULL,abi TEXT NOT NULL,capability TEXT NOT NULL,"
            "engine_package TEXT NOT NULL,compilation TEXT NOT NULL,frozen TEXT NOT NULL,"
            "reusable INTEGER NOT NULL CHECK(reusable IN(0,1)),UNIQUE(file_id,instance)) STRICT;"
            "CREATE UNIQUE INDEX reusable_key ON objects(kind,cache_version,container,binding,purpose,exact_key,"
            "abi,capability,engine_package,compilation,frozen) WHERE reusable=1;"_sv,
    .validate_tables = CheckBakeTables,
};

void CheckPartition(const BakePartition& partition) {
    if (partition.kind != BakeKind::kGeometry && partition.kind != BakeKind::kAnimation)
        throw std::invalid_argument("Invalid bake kind");
    CheckKey(partition.cache_version); CheckKey(partition.container); CheckKey(partition.binding); CheckKey(partition.purpose);
}
void BindPartition(SQLite::Statement& query, const BakePartition& partition, int parameter = 1) {
    CheckPartition(partition);
    query.bind(parameter++, static_cast<int>(partition.kind));
    BindText(query, parameter++, partition.cache_version);
    BindText(query, parameter++, partition.container);
    BindText(query, parameter++, partition.binding);
    BindText(query, parameter, partition.purpose);
}
void BindKey(SQLite::Statement& query, const BakeKey& key, int parameter) {
    BindPartition(query, key.partition, parameter);
    parameter += 5;
    for (const std::string_view value : {std::string_view(key.exact), std::string_view(key.abi),
        std::string_view(key.capability), std::string_view(key.engine_package), std::string_view(key.compilation),
        std::string_view(key.frozen)}) {
        CheckKey(value);
        BindText(query, parameter++, value);
    }
}
BakeObject ReadBakeObject(SQLite::Statement& query) {
    BakeObject value;
    value.location = ReadLocation(query);
    const auto kind = query.getColumn(2);
    if (!kind.isInteger() || (kind.getInt64() != static_cast<int>(BakeKind::kGeometry) &&
        kind.getInt64() != static_cast<int>(BakeKind::kAnimation)))
        throw SQLite::Exception("Invalid bake kind", SQLITE_CORRUPT);
    value.key = {{static_cast<BakeKind>(kind.getInt64()), Text(query, 3), Text(query, 4), Text(query, 5), Text(query, 6)},
        Text(query, 7), Text(query, 8), Text(query, 9), Text(query, 10), Text(query, 11), Text(query, 12)};
    return value;
}

}  // namespace

class BakeIndex::Impl { public: std::unique_ptr<Connection> connection; bool read_only = false; };
YSM_PIMPL_DEFINITION(BakeIndex)
BakeIndex::BakeIndex() = default;
BakeIndex::~BakeIndex() = default;
std::pair<std::unique_ptr<BakeIndex>, Result> BakeIndex::Open(
    const std::filesystem::path& root, bool read_only, const CancellationState& cancelled, SchemaCommitted schema_committed) {
    auto owner = std::unique_ptr<BakeIndex>(new BakeIndex());
    auto [connection, result] = OpenState(root, kLayout, cancelled, schema_committed, read_only);
    if (!connection) return {nullptr, result};
    owner->Pimpl().connection = std::move(connection);
    owner->Pimpl().read_only = read_only;
    return {std::move(owner), result};
}

Values<std::uint64_t> BakeIndex::Allocate(const CancellationState& cancelled, std::size_t count) {
    if (Pimpl().read_only) return {.result = Error(Failure::kAccessIo, "Read-only bake index"_sv)};
    return detail::AllocateFileIds(*Pimpl().connection, count, true, cancelled);
}

Values<CacheMatch> BakeIndex::LookupExactMany(std::span<const BakeKey> keys, const CancellationState& cancelled) {
    return Pimpl().connection->Run(cancelled, [&](Connection& db) {
        detail::CheckBatchSize(keys.size());
        Values<CacheMatch> output{.result = Success(Outcome::kFound)};
        output.values.reserve(keys.size());
        db.Exec("BEGIN"_sv);
        db.Batches(keys.size(), "WITH keys(idx,kind,cache_version,container,binding,purpose,exact_key,abi,capability,"
            "engine_package,compilation,frozen) AS (VALUES "_sv, "(?,?,?,?,?,?,?,?,?,?,?,?)"_sv,
            ") SELECT file_id,instance FROM keys LEFT JOIN (SELECT * FROM objects WHERE reusable=1) "
            "USING(kind,cache_version,container,binding,purpose,exact_key,abi,capability,engine_package,compilation,frozen) "
            "ORDER BY idx"_sv, cancelled, [&](SQLite::Statement& query, std::size_t offset, std::size_t count) {
                int parameter = 1;
                for (std::size_t i = offset; i < offset + count; ++i) {
                    query.bind(parameter++, static_cast<int>(i));
                    BindKey(query, keys[i], parameter);
                    parameter += 11;
                }
                while (query.executeStep()) {
                    if (query.getColumn(0).isNull()) output.values.emplace_back(std::nullopt);
                    else output.values.push_back(ExactFile{ReadLocation(query), {}});
                }
            });
        if (output.values.size() != keys.size()) throw SQLite::Exception("Invalid bake lookup count", SQLITE_CORRUPT);
        db.Exec("COMMIT"_sv);
        return output;
    });
}
Values<CacheLocation> BakeIndex::LookupExact(const BakeKey& key, const CancellationState& cancelled) {
    auto matches = LookupExactMany(std::span(&key, 1), cancelled);
    if (matches.values.empty()) return {.result = matches.result};
    if (!matches.values.front()) return {.result = Success(Outcome::kMissing)};
    return {.result = matches.result, .values = {std::move(matches.values.front()->location)}};
}
Values<bool> BakeIndex::HasPartition(const BakePartition& partition, const CancellationState& cancelled) {
    return Pimpl().connection->Run(cancelled, [&](Connection& connection) -> Values<bool> {
        auto& query = connection.Query("SELECT EXISTS(SELECT 1 FROM objects WHERE kind=? AND cache_version=? AND container=? AND binding=? AND purpose=? AND reusable=1)"_sv);
        BindPartition(query, partition); query.executeStep();
        return {.result = Success(Outcome::kFound), .values = {StoredBool(query, 0)}};
    });
}
Values<bool> BakeIndex::OwnsFile(std::uint64_t file_id, const CancellationState& cancelled) {
    return Pimpl().connection->Run(cancelled, [&](Connection& connection) -> Values<bool> {
        auto& query = connection.Query("SELECT EXISTS(SELECT 1 FROM objects WHERE file_id=?)"_sv);
        query.bind(1, SignedId(file_id)); query.executeStep();
        return {.result = Success(Outcome::kFound), .values = {StoredBool(query, 0)}};
    });
}
Result BakeIndex::Publish(const BakeObject& object, const CancellationState& cancelled) {
    return PublishMany(std::span(&object, 1), cancelled);
}
Result BakeIndex::PublishMany(std::span<const BakeObject> rows, const CancellationState& cancelled) {
    if (Pimpl().read_only) return Error(Failure::kAccessIo, "Read-only bake index"_sv);
    return Pimpl().connection->Run(cancelled, [&](Connection& db) {
        detail::CheckBatchSize(rows.size());
        db.BeginWrite();
        // A retired production stays immutable until physical deletion and ownership cleanup both finish.
        bool owned = false;
        db.Batches(rows.size(), "SELECT 1 FROM objects WHERE file_id IN ("_sv, "?"_sv, ") LIMIT 1"_sv,
            cancelled, [&](SQLite::Statement& query, std::size_t offset, std::size_t count) {
                int parameter = 1;
                for (const auto& row : rows.subspan(offset, count))
                    query.bind(parameter++, SignedId(row.location.file_id));
                if (query.executeStep()) owned = true;
            });
        if (owned) return Success(Outcome::kRejected);
        db.Batches(rows.size(), "UPDATE objects SET reusable=0 WHERE reusable=1 AND (kind,cache_version,container,"
            "binding,purpose,exact_key,abi,capability,engine_package,compilation,frozen) IN (VALUES "_sv,
            "(?,?,?,?,?,?,?,?,?,?,?)"_sv, ")"_sv, cancelled,
            [&](SQLite::Statement& query, std::size_t offset, std::size_t count) {
                int parameter = 1;
                for (const auto& row : rows.subspan(offset, count)) {
                    BindKey(query, row.key, parameter);
                    parameter += 11;
                }
                query.exec();
            });
        db.Batches(rows.size(), "INSERT INTO objects(kind,cache_version,container,binding,purpose,exact_key,abi,"
            "capability,engine_package,compilation,frozen,file_id,instance,reusable) VALUES "_sv,
            "(?,?,?,?,?,?,?,?,?,?,?,?,?,?)"_sv, ""_sv, cancelled,
            [&](SQLite::Statement& query, std::size_t offset, std::size_t count) {
                int parameter = 1;
                for (std::size_t i = offset; i < offset + count; ++i) {
                    const auto& row = rows[i];
                    BindKey(query, row.key, parameter);
                    BindLocation(query, parameter + 11, row.location);
                    // Duplicate keys retain all productions but only the last is reusable.
                    const bool replaced = std::ranges::contains(rows.subspan(i + 1), row.key, &BakeObject::key);
                    query.bind(parameter + 13, replaced ? 0 : 1);
                    parameter += 14;
                }
                detail::RequireWrites(query, count);
            });
        db.CommitWrite();
        return Success();
    });
}

Values<BakeObject> BakeIndex::PageObjects(std::optional<std::uint64_t> after_id, const CancellationState& cancelled) {
    return Pimpl().connection->Run(cancelled, [&](Connection& connection) {
        auto& query = connection.Query("SELECT file_id,instance,kind,cache_version,container,binding,purpose,exact_key,abi,capability,engine_package,compilation,frozen FROM objects "
            "WHERE file_id BETWEEN ?1 AND ?2 ORDER BY file_id LIMIT ?3"_sv);
        Values<BakeObject> output{.result = Success(Outcome::kFound)};
        ReadObjectPage(connection, query, after_id, [&](SQLite::Statement& row) {
            output.values.push_back(ReadBakeObject(row));
        });
        return output;
    });
}
Result BakeIndex::Revoke(const CacheLocation& location, const CancellationState& cancelled) {
    return RevokeMany(std::span(&location, 1), cancelled);
}
Result BakeIndex::RevokeMany(std::span<const CacheLocation> locations, const CancellationState& cancelled) {
    if (Pimpl().read_only) return Error(Failure::kAccessIo, "Read-only bake index"_sv);
    return detail::RevokeObjects(*Pimpl().connection, locations, false, cancelled);
}
Result BakeIndex::Forget(const CacheLocation& location, const CancellationState& cancelled) {
    return ForgetMany(std::span(&location, 1), cancelled);
}
Result BakeIndex::ForgetMany(std::span<const CacheLocation> locations, const CancellationState& cancelled) {
    if (Pimpl().read_only) return Error(Failure::kAccessIo, "Read-only bake index"_sv);
    return detail::ForgetObjects(*Pimpl().connection, locations, false, cancelled);
}

}  // namespace ysm::storage
