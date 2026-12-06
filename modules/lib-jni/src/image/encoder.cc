#include <array>

#include <codec/image.h>
#include <java/buffer.h>
#include <java/entry.h>
#include <log.h>

namespace ysm::lib::image {
YSM_JNI_ENTRY(
    "Lcom/elfmcys/ysm/natives/image/ImageEncoder;nEncode(JIIJZII[I)Ljava/nio/"
    "ByteBuffer;",
    (pixels, width, height, available, lossless, max_width, max_height, info)) {
    YSM_ASSERT(pixels != 0 && width > 0 && height > 0 && available >= 0,
               absl::InvalidArgumentError("Invalid image input"sv));
    const auto required = static_cast<uint64_t>(width) * height * 4;
    YSM_ASSERT(required <= static_cast<uint64_t>(available),
               absl::InvalidArgumentError("Input pixel buffer too small"sv));
    YSM_ASSERT(lossless || (max_height > 0 && max_width > 0),
               absl::InvalidArgumentError("Invalid image max size"sv));
    BufferViewR in_pixels{reinterpret_cast<const Byte*>(pixels),
                          static_cast<size_t>(required)};
    YSM_DECLARE_OR_RETURN(
        encoded, lossless ? codec::ImageEncodeLossless(in_pixels, width, height)
                          : codec::ImageEncodeLossy(in_pixels, width, height,
                                                    max_width, max_height));
    const auto& image = encoded.info;
    YSM_LOG_DEBUG(
        "Encoded image: lossless={}, source={}x{}, result={}x{}, "
        "format={}, output={} bytes",
        lossless == JNI_TRUE, width, height, image.width, image.height,
        static_cast<int>(image.format), encoded.bytes.size());
    const std::array<jint, 3> metadata{static_cast<jint>(image.width),
                                       static_cast<jint>(image.height),
                                       static_cast<jint>(image.format)};
    YSM_RETURN_IF_ERROR(java::WriteIntArray<true>(env, info, metadata));
    return java::TryMoveToOutput(env, std::move(encoded.bytes),
                                 java::BufferType::kDirect);
}
}  // namespace ysm::lib::image
