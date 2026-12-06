#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include <absl/functional/function_ref.h>

namespace ysm::storage {

enum class Outcome : std::int32_t {
    kFound, kMissing, kCommitted, kRejected, kFailed, kCancelled
};
enum class Failure : std::int32_t {
    kNone, kResourceBusy, kCapacity, kAccessIo, kIncompatible, kContent,
    kClosed, kCancelled, kInternal
};
enum class TransactionPhase : std::int32_t {
    kNotCommitted, kCommitted, kRolledBack, kUnknown,
};
struct Result {
    Outcome outcome = Outcome::kFailed;
    Failure failure = Failure::kNone;
    TransactionPhase transaction = TransactionPhase::kNotCommitted;

    bool Committed() const { return transaction == TransactionPhase::kCommitted; }
};

// Borrowed for one open. The integer identifies the committed schema's database role.
using SchemaCommitted = absl::FunctionRef<void(int)>;
inline constexpr auto kIgnoreSchemaCommit = [](int) {};

template <typename T>
struct Values {
    Result result;
    std::vector<T> values;
};
constexpr std::size_t kMaximumBytes = 1024 * 1024;
constexpr std::size_t kMaximumRows = 64;

}  // namespace ysm::storage
