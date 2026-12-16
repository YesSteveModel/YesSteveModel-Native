#include "wire.h"

#include <java/entry.h>
#include <storage/coordinator.h>

namespace ysm::lib::storage_bridge {

YSM_JNI_ENTRY("Lcom/elfmcys/ysm/natives/storage/NativeCoordination;nOpen(Ljava/lang/String;JLjava/util/function/IntConsumer;)J", (scope, cancelled, schema_committed), jlong{0}) {
    YSM_DECLARE_OR_RETURN(token, java::AcquireOpaquePtr<CancellationState>(cancelled));
    YSM_DECLARE_OR_RETURN(path, PathInput(env, scope));
    return Open(env, [&] { return storage::Coordinator::Open(path, *token, SchemaObserver(env, schema_committed)); });
}

YSM_JNI_ENTRY("Lcom/elfmcys/ysm/natives/storage/NativeCoordination;nBeginCleanup(JJ)Ljava/nio/ByteBuffer;", (handle, cancelled)) {
    YSM_DECLARE_OR_RETURN(owner, AcquireDatabase<storage::Coordinator>(handle));
    YSM_DECLARE_OR_RETURN(token, java::AcquireOpaquePtr<CancellationState>(cancelled));
    return Complete(env, *owner.db, [&] { return owner->BeginCleanup(*token); });
}

YSM_JNI_ENTRY("Lcom/elfmcys/ysm/natives/storage/NativeCoordination;nEndCleanup(J)Ljava/nio/ByteBuffer;", (handle)) {
    YSM_DECLARE_OR_RETURN(owner, AcquireDatabase<storage::Coordinator>(handle));
    return Complete(env, *owner.db, [&] { return owner->EndCleanup(); });
}

}  // namespace ysm::lib::storage_bridge
