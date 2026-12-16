#pragma once

#include <string>
#include <string_view>

#include <proto/storage/storage.proto.enums.h>

namespace ysm::storage {

using proto::storage::DatabaseRole;

struct DatabaseFile {
    constexpr DatabaseFile(std::string_view name, DatabaseRole code, int generation, bool scoped = false)
        : stem(name), role(static_cast<int>(code)), epoch(generation), scoped(scoped) {}

    std::string_view stem;
    int role;  // Persisted in application_id. Keep existing assignments stable.
    int epoch;  // Zero requires an exact revision and omits storage_meta.

    bool scoped;

    [[nodiscard]] std::string Directory() const {
        return std::string(stem) + "-c" + std::to_string(epoch);
    }

    [[nodiscard]] std::string Filename() const {
        if (scoped) return Directory() + "/index.sqlite";
        // Coordination and first-generation stores already have unsuffixed names on disk.
        std::string name(stem);
        if (epoch > 1) name += "-c" + std::to_string(epoch);
        return name + ".sqlite";
    }
};

inline constexpr DatabaseFile kPreferencesFile{"preferences", DatabaseRole::kPlayerData, 4};
inline constexpr DatabaseFile kAdmissionFile{"admission", DatabaseRole::kAdmission, 0};
inline constexpr DatabaseFile kConsumersFile{"consumers", DatabaseRole::kConsumers, 0};
inline constexpr DatabaseFile kCatalogFile{"catalog", DatabaseRole::kCatalog, 1, true};
inline constexpr DatabaseFile kRemoteFile{"remote", DatabaseRole::kRemote, 1, true};
inline constexpr DatabaseFile kBakeFile{"bake", DatabaseRole::kBake, 1, true};

}  // namespace ysm::storage
