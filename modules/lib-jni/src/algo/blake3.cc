#include <codec/blake3.h>
#include <enum.h>
#include <java/buffer.h>
#include <java/entry.h>
#include <java/opaque_ptr.h>

namespace ysm::lib::algo {
namespace {
enum class HashOperation { kCompare = 1, kCompute = 2 };

absl::StatusOr<jint> Hash(JNIEnv_* env, BufferViewR input, jbyteArray out,
                          jint op_value) {
    YSM_DECLARE_OR_RETURN(op, EnumCast<HashOperation>(op_value));
    BufferFixed<ysm::codec::kBlake3HashSize> hash;
    ysm::codec::Blake3Hash(input, hash);
    if (op == HashOperation::kCompare) {
        BufferFixed<ysm::codec::kBlake3HashSize> provided_hash;
        YSM_RETURN_IF_ERROR(
            java::ReadByteArray<true>(env, out, provided_hash));
        return Cmp(provided_hash, hash);
    }
    YSM_RETURN_IF_ERROR(java::WriteByteArray<true>(env, out, hash));
    return true;
}
}  // namespace

YSM_JNI_ENTRY(
    "Lcom/elfmcys/ysm/natives/Blake3;nBlake3(Ljava/nio/ByteBuffer;[BI)I",
    (input, out, op_value), jint{-1}) {
    YSM_DECLARE_OR_RETURN(bytes, java::GetDirectBuffer(env, input));
    return Hash(env, bytes, out, op_value);
}

YSM_JNI_ENTRY(
    "Lcom/elfmcys/ysm/natives/Blake3;nSmallHash([BII[B)I",
    (input, offset, size, out)) {
    // Keep the stack copy bounded independently of the Java wrapper.
    constexpr jint kMaxSize = 4096;
    YSM_ASSERT(size >= 0 && size <= kMaxSize,
               absl::InvalidArgumentError("Invalid small hash input size"sv));
    BufferFixed<kMaxSize> storage;
    BufferView bytes{storage.data(), static_cast<size_t>(size)};
    YSM_RETURN_IF_ERROR(java::ReadByteArray<true>(env, input, bytes, offset));
    return Hash(env, bytes, out, static_cast<jint>(HashOperation::kCompute));
}

YSM_JNI_ENTRY("Lcom/elfmcys/ysm/natives/Blake3;nCreateHasher()J", (), jlong{0}) {
    return java::MakeOpaquePtr<codec::Blake3Hasher>();
}

YSM_JNI_ENTRY("Lcom/elfmcys/ysm/natives/Blake3;nUpdate(J[BII)Z", (handle, input, offset, size)) {
    YSM_DECLARE_OR_RETURN(hasher, java::AcquireOpaquePtr<codec::Blake3Hasher>(handle));
    constexpr jint kMaxSize = 4096;
    YSM_ASSERT(size >= 0 && size <= kMaxSize, absl::InvalidArgumentError("Invalid hash block size"sv));
    BufferFixed<kMaxSize> storage;
    BufferView bytes{storage.data(), static_cast<size_t>(size)};
    YSM_RETURN_IF_ERROR(java::ReadByteArray<true>(env, input, bytes, offset));
    hasher->Update(bytes);
    return OkStatus();
}

YSM_JNI_ENTRY("Lcom/elfmcys/ysm/natives/Blake3;nDigest(J[B)Z", (handle, out)) {
    YSM_DECLARE_OR_RETURN(hasher, java::AcquireOpaquePtr<codec::Blake3Hasher>(handle));
    BufferFixed<codec::kBlake3HashSize> digest;
    hasher->Finalize(digest);
    YSM_RETURN_IF_ERROR(java::WriteByteArray<true>(env, out, digest));
    return OkStatus();
}
}  // namespace ysm::lib::algo
