#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <cancellation.h>
#include <pimpl.h>
#include <storage/result.h>

namespace ysm::storage {

using RoamingWrite = proto::storage::StorageRoamingWrite;
struct RoamingFields {
    std::vector<std::string> names;
    std::vector<float> values;
};

struct PlayerFact {
    std::string identity;
    std::string texture;
    std::string location;
    bool selected = false;
};

struct PlayerUpdate {
    std::string player;
    PlayerFact value;
};

struct RoamingUpdate {
    std::string player;
    std::string model;
    RoamingWrite mode;
    RoamingFields fields;
};

struct PreferenceBatch {
    std::vector<PlayerUpdate> selections;
    std::vector<PlayerUpdate> textures;
    std::vector<PlayerUpdate> favourites;
    std::vector<RoamingUpdate> roaming;
};

// The Java owner serializes each complete operation and destruction. Results own
// complete values and do not borrow the business object's execution resources.
class PlayerData final {
public:
    static std::pair<std::unique_ptr<PlayerData>, Result> Open(
        const std::filesystem::path& root, const CancellationState& cancelled,
        SchemaCommitted schema_committed = kIgnoreSchemaCommit);
    ~PlayerData();
    // Existing selections and texture-only rows require the Java domain parsers before replacement.
    Values<PlayerFact> InspectPreferences(const PreferenceBatch& keys, const CancellationState& cancelled);
    // One atomic segment of distinct keys. Clear and first fill are separate FIFO barriers.
    Result WritePreferences(PreferenceBatch batch, const CancellationState& cancelled);
    Values<PlayerFact> ReadSelection(std::string_view player, const CancellationState& cancelled);
    Values<PlayerFact> PutSelection(std::string_view player, std::string_view model, std::string_view texture,
        std::string_view location, const CancellationState& cancelled);
    Values<PlayerFact> ReadTexture(std::string_view player, std::string_view model, const CancellationState& cancelled);
    Values<PlayerFact> PutTexture(std::string_view player, std::string_view model, std::string_view texture,
        const CancellationState& cancelled);
    Values<PlayerFact> ReadFavourite(std::string_view player, std::string_view model, const CancellationState& cancelled);
    Values<PlayerFact> PutFavourite(std::string_view player, std::string_view model, bool selected,
        const CancellationState& cancelled);
    Values<PlayerFact> PageFavourites(std::string_view player, std::string_view after, const CancellationState& cancelled);
    // UUIDs are the 16 bytes in network order. A present scope with no fields blocks inheritance.
    Values<RoamingFields> ReadRoaming(std::string_view uuid, std::string_view model,
        const CancellationState& cancelled);
    Values<std::string> PageRoaming(std::string_view uuid, std::string_view after, std::string_view before,
        const CancellationState& cancelled);
    // Only first fill returns a snapshot. Ordinary writes never read back the complete scope.
    Values<RoamingFields> WriteRoaming(std::string_view uuid, std::string_view model,
        RoamingWrite mode, RoamingFields fields, const CancellationState& cancelled);
    PlayerData(const PlayerData&) = delete;
    PlayerData& operator=(const PlayerData&) = delete;
private:
    PlayerData();
    YSM_PIMPL_DECLARE(Impl, sizeof(void*))
};

}  // namespace ysm::storage
