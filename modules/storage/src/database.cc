#include "database.h"

#include <algorithm>
#include <bit>
#include <format>
#include <fstream>
#include <limits>
#include <mutex>
#include <stdexcept>
#include <thread>

#include <mimalloc.h>
#include <simdutf.h>
#include <sqlite3.h>

#include <log.h>
#include <scope_guard.h>

#if YSM_WINDOWS
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace ysm::storage::detail {

std::filesystem::path NativePath(const std::filesystem::path& path) {
    auto native_path = path;
#if defined(YSM_WINDOWS)
    auto name = native_path.make_preferred().native();
    if (!name.starts_with(L"\\\\?\\")) {
        name = std::filesystem::absolute(path).lexically_normal().make_preferred().native();
        if (name.starts_with(L"\\\\")) name = L"\\\\?\\UNC\\" + name.substr(2);
        else name = L"\\\\?\\" + name;
        native_path = name;
    }
#else
    native_path = std::filesystem::absolute(path).lexically_normal();
#endif
    return native_path;
}

namespace {

constexpr int kApplicationBase = 0x59534d00;
constexpr auto kBusyBudget = std::chrono::milliseconds(250);

int Initialize() {
    static std::once_flag once;
    static int result = SQLITE_ERROR;
    std::call_once(once, [] {
        sqlite3_mem_methods methods{};
        methods.xMalloc = [](int size) { return mi_malloc(static_cast<std::size_t>(size)); };
        methods.xFree = mi_free;
        methods.xRealloc = [](void* pointer, int size) {
            return mi_realloc(pointer, static_cast<std::size_t>(size));
        };
        methods.xSize = [](void* pointer) {
            return static_cast<int>(std::min(mi_usable_size(pointer),
                static_cast<std::size_t>((std::numeric_limits<int>::max)())));
        };
        methods.xRoundup = [](int size) { return size; };
        methods.xInit = [](void*) { return SQLITE_OK; };
        methods.xShutdown = [](void*) {};
        result = sqlite3_config(SQLITE_CONFIG_MALLOC, &methods);
        if (result == SQLITE_OK) result = sqlite3_initialize();
#if defined(YSM_WINDOWS)
        if (result == SQLITE_OK) {
            auto* vfs = sqlite3_vfs_find("win32-longpath");
            if (!vfs) result = SQLITE_NOTFOUND;
            else result = sqlite3_vfs_register(vfs, 1);
        }
#endif
    });
    return result;
}

std::string PathText(const std::filesystem::path& path) {
    const auto text = path.u8string();
    return {reinterpret_cast<const char*>(text.data()), text.size()};
}

void CheckAllocatorTable(SQLite::Database& db) {
    CheckTable(db, "allocator"_sv, {{"id"_sv, "INTEGER"_sv, 0, 1}, {"next_id"_sv, "INTEGER"_sv, 1, 0}, {"exhausted"_sv, "INTEGER"_sv, 1, 0}});
    RequireLayout(Scalar(db, "SELECT count(*) FROM allocator WHERE id=1 AND exhausted IN(0,1)"_sv) == 1,
        "Missing allocator state"_sv);
}

bool DirectoryPresent(const std::filesystem::path& path) {
#if YSM_WINDOWS
    // symlink_status reports junctions as directories. SQLite must not create an index through one.
    const auto attributes = GetFileAttributesW(path.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES) {
        const auto code = GetLastError();
        if (code == ERROR_FILE_NOT_FOUND || code == ERROR_PATH_NOT_FOUND) return false;
        throw std::filesystem::filesystem_error("Cannot observe storage directory", path,
            std::error_code(static_cast<int>(code), std::system_category()));
    }
    if ((attributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) == FILE_ATTRIBUTE_DIRECTORY)
        return true;
#else
    const auto type = std::filesystem::symlink_status(path).type();
    if (type == std::filesystem::file_type::not_found) return false;
    if (type == std::filesystem::file_type::directory) return true;
#endif
    throw std::filesystem::filesystem_error("Invalid storage directory", path,
        std::make_error_code(std::errc::not_a_directory));
}

void CheckIdentity(SQLite::Database& db, const Layout& layout) {
    const auto application = Scalar(db, "PRAGMA application_id"_sv);
    const auto revision = Scalar(db, "PRAGMA user_version"_sv);
    std::int64_t epoch = 0;
    if (layout.file.epoch != 0 && application == kApplicationBase + layout.file.role) {
        CheckTable(db, "storage_meta"_sv, {{"id"_sv, "INTEGER"_sv, 0, 1}, {"compatibility_epoch"_sv, "INTEGER"_sv, 1, 0}}, true);
        SQLite::Statement metadata(db, "SELECT id,compatibility_epoch FROM storage_meta");
        RequireLayout(metadata.executeStep() && metadata.getColumn(0).isInteger() &&
            metadata.getColumn(0).getInt64() == 1 && metadata.getColumn(1).isInteger(), "Invalid storage metadata"_sv);
        epoch = metadata.getColumn(1).getInt64();
        RequireLayout(!metadata.executeStep(), "Multiple storage metadata rows"_sv);
    }
    YSM_LOG_DEBUG("Storage role={} expected_epoch={} actual_epoch={} current_revision={} actual_revision={}",
        layout.file.role, layout.file.epoch, epoch, layout.revision, revision);
    RequireLayout(application == kApplicationBase + layout.file.role && epoch == layout.file.epoch &&
        (layout.file.epoch == 0 ? revision == layout.revision : revision >= layout.revision),
        std::format("Storage role={} expected_epoch={} actual_epoch={} current_revision={} actual_revision={} "
            "actual_application={} identity or revision mismatch", layout.file.role, layout.file.epoch,
            epoch, layout.revision, revision, application));
    if (layout.file.scoped) CheckAllocatorTable(db);
    if (layout.validate_tables) layout.validate_tables(db);
}

enum class Creation { kExisting, kCreated, kRaced };
Creation ClaimCreation(const std::filesystem::path& path) {
    CheckLocation(path, true);
    if (std::filesystem::exists(path)) return Creation::kExisting;
    // noreplace supplies the creation qualification; an exists check alone
    // cannot authorize initializing a file created by another process.
    std::ofstream created(path, std::ios::binary | std::ios::out | std::ios::noreplace);
    if (created) return Creation::kCreated;
    CheckLocation(path, false);
    return Creation::kRaced;
}

}  // namespace

Result Success(Outcome outcome) {
    return {.outcome = outcome};
}
Result Error(Failure failure, std::string_view diagnostic, int code,
    FailureLog failure_log) {
    if (failure_log == FailureLog::kDebug)
        YSM_LOG_DEBUG("Storage failure={} sqlite_extended={} {}", static_cast<int>(failure), code, diagnostic);
    else
        YSM_LOG(WARNING, "Storage failure={} sqlite_extended={} {}", static_cast<int>(failure), code, diagnostic);
    return {.outcome = failure == Failure::kCancelled ? Outcome::kCancelled : Outcome::kFailed,
        .failure = failure};
}

Wait::Wait(const CancellationState* token)
    : token(token), deadline(std::chrono::steady_clock::now() + kBusyBudget) {}

int Wait::Busy(void* context, int) {
    auto& wait = *static_cast<Wait*>(context);
    if (wait.stop() || std::chrono::steady_clock::now() >= wait.deadline) return 0;
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
    return !wait.stop();
}
int Wait::Progress(void* context) { return static_cast<Wait*>(context)->stop(); }

Result Exception(const SQLite::Exception& exception, const Wait* wait,
    FailureLog failure_log) {
    const auto extended = exception.getExtendedErrorCode();
    const auto code = extended > 0 ? extended : exception.getErrorCode();
    Failure failure;
    switch (code & 0xff) {
        case SQLITE_BUSY: case SQLITE_LOCKED: failure = Failure::kResourceBusy; break;
        case SQLITE_SCHEMA: failure = Failure::kIncompatible; break;
        case SQLITE_CORRUPT: case SQLITE_NOTADB: case SQLITE_FORMAT: failure = Failure::kContent; break;
        case SQLITE_INTERRUPT: failure = Failure::kCancelled; break;
        case SQLITE_PERM: case SQLITE_READONLY: case SQLITE_IOERR: case SQLITE_CANTOPEN: case SQLITE_FULL:
            failure = Failure::kAccessIo; break;
        default: failure = Failure::kInternal;
    }
    if (wait && wait->stop() && (failure == Failure::kResourceBusy || failure == Failure::kCancelled))
        failure = Failure::kCancelled;
    return Error(failure, exception.what(), code, failure_log);
}

Hooks::Hooks(SQLite::Database& db, Wait& wait) : db_(db) {
    sqlite3_busy_handler(db_.getHandle(), Wait::Busy, &wait);
    sqlite3_progress_handler(db_.getHandle(), 1000, Wait::Progress, &wait);
}
Hooks::~Hooks() {
    sqlite3_busy_handler(db_.getHandle(), nullptr, nullptr);
    sqlite3_progress_handler(db_.getHandle(), 0, nullptr, nullptr);
}

void CheckKey(std::string_view key) {
    if (key.size() > 4096 || key.find('\0') != std::string_view::npos)
        throw std::invalid_argument("Invalid business key representation");
}
void CheckLocation(const std::filesystem::path& path, bool may_create, bool scoped) {
    const auto parent = path.parent_path();
    if ((scoped && !DirectoryPresent(parent.parent_path())) || !DirectoryPresent(parent))
        throw std::filesystem::filesystem_error("Storage root is not a real directory", path.parent_path(),
            std::make_error_code(std::errc::not_a_directory));
    const auto target = std::filesystem::symlink_status(path);
    if (target.type() != std::filesystem::file_type::regular &&
        !(may_create && target.type() == std::filesystem::file_type::not_found))
        throw std::filesystem::filesystem_error("Storage target is not a regular file", path,
            std::make_error_code(std::errc::operation_not_permitted));
}
std::string Utf8Text(SQLite::Statement& query, int column) {
    // SQLite TEXT can contain malformed bytes. Reject them before encoding a protobuf string.
    const auto value = query.getColumn(column);
    if (!value.isText()) throw SQLite::Exception("Invalid storage text", SQLITE_CORRUPT);
    auto text = value.getString();
    if (!simdutf::validate_utf8(text.data(), text.size()))
        throw SQLite::Exception("Invalid storage UTF-8", SQLITE_CORRUPT);
    return text;
}
std::string Text(SQLite::Statement& query, int column) {
    if (query.getColumn(column).getBytes() > 4096)
        throw SQLite::Exception("Invalid storage text", SQLITE_CORRUPT);
    auto text = Utf8Text(query, column);
    if (text.find('\0') != std::string::npos)
        throw SQLite::Exception("Storage text contains NUL", SQLITE_CORRUPT);
    return text;
}
std::int64_t EventTime(SQLite::Statement& query, int column) {
    const auto value = query.getColumn(column);
    if (!value.isInteger() || value.getInt64() < 0)
        throw SQLite::Exception("Invalid stored event time", SQLITE_CORRUPT);
    return value.getInt64();
}
void BindText(SQLite::Statement& query, int position, std::string_view text) {
    query.bind(position, std::string(text));
}
void BindBlob(SQLite::Statement& query, int position, std::string_view value) {
    query.bind(position, value.empty() ? "" : value.data(), static_cast<int>(value.size()));
}
int Scalar(SQLite::Database& db, std::string_view sql) { return db.execAndGet(std::string(sql)).getInt(); }

void RequireWrites(SQLite::Statement& query, std::size_t count) {
    // An ignored row must not silently qualify a partial publication as a complete one.
    if (query.exec() != static_cast<int>(count))
        throw SQLite::Exception("Incomplete storage batch", SQLITE_CORRUPT);
}

void RequireLayout(bool valid, std::string_view diagnostic) {
    if (!valid) throw SQLite::Exception(std::string(diagnostic), SQLITE_SCHEMA);
}
void CheckTable(SQLite::Database& db, std::string_view table, std::initializer_list<Column> columns,
    bool exact, bool without_rowid) {
    SQLite::Statement definition(db, "SELECT strict,wr FROM pragma_table_list WHERE schema='main' AND name=? AND type='table'");
    BindText(definition, 1, table);
    RequireLayout(definition.executeStep() && definition.getColumn(0).getInt() == 1 &&
        definition.getColumn(1).getInt() == static_cast<int>(without_rowid), "Missing or incompatible storage table"_sv);
    SQLite::Statement fields(db, "SELECT name,type,\"notnull\",pk,dflt_value,hidden FROM pragma_table_xinfo(?)");
    BindText(fields, 1, table);
    std::size_t found = 0;
    std::size_t total = 0;
    while (fields.executeStep()) {
        ++total;
        const auto name = fields.getColumn(0).getString();
        const auto expected = std::find_if(columns.begin(), columns.end(),
            [&](const Column& column) { return column.name == name; });
        if (expected == columns.end()) {
            RequireLayout(!exact && fields.getColumn(3).getInt() == 0, "Unknown storage key column"_sv);
            continue;
        }
        ++found;
        RequireLayout(fields.getColumn(1).getString() == expected->type &&
            fields.getColumn(2).getInt() == expected->not_null &&
            fields.getColumn(3).getInt() == expected->primary_key && fields.getColumn(5).getInt() == 0 &&
            (!exact || fields.getColumn(4).isNull()), "Incompatible storage column"_sv);
    }
    RequireLayout(found == columns.size() && (!exact || total == columns.size()), "Incomplete storage columns"_sv);
}

std::unique_ptr<SQLite::Database> OpenConnection(const std::filesystem::path& path, const Layout& layout, Wait& wait,
    SchemaCommitted schema_committed, bool read_only, bool existing_only) {
    if (Initialize() != SQLITE_OK) throw std::runtime_error("Private allocator initialization failed");
    const auto native_path = NativePath(path);
    if (read_only || existing_only) CheckLocation(native_path, false);
    const auto creation = read_only || existing_only ? Creation::kExisting : ClaimCreation(native_path);
    auto db = std::make_unique<SQLite::Database>(PathText(native_path),
        (read_only ? SQLite::OPEN_READONLY : SQLite::OPEN_READWRITE) | SQLite::OPEN_NOMUTEX | SQLITE_OPEN_NOFOLLOW);
    sqlite3_extended_result_codes(db->getHandle(), 1);
    sqlite3_limit(db->getHandle(), SQLITE_LIMIT_LENGTH, 4 * 1024 * 1024);
    Hooks hooks(*db, wait);
    db->exec(creation == Creation::kCreated ? "BEGIN IMMEDIATE" : "BEGIN");
    auto rollback = ScopeGuard([&] {
        sqlite3_busy_handler(db->getHandle(), nullptr, nullptr);
        sqlite3_progress_handler(db->getHandle(), 0, nullptr, nullptr);
        sqlite3_exec(db->getHandle(), "ROLLBACK", nullptr, nullptr, nullptr);
    });
    const auto empty = [&] {
        return Scalar(*db, "PRAGMA application_id"_sv) == 0 && Scalar(*db, "PRAGMA user_version"_sv) == 0 &&
            Scalar(*db, "SELECT count(*) FROM sqlite_schema"_sv) == 0;
    };
    bool initialize = empty();
    // Exclusive name creation precedes SQLite's first lock. Drop our snapshot so a racing creator
    // can commit. Only its own handle may initialize the file, even after the busy budget expires.
    while (initialize && creation != Creation::kCreated && !read_only && !existing_only) {
        db->exec("ROLLBACK");
        if (!Wait::Busy(&wait, 0)) {
            if (wait.stop()) throw SQLite::Exception("Storage initialization cancelled", SQLITE_INTERRUPT);
            break;
        }
        db->exec("BEGIN");
        initialize = empty();
    }
    if (initialize) {
        if (creation == Creation::kRaced)
            throw SQLite::Exception("Concurrent storage initialization has not committed", SQLITE_BUSY);
        RequireLayout(creation == Creation::kCreated, "Existing uninitialized storage database"_sv);
        db->exec(std::string(layout.schema));
        if (layout.file.scoped) {
            db->exec("CREATE TABLE allocator(id INTEGER PRIMARY KEY CHECK(id=1),next_id INTEGER NOT NULL,"
                "exhausted INTEGER NOT NULL CHECK(exhausted IN(0,1))) STRICT;"
                "INSERT INTO allocator VALUES(1,1,0);");
        }
        if (layout.file.epoch != 0) {
            db->exec("CREATE TABLE storage_meta(id INTEGER PRIMARY KEY CHECK(id=1),"
                "compatibility_epoch INTEGER NOT NULL CHECK(compatibility_epoch>0)) STRICT");
            db->exec("INSERT INTO storage_meta(id,compatibility_epoch) VALUES(1," + std::to_string(layout.file.epoch) + ")");
        }
        db->exec("PRAGMA application_id=" + std::to_string(kApplicationBase + layout.file.role));
        db->exec("PRAGMA user_version=" + std::to_string(layout.revision));
    } else {
        CheckIdentity(*db, layout);
    }
    if (wait.stop()) throw SQLite::Exception("Storage initialization cancelled", SQLITE_INTERRUPT);
    db->exec("COMMIT");
    rollback.Release();
    if (initialize) {
        const auto before_observer = std::chrono::steady_clock::now();
        try {
            schema_committed(layout.file.role);
        } catch (...) {
            // A diagnostic callback cannot change the outcome of an already committed schema.
        }
        // Synchronous reporting is outside the SQLite busy budget.
        wait.deadline += std::chrono::steady_clock::now() - before_observer;
    }
    const auto expected_mode = layout.journal_mode;
    auto mode = db->execAndGet("PRAGMA journal_mode").getString();
    if (!read_only && mode != expected_mode)
        mode = db->execAndGet(std::string("PRAGMA journal_mode=").append(expected_mode)).getString();
    if (mode != expected_mode) throw SQLite::Exception("Required journal mode unavailable", SQLITE_CANTOPEN);
    if (!read_only) db->exec("PRAGMA synchronous=NORMAL");
    db->exec("PRAGMA foreign_keys=ON");
    db->exec("PRAGMA trusted_schema=OFF");
    return db;
}

Connection::Connection(std::unique_ptr<SQLite::Database> db, std::filesystem::path path, bool scoped)
    : db_(std::move(db)), path_(NativePath(path)), scoped_(scoped) {}

SQLite::Statement& Connection::Query(std::string_view sql) {
    auto found = statements_.find(sql);
    if (found == statements_.end()) {
        auto prepared = std::make_unique<SQLite::Statement>(*db_, std::string(sql));
        // Generated VALUES text is temporary. The statement owns a stable copy even across rehash.
        const std::string_view key = prepared->getQuery();
        found = statements_.emplace(key, std::move(prepared)).first;
    } else {
        found->second->tryReset();
        found->second->clearBindings();
    }
    auto& query = *found->second;
    if (std::ranges::none_of(used_, [&](SQLite::Statement& used) { return &used == &query; }))
        used_.emplace_back(query);
    return query;
}

void Connection::Batches(std::size_t rows, std::string_view prefix, std::string_view tuple, std::string_view suffix,
    const CancellationState& cancelled,
    absl::FunctionRef<void(SQLite::Statement&, std::size_t, std::size_t)> execute) {
    if (rows == 0) return;
    // Repeated ?1 bindings are counted conservatively. Only anonymous parameters and reused ?1 are needed.
    const auto fixed = std::ranges::count(prefix, '?') + std::ranges::count(suffix, '?');
    const auto width = std::ranges::count(tuple, '?');
    const auto available = sqlite3_limit(db_->getHandle(), SQLITE_LIMIT_VARIABLE_NUMBER, -1) - fixed;
    if (width < 1 || available < width) throw SQLite::Exception("Batch exceeds binding limit", SQLITE_TOOBIG);
    const auto limit = std::min<std::size_t>(256, available / width);
    std::string sql;
    std::size_t previous = 0;
    for (std::size_t offset = 0; offset < rows;) {
        if (cancelled.IsRequested()) throw SQLite::Exception("Storage batch cancelled", SQLITE_INTERRUPT);
        // Limit the set of cached statements per operation, including irregular tails.
        const auto remaining = std::min(rows - offset, limit);
        const auto count = remaining <= 4 ? remaining : std::bit_floor(remaining);
        if (count != previous) {
            sql.reserve(prefix.size() + count * (tuple.size() + 1) + suffix.size());
            sql.assign(prefix);
            sql.append(tuple);
            for (std::size_t i = 1; i < count; ++i) sql.append(",").append(tuple);
            sql.append(suffix);
            previous = count;
        }
        execute(Query(sql), offset, count);
        offset += count;
    }
}
void Connection::Exec(std::string_view sql) { Query(sql).exec(); }

void Connection::BeginWrite() {
    Exec("BEGIN IMMEDIATE"_sv);
    write_state_ = WriteState::kActive;
}

void Connection::CommitWrite() {
    auto& commit = Query("COMMIT"_sv);
    write_state_ = WriteState::kCommitting;
    commit.exec();
    write_state_ = WriteState::kCommitted;
}

void Connection::Write(SQLite::Statement& statement) {
    if (write_state_ == WriteState::kActive) {
        statement.exec();
        return;
    }
    write_state_ = WriteState::kImplicit;
    statement.exec();
    write_state_ = WriteState::kCommitted;
}

bool Connection::WriteReturningOne(SQLite::Statement& statement, std::string_view multiple_rows) {
    write_state_ = WriteState::kImplicit;
    const auto found = statement.executeStep();
    if (found && statement.executeStep()) throw SQLite::Exception(std::string(multiple_rows), SQLITE_CORRUPT);
    write_state_ = found ? WriteState::kCommitted : WriteState::kNone;
    return found;
}

std::pair<bool, TransactionPhase> Connection::Clean(FailureLog failure_log) {
    bool clean = true;
    // A small lookup must not clear thousands of bindings on unused batch statements.
    for (SQLite::Statement& statement : used_) {
        statement.tryReset();
        try {
            statement.clearBindings();
        } catch (const SQLite::Exception&) {
            clean = false;
        }
    }
    used_.clear();
    for (auto* statement = sqlite3_next_stmt(db_->getHandle(), nullptr); statement;
         statement = sqlite3_next_stmt(db_->getHandle(), statement)) {
        clean &= !sqlite3_stmt_busy(statement);
    }
    const bool transaction_active = !sqlite3_get_autocommit(db_->getHandle());
    bool rolled_back = false;
    if (transaction_active) {
        Wait recovery;
        Hooks hooks(*db_, recovery);
        const auto code = sqlite3_exec(db_->getHandle(), "ROLLBACK", nullptr, nullptr, nullptr);
        rolled_back = code == SQLITE_OK;
        if (code != SQLITE_OK) Error(Failure::kInternal, "Storage rollback failed"_sv,
            sqlite3_extended_errcode(db_->getHandle()), failure_log);
    }
    auto phase = TransactionPhase::kNotCommitted;
    switch (std::exchange(write_state_, WriteState::kNone)) {
        case WriteState::kNone:
            break;
        case WriteState::kActive:
            // SQLite can roll an explicit transaction back while executing its body.
            phase = !transaction_active || rolled_back ? TransactionPhase::kRolledBack : TransactionPhase::kUnknown;
            break;
        case WriteState::kCommitting:
        case WriteState::kImplicit:
            // Autocommit alone cannot distinguish a failed commit from a rollback.
            phase = rolled_back ? TransactionPhase::kRolledBack : TransactionPhase::kUnknown;
            break;
        case WriteState::kCommitted:
            phase = TransactionPhase::kCommitted;
            break;
    }
    return {clean && sqlite3_get_autocommit(db_->getHandle()), phase};
}

std::pair<std::unique_ptr<Connection>, Result> OpenState(
    const std::filesystem::path& root, const Layout& layout, const CancellationState& cancelled,
    SchemaCommitted schema_committed,
    bool read_only, bool existing_only) {
    const auto path = root / layout.file.Filename();
    const auto failure_log = layout.failure_log;
    Wait wait{&cancelled};
    try {
        if (wait.stop()) return {nullptr, Error(Failure::kCancelled, "Open cancelled"_sv, 0, failure_log)};
        if (layout.file.scoped) {
            const auto parent = NativePath(path).parent_path();
            if (!DirectoryPresent(parent.parent_path()))
                return {nullptr, Error(Failure::kAccessIo, "Missing cache layout root"_sv)};
            if (!DirectoryPresent(parent)) {
                if (read_only || existing_only) return {nullptr, Success(Outcome::kMissing)};
                std::filesystem::create_directory(parent);
            }
        }
        if (read_only || existing_only) {
            std::error_code error;
            const auto status = std::filesystem::symlink_status(NativePath(path), error);
            if (status.type() == std::filesystem::file_type::not_found &&
                (!error || error == std::errc::no_such_file_or_directory)) return {nullptr, Success(Outcome::kMissing)};
            if (error) throw std::filesystem::filesystem_error("Storage observation failed", path, error);
        }
        auto db = OpenConnection(path, layout, wait, schema_committed, read_only, existing_only);
        return {std::make_unique<Connection>(std::move(db), path, layout.file.scoped), Success(Outcome::kFound)};
    } catch (const SQLite::Exception& exception) {
        if (failure_log == FailureLog::kDebug)
            YSM_LOG_DEBUG("Storage role={} stage=open expected_epoch={} current_revision={} {}",
                layout.file.role, layout.file.epoch, layout.revision, exception.what());
        else
            YSM_LOG(WARNING, "Storage role={} stage=open expected_epoch={} current_revision={} {}",
                layout.file.role, layout.file.epoch, layout.revision, exception.what());
        return {nullptr, Exception(exception, &wait, failure_log)};
    } catch (const std::filesystem::filesystem_error& exception) {
        return {nullptr, Error(Failure::kAccessIo, exception.what(), 0, failure_log)};
    } catch (const std::exception& exception) {
        return {nullptr, Error(Failure::kInternal, exception.what(), 0, failure_log)};
    }
}

}  // namespace ysm::storage::detail
