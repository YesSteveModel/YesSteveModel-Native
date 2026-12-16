#pragma once

#include <chrono>
#include <concepts>
#include <exception>
#include <filesystem>
#include <functional>
#include <initializer_list>
#include <memory>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include <absl/container/flat_hash_map.h>
#include <SQLiteCpp/SQLiteCpp.h>

#include <c_string_view.h>
#include <cancellation.h>
#include <storage/result.h>
#include <storage/database_file.h>

namespace ysm::storage::detail {

enum class FailureLog { kWarning, kDebug };

struct Layout {
    DatabaseFile file;
    int revision;
    std::string_view journal_mode;
    std::string_view schema;
    void (*validate_tables)(SQLite::Database&) = nullptr;
    FailureLog failure_log = FailureLog::kWarning;
};

Result Success(Outcome outcome = Outcome::kCommitted);
Result Error(Failure failure, std::string_view diagnostic, int code = 0,
    FailureLog failure_log = FailureLog::kWarning);

struct Wait {
    explicit Wait(const CancellationState* token = nullptr);

    const CancellationState* token;
    std::chrono::steady_clock::time_point deadline;
    bool stop() const { return token && token->IsRequested(); }

    static int Busy(void* context, int);
    static int Progress(void* context);
};

Result Exception(const SQLite::Exception& exception, const Wait* wait = nullptr,
    FailureLog failure_log = FailureLog::kWarning);

class Hooks {
public:
    Hooks(SQLite::Database& db, Wait& wait);
    ~Hooks();
private:
    SQLite::Database& db_;
};

void CheckKey(std::string_view key);
std::filesystem::path NativePath(const std::filesystem::path& path);
void CheckLocation(const std::filesystem::path& path, bool may_create, bool scoped = false);
std::string Utf8Text(SQLite::Statement& query, int column);
std::string Text(SQLite::Statement& query, int column);
std::int64_t EventTime(SQLite::Statement& query, int column);
void BindText(SQLite::Statement& query, int position, std::string_view text);
void BindBlob(SQLite::Statement& query, int position, std::string_view value);
int Scalar(SQLite::Database& db, std::string_view sql);
void RequireWrites(SQLite::Statement& query, std::size_t count);

struct Column {
    std::string_view name;
    std::string_view type;
    int not_null;
    int primary_key;
};

void RequireLayout(bool valid, std::string_view diagnostic);
void CheckTable(SQLite::Database& db, std::string_view table, std::initializer_list<Column> columns,
    bool exact = false, bool without_rowid = false);

std::unique_ptr<SQLite::Database> OpenConnection(const std::filesystem::path& path,
    const Layout& layout, Wait& wait, SchemaCommitted schema_committed,
    bool read_only = false, bool existing_only = false);

template <typename T>
T Failed(Result failure) {
    if constexpr (std::same_as<T, Result>) return failure;
    else return {.result = failure};
}
template <typename T>
Result& Header(T& result) {
    if constexpr (std::same_as<T, Result>) return result;
    else return result.result;
}

class Connection {
public:
    Connection(std::unique_ptr<SQLite::Database> db, std::filesystem::path path, bool scoped);
    SQLite::Statement& Query(std::string_view sql);
    // SQL fragments are fixed program text. The caller binds each slice and owns the transaction.
    void Batches(std::size_t rows, std::string_view prefix, std::string_view tuple, std::string_view suffix,
        const CancellationState& cancelled,
        absl::FunctionRef<void(SQLite::Statement&, std::size_t offset, std::size_t count)> execute);
    void Exec(std::string_view sql);
    void BeginWrite();
    void CommitWrite();
    void Write(SQLite::Statement& statement);
    bool WriteReturningOne(SQLite::Statement& statement, std::string_view multiple_rows);

    template <typename Function>
    auto Run(const CancellationState& cancelled, Function&& function,
        FailureLog failure_log = FailureLog::kWarning) {
        using T = std::invoke_result_t<Function, Connection&>;
        if (!db_) return Failed<T>(Error(Failure::kClosed, "Business object is no longer reusable"_sv, 0, failure_log));
        if (cancelled.IsRequested()) return Failed<T>(Error(Failure::kCancelled, "Operation cancelled"_sv, 0, failure_log));
        Wait wait{&cancelled};
        T output;
        bool location_valid = true;
        {
            Hooks hooks(*db_, wait);
            try {
                CheckLocation(path_, false, scoped_);
                output = function(*this);
            } catch (const SQLite::Exception& exception) {
                output = Failed<T>(Exception(exception, &wait, failure_log));
            } catch (const std::filesystem::filesystem_error& exception) {
                location_valid = false;
                output = Failed<T>(Error(Failure::kAccessIo, exception.what(), 0, failure_log));
            } catch (const std::exception& exception) {
                output = Failed<T>(Error(Failure::kInternal, exception.what(), 0, failure_log));
            }
        }
        const auto [clean, transaction] = Clean(failure_log);
        if (!clean || !location_valid) {
            if (!clean) {
                output = Failed<T>(Error(Failure::kInternal, "Business object could not recover execution state"_sv, 0,
                    failure_log));
            }
            statements_.clear();
            db_.reset();
        }
        Header(output).transaction = transaction;
        return output;
    }
private:
    enum class WriteState { kNone, kActive, kCommitting, kImplicit, kCommitted };
    std::pair<bool, TransactionPhase> Clean(FailureLog failure_log);

    std::unique_ptr<SQLite::Database> db_;
    std::filesystem::path path_;
    bool scoped_;
    absl::flat_hash_map<std::string_view, std::unique_ptr<SQLite::Statement>> statements_;
    std::vector<std::reference_wrapper<SQLite::Statement>> used_;
    WriteState write_state_ = WriteState::kNone;
};

std::pair<std::unique_ptr<Connection>, Result> OpenState(
    const std::filesystem::path& root, const Layout& layout, const CancellationState& cancelled,
    SchemaCommitted schema_committed,
    bool read_only = false, bool existing_only = false);

}  // namespace ysm::storage::detail
