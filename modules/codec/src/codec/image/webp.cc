#include "codec/image/webp.h"

#include <webp/decode.h>
#include <webp/encode.h>

#include "log.h"
#include "scope_guard.h"

namespace ysm::codec::image {
namespace {
constexpr BufferFixed<4> kRiffSignature{0x52, 0x49, 0x46, 0x46};
constexpr BufferFixed<4> kWebpSignature{0x57, 0x45, 0x42, 0x50};
}  // namespace

bool WebpDecoder::Is(BufferViewR image_data) const noexcept {
    return image_data.size() > 12 &&
           Cmp(image_data.subspan(0, 4), kRiffSignature) &&
           Cmp(image_data.subspan(8, 4), kWebpSignature);
}

absl::StatusOr<ImageInfo> WebpDecoder::Probe(BufferViewR image_data) const {
    WebPBitstreamFeatures features{};
    const auto status =
        WebPGetFeatures(image_data.data(), image_data.size(), &features);
    switch (status) {
        case VP8_STATUS_OK:
            break;
        case VP8_STATUS_BITSTREAM_ERROR:
        case VP8_STATUS_NOT_ENOUGH_DATA:
        case VP8_STATUS_UNSUPPORTED_FEATURE:
            return absl::DataLossError("Invalid WebP header."sv);
        case VP8_STATUS_OUT_OF_MEMORY:
            return absl::ResourceExhaustedError("WebP probe ran out of memory."sv);
        default:
            return absl::InternalError("WebP probe failed."sv);
    }
    return ImageInfo{static_cast<uint32_t>(features.width),
                     static_cast<uint32_t>(features.height),
                     ImageFormat::kWebp, 1, features.has_animation != 0};
}

absl::Status WebpDecoder::Decode(BufferViewR img, const ImageInfo& info,
                                 BufferView dst) const {
    YSM_ASSERT(WebPDecodeRGBAInto(img.data(), img.size(), dst.data(),
                                  dst.size(), info.width * 4),
               absl::InternalError("WebP pixel decode failed."sv));
    return OkStatus();
}

absl::StatusOr<EncodedImage> WebpEncodeLossless(BufferViewR pixels,
                                                uint32_t width,
                                                uint32_t height) {
    YSM_ASSERT(width > 0 && width <= WEBP_MAX_DIMENSION && height > 0 &&
                   height <= WEBP_MAX_DIMENSION,
               absl::InvalidArgumentError("Invalid WebP dimensions"sv));
    WebPPicture pic{};
    WebPPictureInit(&pic);
    auto pic_guard = ScopeGuard([&]() { WebPPictureFree(&pic); });

    pic.width = static_cast<int>(width);
    pic.height = static_cast<int>(height);
    pic.use_argb = true;
    YSM_ASSERT(WebPPictureImportRGBA(&pic, pixels.data(), width * 4),
               absl::InternalError("Failed to import pixels data"sv));

    WebPConfig cfg;
    WebPConfigInit(&cfg);
    WebPConfigLosslessPreset(&cfg, 4);
    // RGBA round trips include RGB under fully transparent pixels.
    cfg.exact = 1;

    WebPMemoryWriter output;
    WebPMemoryWriterInit(&output);
    auto output_guard = ScopeGuard([&] { WebPMemoryWriterClear(&output); });
    pic.custom_ptr = &output;
    pic.writer = WebPMemoryWrite;

    YSM_ASSERT(WebPEncode(&cfg, &pic), absl::InternalError(std::format(
                                           "Error encoding webp: {}",
                                           static_cast<int>(pic.error_code))));
    return EncodedImage{ImageInfo{width, height, ImageFormat::kWebp, 1},
                        BufferManaged(BufferViewR{output.mem, output.size})};
}
}  // namespace ysm::codec::image
