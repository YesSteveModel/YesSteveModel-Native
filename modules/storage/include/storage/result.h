#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include <absl/functional/function_ref.h>

#include <proto/storage/storage.proto.enums.h>

namespace ysm::storage {

using Outcome = proto::storage::StorageOutcome;
using Failure = proto::storage::StorageFailure;
using TransactionPhase = proto::storage::TransactionPhase;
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
constexpr std::size_t kMaximumRows = 64;

}  // namespace ysm::storage
