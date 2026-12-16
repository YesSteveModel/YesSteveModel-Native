#include "wire.h"

#include <java/entry.h>
#include <bit>

namespace ysm::lib::storage_bridge {
namespace pref = ysm::proto::storage;

namespace {

// SQLite stores UUIDs in network byte order, including the sign bits of both Java longs.
std::array<char, 16> PlayerUuid(std::uint64_t high, std::uint64_t low) {
    std::array words{high, low};
    if constexpr (std::endian::native == std::endian::little) {
        for (auto& word : words) word = std::byteswap(word);
    }
    return std::bit_cast<std::array<char, 16>>(words);
}

storage::RoamingFields ReadFields(pref::RoamingFields patch) {
    storage::RoamingFields fields;
    fields.names = std::move(patch.names);
    fields.values.reserve(patch.value_bits.size());
    for (auto bits : patch.value_bits) fields.values.push_back(std::bit_cast<float>(bits));
    return fields;
}

std::vector<storage::PlayerUpdate> ReadFacts(std::vector<pref::PlayerPreference> rows) {
    std::vector<storage::PlayerUpdate> updates;
    updates.reserve(rows.size());
    for (auto& [high, low, value] : rows) {
        const auto uuid = PlayerUuid(high, low);
        updates.push_back({std::string(uuid.data(), uuid.size()),
            {std::move(value.model_id), std::move(value.texture), std::move(value.location).value_or(""), value.selected}});
    }
    return updates;
}

storage::PreferenceBatch ReadBatch(pref::PreferenceBatch batch) {
    storage::PreferenceBatch updates{ReadFacts(std::move(batch.selections)), ReadFacts(std::move(batch.textures)),
        ReadFacts(std::move(batch.favourites))};
    updates.roaming.reserve(batch.roaming.size());
    for (auto& row : batch.roaming) {
        const auto uuid = PlayerUuid(row.high, row.low);
        updates.roaming.push_back({std::string(uuid.data(), uuid.size()), std::move(row.model_id), row.mode,
            ReadFields(std::move(row.fields))});
    }
    return updates;
}

}  // namespace

void Fill(Reply& reply, std::vector<storage::PlayerFact> rows) {
    reply.preferences.reserve(rows.size());
    for (auto& value : rows) {
        auto& row = reply.preferences.emplace_back();
        row.model_id = std::move(value.identity);
        row.texture = std::move(value.texture);
        if (!value.location.empty()) row.location = std::move(value.location);
        row.selected = value.selected;
    }
}

void Fill(Reply& reply, std::vector<storage::RoamingFields> rows) {
    reply.roaming.reserve(rows.size());
    for (auto& fields : rows) {
        auto& scope = reply.roaming.emplace_back();
        scope.names = std::move(fields.names);
        scope.value_bits.reserve(fields.values.size());
        for (auto value : fields.values)
            scope.value_bits.push_back(std::bit_cast<iguana::fixed32_t>(value));
    }
}

void Fill(Reply& reply, std::vector<std::string> rows) {
    reply.model_ids = std::move(rows);
}

YSM_JNI_ENTRY("Lcom/elfmcys/ysm/natives/storage/NativePlayerData;nOpen(Ljava/lang/String;JLjava/util/function/IntConsumer;)J", (root, cancelled, schema_committed), jlong{0}) {
    YSM_DECLARE_OR_RETURN(token, java::AcquireOpaquePtr<CancellationState>(cancelled));
    YSM_DECLARE_OR_RETURN(path, PathInput(env, root));
    return Open(env, [&] { return storage::PlayerData::Open(path, *token, SchemaObserver(env, schema_committed)); });
}

YSM_JNI_ENTRY("Lcom/elfmcys/ysm/natives/storage/NativePlayerData;nInspectPreferences(JIJ)Ljava/nio/ByteBuffer;",
    (handle, size, cancelled)) {
    YSM_DECLARE_OR_RETURN(owner, AcquireDatabase<storage::PlayerData>(handle));
    YSM_DECLARE_OR_RETURN(token, java::AcquireOpaquePtr<CancellationState>(cancelled));
    YSM_DECLARE_OR_RETURN(keys, Decode<pref::PreferenceBatch>(*owner.db, size));
    return Complete(env, *owner.db, [&] { return owner->InspectPreferences(ReadBatch(std::move(keys)), *token); });
}

YSM_JNI_ENTRY("Lcom/elfmcys/ysm/natives/storage/NativePlayerData;nWritePreferences(JIJ)Ljava/nio/ByteBuffer;",
    (handle, size, cancelled)) {
    YSM_DECLARE_OR_RETURN(owner, AcquireDatabase<storage::PlayerData>(handle));
    YSM_DECLARE_OR_RETURN(token, java::AcquireOpaquePtr<CancellationState>(cancelled));
    YSM_DECLARE_OR_RETURN(batch, Decode<pref::PreferenceBatch>(*owner.db, size));
    return Complete(env, *owner.db, [&] { return owner->WritePreferences(ReadBatch(std::move(batch)), *token); });
}

YSM_JNI_ENTRY("Lcom/elfmcys/ysm/natives/storage/NativePlayerData;nReadSelection(JJJJ)Ljava/nio/ByteBuffer;",
    (handle, high, low, cancelled)) {
    YSM_DECLARE_OR_RETURN(owner, AcquireDatabase<storage::PlayerData>(handle));
    YSM_DECLARE_OR_RETURN(token, java::AcquireOpaquePtr<CancellationState>(cancelled));
    const auto uuid = PlayerUuid(Id(high), Id(low));
    return Complete(env, *owner.db, [&] { return owner->ReadSelection(std::string_view(uuid.data(), uuid.size()), *token); });
}

YSM_JNI_ENTRY("Lcom/elfmcys/ysm/natives/storage/NativePlayerData;nPutSelection(JJJIJ)Ljava/nio/ByteBuffer;",
    (handle, high, low, size, cancelled)) {
    YSM_DECLARE_OR_RETURN(owner, AcquireDatabase<storage::PlayerData>(handle));
    YSM_DECLARE_OR_RETURN(token, java::AcquireOpaquePtr<CancellationState>(cancelled));
    const auto uuid = PlayerUuid(Id(high), Id(low));
    YSM_DECLARE_OR_RETURN(row, Decode<pref::PreferenceRow>(*owner.db, size));
    return Complete(env, *owner.db, [&] {
        return owner->PutSelection(std::string_view(uuid.data(), uuid.size()), row.model_id, row.texture,
            row.location ? std::string_view(*row.location) : std::string_view{}, *token);
    });
}

YSM_JNI_ENTRY("Lcom/elfmcys/ysm/natives/storage/NativePlayerData;nReadTexture(JJJLjava/lang/String;J)Ljava/nio/ByteBuffer;",
    (handle, high, low, model, cancelled)) {
    YSM_DECLARE_OR_RETURN(owner, AcquireDatabase<storage::PlayerData>(handle));
    YSM_DECLARE_OR_RETURN(token, java::AcquireOpaquePtr<CancellationState>(cancelled));
    const auto uuid = PlayerUuid(Id(high), Id(low));
    YSM_DECLARE_OR_RETURN(model_text, TextInput(env, model));
    return Complete(env, *owner.db, [&] { return owner->ReadTexture(std::string_view(uuid.data(), uuid.size()), model_text, *token); });
}

YSM_JNI_ENTRY("Lcom/elfmcys/ysm/natives/storage/NativePlayerData;nPutTexture(JJJIJ)Ljava/nio/ByteBuffer;",
    (handle, high, low, size, cancelled)) {
    YSM_DECLARE_OR_RETURN(owner, AcquireDatabase<storage::PlayerData>(handle));
    YSM_DECLARE_OR_RETURN(token, java::AcquireOpaquePtr<CancellationState>(cancelled));
    const auto uuid = PlayerUuid(Id(high), Id(low));
    YSM_DECLARE_OR_RETURN(row, Decode<pref::PreferenceRow>(*owner.db, size));
    return Complete(env, *owner.db, [&] {
        return owner->PutTexture(std::string_view(uuid.data(), uuid.size()), row.model_id, row.texture, *token);
    });
}

YSM_JNI_ENTRY("Lcom/elfmcys/ysm/natives/storage/NativePlayerData;nReadFavourite(JJJLjava/lang/String;J)Ljava/nio/ByteBuffer;",
    (handle, high, low, model, cancelled)) {
    YSM_DECLARE_OR_RETURN(owner, AcquireDatabase<storage::PlayerData>(handle));
    YSM_DECLARE_OR_RETURN(token, java::AcquireOpaquePtr<CancellationState>(cancelled));
    const auto uuid = PlayerUuid(Id(high), Id(low));
    YSM_DECLARE_OR_RETURN(model_text, TextInput(env, model));
    return Complete(env, *owner.db, [&] { return owner->ReadFavourite(std::string_view(uuid.data(), uuid.size()), model_text, *token); });
}

YSM_JNI_ENTRY("Lcom/elfmcys/ysm/natives/storage/NativePlayerData;nPutFavourite(JJJIJ)Ljava/nio/ByteBuffer;",
    (handle, high, low, size, cancelled)) {
    YSM_DECLARE_OR_RETURN(owner, AcquireDatabase<storage::PlayerData>(handle));
    YSM_DECLARE_OR_RETURN(token, java::AcquireOpaquePtr<CancellationState>(cancelled));
    const auto uuid = PlayerUuid(Id(high), Id(low));
    YSM_DECLARE_OR_RETURN(row, Decode<pref::PreferenceRow>(*owner.db, size));
    return Complete(env, *owner.db, [&] {
        return owner->PutFavourite(std::string_view(uuid.data(), uuid.size()), row.model_id, row.selected, *token);
    });
}

YSM_JNI_ENTRY("Lcom/elfmcys/ysm/natives/storage/NativePlayerData;nPageFavourites(JJJLjava/lang/String;J)Ljava/nio/ByteBuffer;",
    (handle, high, low, after, cancelled)) {
    YSM_DECLARE_OR_RETURN(owner, AcquireDatabase<storage::PlayerData>(handle));
    YSM_DECLARE_OR_RETURN(token, java::AcquireOpaquePtr<CancellationState>(cancelled));
    const auto uuid = PlayerUuid(Id(high), Id(low));
    YSM_DECLARE_OR_RETURN(after_text, TextInput(env, after));
    return Complete(env, *owner.db, [&] { return owner->PageFavourites(std::string_view(uuid.data(), uuid.size()), after_text, *token); });
}

YSM_JNI_ENTRY("Lcom/elfmcys/ysm/natives/storage/NativePlayerData;nReadRoaming(JJJLjava/lang/String;J)Ljava/nio/ByteBuffer;",
    (handle, high, low, identity, cancelled)) {
    YSM_DECLARE_OR_RETURN(owner, AcquireDatabase<storage::PlayerData>(handle));
    YSM_DECLARE_OR_RETURN(token, java::AcquireOpaquePtr<CancellationState>(cancelled));
    const auto uuid = PlayerUuid(Id(high), Id(low));
    YSM_DECLARE_OR_RETURN(model, TextInput(env, identity));
    return Complete(env, *owner.db, [&] { return owner->ReadRoaming(std::string_view(uuid.data(), uuid.size()), model, *token); });
}

YSM_JNI_ENTRY("Lcom/elfmcys/ysm/natives/storage/NativePlayerData;nPageRoaming(JJJLjava/lang/String;Ljava/lang/String;J)Ljava/nio/ByteBuffer;",
    (handle, high, low, after, before, cancelled)) {
    YSM_DECLARE_OR_RETURN(owner, AcquireDatabase<storage::PlayerData>(handle));
    YSM_DECLARE_OR_RETURN(token, java::AcquireOpaquePtr<CancellationState>(cancelled));
    const auto uuid = PlayerUuid(Id(high), Id(low));
    YSM_DECLARE_OR_RETURN(key, TextInput(env, after));
    YSM_DECLARE_OR_RETURN(end, TextInput(env, before));
    return Complete(env, *owner.db, [&] {
        return owner->PageRoaming(std::string_view(uuid.data(), uuid.size()), key, end, *token);
    });
}

YSM_JNI_ENTRY("Lcom/elfmcys/ysm/natives/storage/NativePlayerData;nWriteRoaming(JJJLjava/lang/String;IIJ)Ljava/nio/ByteBuffer;",
    (handle, high, low, identity, mode, size, cancelled)) {
    YSM_DECLARE_OR_RETURN(owner, AcquireDatabase<storage::PlayerData>(handle));
    YSM_DECLARE_OR_RETURN(token, java::AcquireOpaquePtr<CancellationState>(cancelled));
    const auto uuid = PlayerUuid(Id(high), Id(low));
    YSM_DECLARE_OR_RETURN(model, TextInput(env, identity));
    YSM_DECLARE_OR_RETURN(patch, Decode<pref::RoamingFields>(*owner.db, size));
    return Complete(env, *owner.db, [&] {
        return owner->WriteRoaming(std::string_view(uuid.data(), uuid.size()), model,
            static_cast<storage::RoamingWrite>(mode), ReadFields(std::move(patch)), *token);
    });
}

}  // namespace ysm::lib::storage_bridge
