#include "codec/image/avif.h"

#include <avif/avif.h>
#include <avif/avif_cxx.h>

#include "buffer.h"
#include "scope_guard.h"

namespace ysm::codec::image {
namespace {
absl::Status AvifStatus(avifResult result) {
    switch (result) {
        case AVIF_RESULT_OK:
            return OkStatus();
        case AVIF_RESULT_OUT_OF_MEMORY:
            return absl::ResourceExhaustedError(avifResultToString(result));
        case AVIF_RESULT_INVALID_FTYP:
        case AVIF_RESULT_NO_CONTENT:
        case AVIF_RESULT_UNSUPPORTED_DEPTH:
        case AVIF_RESULT_BMFF_PARSE_FAILED:
        case AVIF_RESULT_MISSING_IMAGE_ITEM:
        case AVIF_RESULT_COLOR_ALPHA_SIZE_MISMATCH:
        case AVIF_RESULT_ISPE_SIZE_MISMATCH:
        case AVIF_RESULT_INVALID_IMAGE_GRID:
        case AVIF_RESULT_TRUNCATED_DATA:
            return absl::DataLossError(avifResultToString(result));
        default:
            // Decoder backend errors can lose their allocation or setup cause.
            return absl::InternalError(avifResultToString(result));
    }
}
}  // namespace

bool AvifDecoder::Is(BufferViewR img) const {
    const avifROData data{img.data(), img.size()};
    return avifPeekCompatibleFileType(&data) == AVIF_TRUE;
}

absl::StatusOr<ImageInfo> AvifDecoder::Probe(BufferViewR img) const {
    ::avif::DecoderPtr decoder(avifDecoderCreate());
    YSM_ASSERT(decoder, absl::ResourceExhaustedError(
                            "AVIF decoder allocation failed."sv));

    decoder->ignoreExif = AVIF_TRUE;
    decoder->ignoreXMP = AVIF_TRUE;

    YSM_RETURN_IF_ERROR(AvifStatus(
        avifDecoderSetIOMemory(decoder.get(), img.data(), img.size())));
    YSM_RETURN_IF_ERROR(AvifStatus(avifDecoderParse(decoder.get())));

    return ImageInfo{decoder->image->width, decoder->image->height,
                     ImageFormat::kAvif,
                     static_cast<uint32_t>(decoder->imageCount),
                     decoder->imageSequenceTrackPresent == AVIF_TRUE};
}

absl::Status AvifDecoder::Decode(BufferViewR img, const ImageInfo& info,
                                 BufferView dst) const {
    ::avif::ImagePtr yuv_image(avifImageCreateEmpty());
    YSM_ASSERT(yuv_image, absl::ResourceExhaustedError(
                              "AVIF image allocation failed."sv));
    {
        ::avif::DecoderPtr decoder(avifDecoderCreate());
        YSM_ASSERT(decoder, absl::ResourceExhaustedError(
                                "AVIF decoder allocation failed."sv));
        decoder->codecChoice = avifCodecChoice::AVIF_CODEC_CHOICE_DAV1D;
        decoder->ignoreExif = AVIF_TRUE;
        decoder->ignoreXMP = AVIF_TRUE;
        decoder->maxThreads = 1;

        YSM_RETURN_IF_ERROR(AvifStatus(avifDecoderReadMemory(
            decoder.get(), yuv_image.get(), img.data(), img.size())));
    }
    YSM_ASSERT(yuv_image->width == info.width && yuv_image->height == info.height,
               absl::InvalidArgumentError("AVIF destination dimensions differ."sv));

    avifRGBImage rgb_image{};
    rgb_image.format = avifRGBFormat::AVIF_RGB_FORMAT_RGBA;
    rgb_image.depth = 8;
    rgb_image.width = yuv_image->width;
    rgb_image.height = yuv_image->height;
    rgb_image.rowBytes = info.width * 4;
    rgb_image.chromaUpsampling =
        avifChromaUpsampling::AVIF_CHROMA_UPSAMPLING_BEST_QUALITY;
    rgb_image.pixels = dst.data();
    rgb_image.maxThreads = 1;

    return AvifStatus(avifImageYUVToRGB(yuv_image.get(), &rgb_image));
}

absl::StatusOr<EncodedImage> AvifEncodeLossy(BufferViewR pixels, uint32_t width,
                                             uint32_t height,
                                             uint32_t max_width,
                                             uint32_t max_height) {
    std::unique_ptr<avifImage, absl::FunctionRef<void(avifImage*)>> yuv_image(
        avifImageCreateEmpty(), avifImageDestroy);
    YSM_ASSERT(yuv_image != nullptr,
               absl::ResourceExhaustedError("AVIF image allocation failed"sv));
    yuv_image->width = width;
    yuv_image->height = height;
    yuv_image->depth = 8;
    yuv_image->yuvFormat = avifPixelFormat::AVIF_PIXEL_FORMAT_YUV420;
    {
        avifRGBImage rgb_image{};
        rgb_image.width = width;
        rgb_image.height = height;
        rgb_image.depth = 8;
        rgb_image.format = avifRGBFormat::AVIF_RGB_FORMAT_RGBA;
        rgb_image.rowBytes = width * 4;
        rgb_image.pixels = const_cast<uint8_t*>(pixels.data());
        rgb_image.chromaDownsampling =
            avifChromaDownsampling::AVIF_CHROMA_DOWNSAMPLING_SHARP_YUV;
        rgb_image.maxThreads = 1;
        YSM_ASSERT(
            avifImageRGBToYUV(yuv_image.get(), &rgb_image) == AVIF_RESULT_OK,
            DataCorruption());
    }

    if (width > max_width || height > max_height) {
        uint32_t dst_width, dst_height;
        if (static_cast<float>(width) / height >=
            static_cast<float>(max_width) / max_height) {
            dst_width = max_width;
            dst_height = static_cast<uint32_t>(
                std::round(static_cast<float>(height) * max_width / width));
        } else {
            dst_height = max_height;
            dst_width = static_cast<uint32_t>(
                std::round(static_cast<float>(width) * max_height / height));
        }
        avifDiagnostics diag{};
        YSM_ASSERT(avifImageScale(yuv_image.get(), dst_width, dst_height,
                                  &diag) == AVIF_RESULT_OK,
                   DataCorruption());
    }

    avifRWData output(AVIF_DATA_EMPTY);
    auto output_guard = ScopeGuard([&] { avifRWDataFree(&output); });
    {
        ::avif::EncoderPtr encoder(avifEncoderCreate());
        YSM_ASSERT(encoder != nullptr, absl::ResourceExhaustedError(
                                           "AVIF encoder allocation failed"sv));
        encoder->autoTiling = AVIF_TRUE;
        encoder->codecChoice = avifCodecChoice::AVIF_CODEC_CHOICE_SVT;
        encoder->quality = 75;
        encoder->qualityAlpha = AVIF_QUALITY_BEST;
        encoder->speed = 5;
        encoder->maxThreads = 1;
        YSM_ASSERT(avifEncoderWrite(encoder.get(), yuv_image.get(), &output) ==
                       AVIF_RESULT_OK,
                   absl::InternalError("Error encoding avif"sv));
    }

    return EncodedImage{
        ImageInfo{yuv_image->width, yuv_image->height, ImageFormat::kAvif, 1},
        BufferManaged(BufferViewR{output.data, output.size})};
}
}  // namespace ysm::codec::image
