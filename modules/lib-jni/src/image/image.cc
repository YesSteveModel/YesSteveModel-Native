#include <codec/image.h>
#include <enum.h>
#include <java/array.h>
#include <java/buffer.h>
#include <java/entry.h>

#include <array>
#include <bit>
#include <limits>

#include "log.h"

namespace ysm::lib::image {
namespace {
constexpr jint kSuccess = 1;
constexpr jint kMediaRejected = 2;
constexpr jint kRuntimeFailure = 3;

jint ImageFailure(const absl::Status& status) {
    YSM_LOG_DEBUG_EVERY_N_SEC(5, "Image operation failed: {}", status.ToString());
    return absl::IsDataLoss(status) ? kMediaRejected : kRuntimeFailure;
}
}  // namespace

YSM_JNI_ENTRY(
    "Lcom/elfmcys/ysm/natives/image/Image$Native;nDecode(Ljava/lang/Object;JIIIJJ)I",
    (input, input_flags, format_value, width, height, dst, dst_size)) {
    YSM_DECLARE_OR_RETURN(format,
                          EnumCast<codec::ImageFormat>(format_value));
    YSM_ASSERT(width > 0 && height > 0,
               absl::InvalidArgumentError("Invalid image size"sv));
    YSM_ASSERT(dst != 0 && dst_size > 0 &&
                   static_cast<uint64_t>(dst_size) <=
                       std::numeric_limits<size_t>::max(),
               absl::InvalidArgumentError("Invalid output buf"sv));
    BufferView out_buf{reinterpret_cast<Byte*>(dst),
                       static_cast<size_t>(dst_size)};
    size_t input_size;
    absl::Status decoded;
    {
        YSM_DECLARE_OR_RETURN(
            in_buf, java::BufferInput<true>::Get(env, input, input_flags));
        input_size = in_buf.size();
        decoded = codec::ImageDecode(
            in_buf,
            {static_cast<uint32_t>(width), static_cast<uint32_t>(height),
             format, 1},
            out_buf);
    }
    if (!decoded.ok()) return ImageFailure(decoded);
    YSM_LOG_DEBUG(
        "Decoded image: format={}, dimensions={}x{}, input={} bytes, "
        "output={} bytes",
        format_value, width, height, input_size, out_buf.size());
    return kSuccess;
}

YSM_JNI_ENTRY(
    "Lcom/elfmcys/ysm/natives/image/Image$Native;nProbe(Ljava/lang/Object;J[I)I",
    (input, input_flags, results)) {
    size_t input_size;
    absl::StatusOr<codec::ImageInfo> probed;
    {
        YSM_DECLARE_OR_RETURN(
            in_buf, java::BufferInput<true>::Get(env, input, input_flags));
        input_size = in_buf.size();
        probed = codec::ImageProbe(in_buf);
    }
    if (!probed.ok()) return ImageFailure(probed.status());

    const auto& info = *probed;
    const std::array<jint, 4> values{std::bit_cast<jint>(info.width),
                                     std::bit_cast<jint>(info.height),
                                     static_cast<jint>(info.format),
                                     info.animated || info.frame_count != 1};
    YSM_RETURN_IF_ERROR(java::WriteIntArray(env, results, values));
    YSM_ASSERT(!env->ExceptionCheck(),
               absl::InternalError("Failed to publish image probe result."sv));
    YSM_LOG_DEBUG("Probed image: format={}, dimensions={}x{}, input={} bytes",
                  static_cast<int>(info.format), info.width, info.height,
                  input_size);
    return kSuccess;
}
}  // namespace ysm::lib::image
