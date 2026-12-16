#include <storage/player_data.h>

#include "database.h"

#include <absl/container/flat_hash_set.h>
#include <bit>
#include <span>
#include <simdutf.h>
#include <stdexcept>
#include <sqlite3.h>

namespace ysm::storage {

using detail::BindBlob;
using detail::BindText;
using detail::CheckKey;
using detail::CheckTable;
using detail::Connection;
using detail::FailureLog;
using detail::Layout;
using detail::OpenState;
using detail::RequireWrites;
using detail::Success;
using detail::Text;

namespace {
constexpr int kMaximumSelectionLocationBytes = 1024 * 1024;

void CheckPreferencesTable(SQLite::Database& db) {
    CheckTable(db, "local_selection"_sv, {{"player_uuid"_sv, "BLOB"_sv, 1, 1}, {"model_id"_sv, "TEXT"_sv, 1, 0},
        {"texture"_sv, "TEXT"_sv, 1, 0}, {"location"_sv, "TEXT"_sv, 0, 0}}, false, true);
    CheckTable(db, "favourite"_sv, {{"player_uuid"_sv, "BLOB"_sv, 1, 1}, {"model_id"_sv, "TEXT"_sv, 1, 2},
        {"selected"_sv, "INTEGER"_sv, 1, 0}}, false, true);
    CheckTable(db, "texture_preference"_sv, {{"player_uuid"_sv, "BLOB"_sv, 1, 1}, {"model_id"_sv, "TEXT"_sv, 1, 2},
        {"texture"_sv, "TEXT"_sv, 1, 0}}, false, true);
    CheckTable(db, "roaming_scope"_sv, {{"id"_sv, "INTEGER"_sv, 0, 1},
        {"player_uuid"_sv, "BLOB"_sv, 1, 0}, {"model_id"_sv, "TEXT"_sv, 1, 0}});
    detail::RequireLayout(detail::Scalar(db, "SELECT count(*) FROM pragma_index_list('roaming_scope') i "
        "WHERE i.\"unique\"=1 AND i.partial=0 AND (SELECT group_concat(name,',') FROM "
        "(SELECT name FROM pragma_index_info(i.name) ORDER BY seqno))='player_uuid,model_id'"_sv) == 1,
        "Missing roaming scope identity");
    detail::RequireLayout(detail::Scalar(db, "SELECT count(*) FROM pragma_foreign_key_list('roaming_value') WHERE "
        "\"table\"='roaming_scope' AND \"from\"='scope_id' AND \"to\"='id' AND on_delete='CASCADE'"_sv) == 1,
        "Missing roaming scope reference");
    CheckTable(db, "roaming_value"_sv, {{"scope_id"_sv, "INTEGER"_sv, 1, 1},
        {"name"_sv, "TEXT"_sv, 1, 2}, {"value_bits"_sv, "INTEGER"_sv, 1, 0}}, false, true);
}

constexpr Layout kLayout{
    .file = kPreferencesFile,
    .revision = 3,
    .journal_mode = "wal"_sv,
    .schema = "CREATE TABLE local_selection(player_uuid BLOB PRIMARY KEY CHECK(length(player_uuid)=16),"
            "model_id TEXT NOT NULL,texture TEXT NOT NULL,location TEXT) STRICT, WITHOUT ROWID;"
            "CREATE TABLE favourite(player_uuid BLOB NOT NULL CHECK(length(player_uuid)=16),"
            "model_id TEXT NOT NULL,selected INTEGER NOT NULL CHECK(selected IN(0,1)),"
            "PRIMARY KEY(player_uuid,model_id)) STRICT, WITHOUT ROWID;"
            "CREATE TABLE texture_preference(player_uuid BLOB NOT NULL CHECK(length(player_uuid)=16),"
            "model_id TEXT NOT NULL,texture TEXT NOT NULL CHECK(length(CAST(texture AS BLOB)) BETWEEN 1 AND 256),"
            "PRIMARY KEY(player_uuid,model_id)) STRICT, WITHOUT ROWID;"
            "CREATE TABLE roaming_scope(id INTEGER PRIMARY KEY,player_uuid BLOB NOT NULL CHECK(length(player_uuid)=16),"
            "model_id TEXT NOT NULL,UNIQUE(player_uuid,model_id)) STRICT;"
            "CREATE TABLE roaming_value(scope_id INTEGER NOT NULL REFERENCES roaming_scope(id) ON DELETE CASCADE,"
            "name TEXT NOT NULL CHECK(length(CAST(name AS BLOB)) BETWEEN 1 AND 32),"
            "value_bits INTEGER NOT NULL CHECK(value_bits BETWEEN 0 AND 4294967295 AND (value_bits & 2139095040)!=2139095040),"
            "PRIMARY KEY(scope_id,name)) STRICT, WITHOUT ROWID;"_sv,
    .validate_tables = CheckPreferencesTable,
    .failure_log = FailureLog::kDebug,
};

void BindPlayer(SQLite::Statement& query, std::string_view uuid, int position = 1) {
    if (uuid.size() != 16) throw std::invalid_argument("Invalid player UUID");
    BindBlob(query, position, uuid);
}

void BindScope(SQLite::Statement& query, std::string_view uuid, std::string_view model, int position = 1) {
    BindPlayer(query, uuid, position);
    CheckKey(model);
    BindText(query, position + 1, model);
}

PlayerFact FavouriteRow(SQLite::Statement& query) {
    const auto selected = query.getColumn(1);
    if (!selected.isInteger() || (selected.getInt64() != 0 && selected.getInt64() != 1))
        throw SQLite::Exception("Invalid favourite value", SQLITE_CORRUPT);
    return {.identity = Text(query, 0), .selected = selected.getInt64() == 1};
}

Values<PlayerFact> Favourite(Connection& connection, std::string_view player, std::string_view model) {
    auto& query = connection.Query("SELECT model_id,selected FROM favourite WHERE player_uuid=? AND model_id=?"_sv);
    BindScope(query, player, model);
    if (!query.executeStep()) return {.result = Success(Outcome::kMissing)};
    return {.result = Success(Outcome::kFound), .values = {FavouriteRow(query)}};
}

std::string TextureRow(SQLite::Statement& query) {
    auto texture = Text(query, 0);
    if (texture.empty() || texture.size() > 256)
        throw SQLite::Exception("Invalid preferred texture", SQLITE_CORRUPT);
    return texture;
}

Values<PlayerFact> Texture(Connection& connection, std::string_view player, std::string_view model) {
    auto& query = connection.Query("SELECT texture FROM texture_preference WHERE player_uuid=? AND model_id=?"_sv);
    BindScope(query, player, model);
    if (!query.executeStep()) return {.result = Success(Outcome::kMissing)};
    return {.result = Success(Outcome::kFound), .values = {{std::string(model), TextureRow(query)}}};
}

PlayerFact SelectionRow(SQLite::Statement& query) {
    PlayerFact row{Text(query, 0), Text(query, 1)};
    const auto location = query.getColumn(2);
    if (!location.isNull()) {
        // A catalog address can exceed the 4 KiB business-key limit and never participates in a key.
        if (!location.isText() || location.getBytes() <= 0 || location.getBytes() > kMaximumSelectionLocationBytes)
            throw SQLite::Exception("Invalid selection location", SQLITE_CORRUPT);
        row.location = detail::Utf8Text(query, 2);
    }
    if (row.identity.empty() || row.location.find('\0') != std::string::npos)
        throw SQLite::Exception("Invalid selection text", SQLITE_CORRUPT);
    return row;
}

Values<PlayerFact> Selection(Connection& connection, std::string_view player) {
    auto& query = connection.Query("SELECT model_id,texture,location FROM local_selection WHERE player_uuid=?"_sv);
    BindPlayer(query, player);
    if (!query.executeStep()) return {.result = Success(Outcome::kMissing)};
    return {.result = Success(Outcome::kFound), .values = {SelectionRow(query)}};
}

void CheckBatch(const PreferenceBatch& batch) {
    const auto count = batch.selections.size() + batch.textures.size() + batch.favourites.size() + batch.roaming.size();
    if (!count || count > kMaximumRows) throw std::invalid_argument("Invalid preference batch size");
}

// The preflight supplies Java's domain parsers. Check the SQLite representation again under the
// write lock so a concurrent writer cannot slip malformed bytes past the preflight.
void Inspect(Connection& db, const PreferenceBatch& batch, const CancellationState& cancelled,
    absl::FunctionRef<void(PlayerFact)> accept) {
    db.Batches(batch.selections.size(), "SELECT model_id,texture,location FROM local_selection WHERE player_uuid IN ("_sv,
        "?"_sv, ")"_sv, cancelled, [&](SQLite::Statement& query, std::size_t offset, std::size_t count) {
            int position = 1;
            for (const auto& row : std::span(batch.selections).subspan(offset, count))
                BindPlayer(query, row.player, position++);
            while (query.executeStep()) accept(SelectionRow(query));
        });
    db.Batches(batch.textures.size(), "SELECT texture FROM texture_preference WHERE (player_uuid,model_id) IN (VALUES "_sv,
        "(?,?)"_sv, ")"_sv, cancelled, [&](SQLite::Statement& query, std::size_t offset, std::size_t count) {
            int position = 1;
            for (const auto& row : std::span(batch.textures).subspan(offset, count)) {
                BindScope(query, row.player, row.value.identity, position);
                position += 2;
            }
            while (query.executeStep()) accept({.texture = TextureRow(query)});
        });
}

void WriteFacts(Connection& db, const PreferenceBatch& batch, const CancellationState& cancelled) {
    Inspect(db, batch, cancelled, [](PlayerFact) {});
    db.Batches(batch.favourites.size(), "SELECT model_id,selected FROM favourite WHERE (player_uuid,model_id) IN (VALUES "_sv,
        "(?,?)"_sv, ")"_sv, cancelled, [&](SQLite::Statement& query, std::size_t offset, std::size_t count) {
            int position = 1;
            for (const auto& row : std::span(batch.favourites).subspan(offset, count)) {
                BindScope(query, row.player, row.value.identity, position);
                position += 2;
            }
            while (query.executeStep()) FavouriteRow(query);
        });
    db.Batches(batch.selections.size(), "INSERT INTO local_selection(player_uuid,model_id,texture,location) VALUES"_sv,
        "(?,?,?,?)"_sv, " ON CONFLICT(player_uuid) DO UPDATE SET model_id=excluded.model_id,texture=excluded.texture,"
        "location=excluded.location"_sv, cancelled, [&](SQLite::Statement& query, std::size_t offset, std::size_t count) {
            int position = 1;
            for (const auto& [player, value] : std::span(batch.selections).subspan(offset, count)) {
                BindScope(query, player, value.identity, position);
                BindText(query, position + 2, value.texture);
                if (value.location.empty()) query.bind(position + 3);
                else BindText(query, position + 3, value.location);
                position += 4;
            }
            RequireWrites(query, count);
        });
    db.Batches(batch.textures.size(), "INSERT INTO texture_preference(player_uuid,model_id,texture) VALUES"_sv,
        "(?,?,?)"_sv, " ON CONFLICT(player_uuid,model_id) DO UPDATE SET texture=excluded.texture"_sv, cancelled,
        [&](SQLite::Statement& query, std::size_t offset, std::size_t count) {
            int position = 1;
            for (const auto& [player, value] : std::span(batch.textures).subspan(offset, count)) {
                BindScope(query, player, value.identity, position);
                BindText(query, position + 2, value.texture);
                position += 3;
            }
            RequireWrites(query, count);
        });
    db.Batches(batch.favourites.size(), "INSERT INTO favourite(player_uuid,model_id,selected) VALUES"_sv,
        "(?,?,?)"_sv, " ON CONFLICT(player_uuid,model_id) DO UPDATE SET selected=excluded.selected"_sv, cancelled,
        [&](SQLite::Statement& query, std::size_t offset, std::size_t count) {
            int position = 1;
            for (const auto& [player, value] : std::span(batch.favourites).subspan(offset, count)) {
                BindScope(query, player, value.identity, position);
                query.bind(position + 2, value.selected ? 1 : 0);
                position += 3;
            }
            RequireWrites(query, count);
        });
}

}  // namespace

class PlayerData::Impl { public: std::unique_ptr<Connection> connection; };
YSM_PIMPL_DEFINITION(PlayerData)
PlayerData::PlayerData() = default;
PlayerData::~PlayerData() = default;
std::pair<std::unique_ptr<PlayerData>, Result> PlayerData::Open(
    const std::filesystem::path& root, const CancellationState& cancelled, SchemaCommitted schema_committed) {
    auto owner = std::unique_ptr<PlayerData>(new PlayerData());
    auto [connection, result] = OpenState(root, kLayout, cancelled, schema_committed);
    if (!connection) return {nullptr, result};
    owner->Pimpl().connection = std::move(connection);
    return {std::move(owner), result};
}
Values<PlayerFact> PlayerData::ReadSelection(std::string_view player, const CancellationState& cancelled) {
    return Pimpl().connection->Run(cancelled, [&](Connection& db) {
        return Selection(db, player);
    }, kLayout.failure_log);
}

Values<PlayerFact> PlayerData::PutSelection(std::string_view player, std::string_view model,
    std::string_view texture, std::string_view location, const CancellationState& cancelled) {
    return Pimpl().connection->Run(cancelled, [&](Connection& db) {
        PreferenceBatch batch;
        batch.selections.push_back({std::string(player), {std::string(model), std::string(texture), std::string(location)}});
        db.BeginWrite();
        WriteFacts(db, batch, cancelled);
        auto result = Selection(db, player);
        db.CommitWrite();
        result.result = Success();
        return result;
    }, kLayout.failure_log);
}

Values<PlayerFact> PlayerData::ReadTexture(std::string_view player, std::string_view model,
    const CancellationState& cancelled) {
    return Pimpl().connection->Run(cancelled, [&](Connection& db) {
        return Texture(db, player, model);
    }, kLayout.failure_log);
}

Values<PlayerFact> PlayerData::PutTexture(std::string_view player, std::string_view model,
    std::string_view texture, const CancellationState& cancelled) {
    return Pimpl().connection->Run(cancelled, [&](Connection& db) {
        PreferenceBatch batch;
        batch.textures.push_back({std::string(player), {std::string(model), std::string(texture)}});
        db.BeginWrite();
        WriteFacts(db, batch, cancelled);
        auto result = Texture(db, player, model);
        db.CommitWrite();
        result.result = Success();
        return result;
    }, kLayout.failure_log);
}

Values<PlayerFact> PlayerData::ReadFavourite(std::string_view player, std::string_view model,
    const CancellationState& cancelled) {
    return Pimpl().connection->Run(cancelled, [&](Connection& db) {
        return Favourite(db, player, model);
    }, kLayout.failure_log);
}

Values<PlayerFact> PlayerData::PutFavourite(std::string_view player, std::string_view model,
    bool selected, const CancellationState& cancelled) {
    return Pimpl().connection->Run(cancelled, [&](Connection& db) {
        PreferenceBatch batch;
        batch.favourites.push_back({std::string(player), {.identity = std::string(model), .selected = selected}});
        db.BeginWrite();
        WriteFacts(db, batch, cancelled);
        auto result = Favourite(db, player, model);
        db.CommitWrite();
        result.result = Success();
        return result;
    }, kLayout.failure_log);
}

Values<PlayerFact> PlayerData::PageFavourites(std::string_view player, std::string_view after,
    const CancellationState& cancelled) {
    return Pimpl().connection->Run(cancelled, [&](Connection& db) {
        auto& query = db.Query("SELECT model_id,selected FROM favourite WHERE player_uuid=? AND model_id>? "
            "ORDER BY model_id LIMIT 64"_sv);
        BindScope(query, player, after);
        Values<PlayerFact> result{.result = Success(Outcome::kFound)};
        while (query.executeStep()) result.values.push_back(FavouriteRow(query));
        return result;
    }, kLayout.failure_log);
}

namespace {

std::pair<std::string, float> ReadField(SQLite::Statement& query) {
    auto name = Text(query, 0);
    const auto bits = query.getColumn(1);
    const auto raw = bits.getInt64();
    if (name.empty() || name.size() > 32 || !bits.isInteger() ||
        raw < 0 || raw > UINT32_MAX || (raw & 0x7f800000) == 0x7f800000)
        throw SQLite::Exception("Invalid roaming field", SQLITE_CORRUPT);
    return {std::move(name), std::bit_cast<float>(static_cast<std::uint32_t>(raw))};
}

// One statement holds a consistent SQLite snapshot even if another process clears this scope.
Values<RoamingFields> ReadFields(Connection& connection, std::string_view uuid, std::string_view model) {
    auto& query = connection.Query("SELECT v.name,v.value_bits FROM roaming_scope s "
        "LEFT JOIN roaming_value v ON v.scope_id=s.id WHERE s.player_uuid=? AND s.model_id=? ORDER BY v.name"_sv);
    BindScope(query, uuid, model);
    if (!query.executeStep()) return {.result = Success(Outcome::kMissing)};
    RoamingFields fields;
    if (!query.getColumn(0).isNull()) {
        do {
            auto [name, value] = ReadField(query);
            fields.names.push_back(std::move(name));
            fields.values.push_back(value);
        } while (query.executeStep());
    }
    Values<RoamingFields> result{.result = Success(Outcome::kFound)};
    result.values.push_back(std::move(fields));
    return result;
}

struct ScopeFields {
    std::int64_t id;
    const RoamingFields& fields;
};

void RemoveFields(Connection& db, std::span<const ScopeFields> scopes, bool clear, const CancellationState& cancelled) {
    if (scopes.empty()) return;
    const auto bind = [&](SQLite::Statement& query, std::size_t offset, std::size_t count) {
        int position = 1;
        for (const auto& scope : scopes.subspan(offset, count)) query.bind(position++, scope.id);
    };
    // Stream old fields under the write lock. DELETE RETURNING would buffer an unbounded snapshot
    // and could not distinguish an ignored deletion from a field that was never present.
    std::int64_t remaining = 0;
    db.Batches(scopes.size(), clear ? "SELECT count(*) FROM roaming_value WHERE scope_id IN ("_sv
                                    : "SELECT name,value_bits FROM roaming_value WHERE scope_id IN ("_sv,
        "?"_sv, ")"_sv, cancelled, [&](SQLite::Statement& query, std::size_t offset, std::size_t count) {
            bind(query, offset, count);
            while (query.executeStep()) {
                if (clear) {
                    // Explicit clear may discard unreadable fields.
                    remaining += query.getColumn(0).getInt64();
                } else {
                    ReadField(query);
                    ++remaining;
                }
            }
        });
    if (!remaining) return;
    db.Batches(scopes.size(), "DELETE FROM roaming_value WHERE scope_id IN ("_sv, "?"_sv, ")"_sv, cancelled,
        [&](SQLite::Statement& query, std::size_t offset, std::size_t count) {
            bind(query, offset, count);
            remaining -= query.exec();
        });
    if (remaining != 0) throw SQLite::Exception("Incomplete roaming deletion", SQLITE_CORRUPT);
}

void WriteFields(Connection& db, std::span<const ScopeFields> scopes, bool patch, const CancellationState& cancelled) {
    std::size_t total = 0;
    for (const auto& scope : scopes) total += scope.fields.names.size();
    // Bind each name and value directly from the source spans, including across SQL slice boundaries.
    std::size_t index = 0;
    const bool shared = scopes.size() == 1;
    db.Batches(total, "INSERT INTO roaming_value(scope_id,name,value_bits) VALUES"_sv,
        shared ? "(?1,?,?)"_sv : "(?,?,?)"_sv,
        patch ? " ON CONFLICT(scope_id,name) DO UPDATE SET value_bits=excluded.value_bits"_sv : ""_sv, cancelled,
        [&](SQLite::Statement& query, std::size_t, std::size_t count) {
            int position = 1;
            if (shared) query.bind(position++, scopes.front().id);
            for (std::size_t i = 0; i < count; ++i) {
                while (index == scopes.front().fields.names.size()) {
                    index = 0;
                    scopes = scopes.subspan(1);
                }
                const auto& [id, fields] = scopes.front();
                const auto& name = fields.names[index];
                const auto bits = std::bit_cast<std::uint32_t>(fields.values[index++]);
                if (name.empty() || name.size() > 32 || name.find('\0') != std::string::npos ||
                    !simdutf::validate_utf8(name.data(), name.size()) || (bits & 0x7f800000) == 0x7f800000)
                    throw SQLite::Exception("Invalid roaming update", SQLITE_CORRUPT);
                if (!shared) query.bind(position++, id);
                BindText(query, position++, name);
                query.bind(position++, static_cast<std::int64_t>(bits));
            }
            RequireWrites(query, count);
        });
}

void WriteScopes(Connection& db, std::span<const RoamingUpdate> rows, const CancellationState& cancelled) {
    if (rows.empty()) return;
    for (const auto& row : rows)
        if (row.model.empty() || (row.mode != RoamingWrite::kPatch && row.mode != RoamingWrite::kReplace) ||
            row.fields.names.size() != row.fields.values.size())
            throw std::invalid_argument("Invalid roaming batch");

    absl::flat_hash_set<std::int64_t> seen;
    std::vector<ScopeFields> replacements;
    std::vector<ScopeFields> patches;
    // A stable ordinal maps the database's join order back to each payload. A scope with zero fields
    // must still be created, because its presence alone suppresses donor inheritance.
    db.Batches(rows.size(), "INSERT INTO roaming_scope(player_uuid,model_id) VALUES"_sv, "(?,?)"_sv,
        " ON CONFLICT(player_uuid,model_id) DO NOTHING"_sv, cancelled,
        [&](SQLite::Statement& query, std::size_t offset, std::size_t count) {
            int position = 1;
            for (const auto& row : rows.subspan(offset, count)) {
                BindScope(query, row.player, row.model, position);
                position += 2;
            }
            query.exec();
        });
    db.Batches(rows.size(), "WITH requested(i,player_uuid,model_id) AS (VALUES "_sv, "(?,?,?)"_sv,
        ") SELECT i,id FROM requested JOIN roaming_scope USING(player_uuid,model_id)"_sv, cancelled,
        [&](SQLite::Statement& query, std::size_t offset, std::size_t count) {
            int position = 1;
            for (auto i = offset; i < offset + count; ++i) {
                query.bind(position++, static_cast<int>(i));
                BindScope(query, rows[i].player, rows[i].model, position);
                position += 2;
            }
            while (query.executeStep()) {
                const auto& row = rows[query.getColumn(0).getInt()];
                auto& group = row.mode == RoamingWrite::kPatch ? patches : replacements;
                // Grouping by write mode is valid only for distinct scopes.
                const auto id = query.getColumn(1).getInt64();
                if (!seen.insert(id).second) throw std::invalid_argument("Duplicate roaming scope in segment");
                group.push_back({id, row.fields});
            }
        });
    if (patches.size() + replacements.size() != rows.size())
        throw SQLite::Exception("Missing roaming scope", SQLITE_CORRUPT);

    RemoveFields(db, replacements, false, cancelled);
    WriteFields(db, replacements, false, cancelled);
    WriteFields(db, patches, true, cancelled);
}

}  // namespace

Values<PlayerFact> PlayerData::InspectPreferences(const PreferenceBatch& keys, const CancellationState& cancelled) {
    return Pimpl().connection->Run(cancelled, [&](Connection& db) {
        CheckBatch(keys);
        Values<PlayerFact> previous{.result = Success(Outcome::kFound)};
        Inspect(db, keys, cancelled, [&](PlayerFact value) { previous.values.push_back(std::move(value)); });
        return previous;
    }, kLayout.failure_log);
}

Result PlayerData::WritePreferences(PreferenceBatch batch, const CancellationState& cancelled) {
    // The frequent one-scope patch needs only a primary-key lookup before the field UPSERT.
    if (batch.roaming.size() == 1 && batch.selections.empty() && batch.textures.empty() && batch.favourites.empty()) {
        auto& row = batch.roaming.front();
        if (row.mode == RoamingWrite::kPatch || row.mode == RoamingWrite::kReplace)
            return WriteRoaming(row.player, row.model, row.mode, std::move(row.fields), cancelled).result;
    }
    return Pimpl().connection->Run(cancelled, [&](Connection& db) {
        CheckBatch(batch);
        db.BeginWrite();
        WriteFacts(db, batch, cancelled);
        WriteScopes(db, batch.roaming, cancelled);
        db.CommitWrite();
        return Success();
    }, kLayout.failure_log);
}

Values<RoamingFields> PlayerData::ReadRoaming(std::string_view uuid, std::string_view model,
    const CancellationState& cancelled) {
    return Pimpl().connection->Run(cancelled, [&](Connection& connection) {
        return ReadFields(connection, uuid, model);
    }, kLayout.failure_log);
}

Values<std::string> PlayerData::PageRoaming(std::string_view uuid, std::string_view after, std::string_view before,
    const CancellationState& cancelled) {
    return Pimpl().connection->Run(cancelled, [&](Connection& connection) {
        auto& query = connection.Query("SELECT model_id FROM roaming_scope WHERE player_uuid=? "
            "AND model_id>? AND model_id<? ORDER BY model_id LIMIT 64"_sv);
        BindScope(query, uuid, after);
        CheckKey(before);
        BindText(query, 3, before);
        Values<std::string> page{.result = Success(Outcome::kFound)};
        while (query.executeStep()) page.values.push_back(Text(query, 0));
        return page;
    }, kLayout.failure_log);
}

Values<RoamingFields> PlayerData::WriteRoaming(std::string_view uuid, std::string_view model,
    RoamingWrite mode, RoamingFields fields, const CancellationState& cancelled) {
    return Pimpl().connection->Run(cancelled, [&](Connection& connection) -> Values<RoamingFields> {
        if (model.empty() || mode < RoamingWrite::kPatch || mode > RoamingWrite::kFill ||
            fields.names.size() != fields.values.size() || (mode == RoamingWrite::kClear && !fields.names.empty()))
            throw std::invalid_argument("Invalid roaming update");
        connection.BeginWrite();
        auto& lookup = connection.Query("SELECT id FROM roaming_scope WHERE player_uuid=? AND model_id=?"_sv);
        BindScope(lookup, uuid, model);
        const bool exists = lookup.executeStep();
        if (exists && mode == RoamingWrite::kFill) {
            auto previous = ReadFields(connection, uuid, model);
            connection.CommitWrite();
            previous.result = Success();
            return previous;
        }
        if (!exists) {
            auto& insert = connection.Query("INSERT INTO roaming_scope(player_uuid,model_id) VALUES(?,?)"_sv);
            BindScope(insert, uuid, model);
            insert.exec();
            lookup.reset();
            if (!lookup.executeStep()) throw SQLite::Exception("Missing new roaming scope", SQLITE_CORRUPT);
        }
        const auto scope = lookup.getColumn(0).getInt64();
        lookup.reset();
        const ScopeFields row{scope, fields};
        if (exists && (mode == RoamingWrite::kClear || mode == RoamingWrite::kReplace))
            RemoveFields(connection, std::span(&row, 1), mode == RoamingWrite::kClear, cancelled);
        WriteFields(connection, std::span(&row, 1), mode == RoamingWrite::kPatch, cancelled);
        Values<RoamingFields> result{.result = Success()};
        if (mode == RoamingWrite::kFill) result.values.push_back(std::move(fields));
        connection.CommitWrite();
        return result;
    }, kLayout.failure_log);
}

}  // namespace ysm::storage
