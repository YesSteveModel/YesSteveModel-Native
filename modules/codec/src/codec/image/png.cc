#include "codec/image/png.h"

#include <spng.h>
#include <memory>

#include "mimalloc.h"

namespace ysm::codec::image {
namespace {
constexpr BufferFixed<8> kPngSignature{0x89, 0x50, 0x4E, 0x47,
                                       0x0D, 0x0A, 0x1A, 0x0A};
constexpr BufferFixed<4> kAnimationControl{0x61, 0x63, 0x54, 0x4C};
constexpr BufferFixed<4> kImageData{0x49, 0x44, 0x41, 0x54};

bool HasAnimationControl(BufferViewR chunks) {
    // A valid APNG declares animation before its first IDAT. spng ignores acTL.
    constexpr size_t kChunkOverhead = 12;
    while (chunks.size() >= kChunkOverhead) {
        const auto type = chunks.subspan(4, 4);
        if (Cmp(type, kAnimationControl)) return true;
        if (Cmp(type, kImageData)) return false;
        const auto size = (static_cast<uint32_t>(chunks[0]) << 24) |
                          (static_cast<uint32_t>(chunks[1]) << 16) |
                          (static_cast<uint32_t>(chunks[2]) << 8) | chunks[3];
        if (size > chunks.size() - kChunkOverhead) return false;
        chunks = chunks.subspan(size + kChunkOverhead);
    }
    return false;
}

absl::Status PngStatus(int code) {
    switch (code) {
        case SPNG_OK:
            return OkStatus();
        case SPNG_EMEM:
            return absl::ResourceExhaustedError(spng_strerror(code));
        case SPNG_IO_EOF:  // The decoder reads a complete memory buffer.
        case SPNG_ESIGNATURE:
        case SPNG_EWIDTH:
        case SPNG_EHEIGHT:
        case SPNG_EBIT_DEPTH:
        case SPNG_ECOLOR_TYPE:
        case SPNG_ECOMPRESSION_METHOD:
        case SPNG_EFILTER_METHOD:
        case SPNG_EINTERLACE_METHOD:
        case SPNG_EIHDR_SIZE:
        case SPNG_ENOIHDR:
        case SPNG_ECHUNK_POS:
        case SPNG_ECHUNK_SIZE:
        case SPNG_ECHUNK_CRC:
        case SPNG_ECHUNK_TYPE:
        case SPNG_ECHUNK_UNKNOWN_CRITICAL:
        case SPNG_EDUP_PLTE:
        case SPNG_EDUP_CHRM:
        case SPNG_EDUP_GAMA:
        case SPNG_EDUP_ICCP:
        case SPNG_EDUP_SBIT:
        case SPNG_EDUP_SRGB:
        case SPNG_EDUP_BKGD:
        case SPNG_EDUP_HIST:
        case SPNG_EDUP_TRNS:
        case SPNG_EDUP_PHYS:
        case SPNG_EDUP_TIME:
        case SPNG_EDUP_OFFS:
        case SPNG_EDUP_EXIF:
        case SPNG_ECHRM:
        case SPNG_EPLTE_IDX:
        case SPNG_ETRNS_COLOR_TYPE:
        case SPNG_ETRNS_NO_PLTE:
        case SPNG_EGAMA:
        case SPNG_EICCP_NAME:
        case SPNG_EICCP_COMPRESSION_METHOD:
        case SPNG_ESBIT:
        case SPNG_ESRGB:
        case SPNG_ETEXT:
        case SPNG_ETEXT_KEYWORD:
        case SPNG_EZTXT:
        case SPNG_EZTXT_COMPRESSION_METHOD:
        case SPNG_EITXT:
        case SPNG_EITXT_COMPRESSION_FLAG:
        case SPNG_EITXT_COMPRESSION_METHOD:
        case SPNG_EITXT_LANG_TAG:
        case SPNG_EITXT_TRANSLATED_KEY:
        case SPNG_EBKGD_NO_PLTE:
        case SPNG_EBKGD_PLTE_IDX:
        case SPNG_EHIST_NO_PLTE:
        case SPNG_EPHYS:
        case SPNG_ESPLT_NAME:
        case SPNG_ESPLT_DUP_NAME:
        case SPNG_ESPLT_DEPTH:
        case SPNG_ETIME:
        case SPNG_EOFFS:
        case SPNG_EEXIF:
        case SPNG_EIDAT_TOO_SHORT:
        case SPNG_EFILTER:
        case SPNG_ENOPLTE:
        case SPNG_ECHUNK_STDLEN:
            return absl::DataLossError(spng_strerror(code));
        default:
            // Both invalid deflate data and a zlib allocation failure can
            // surface as SPNG_EIDAT_STREAM or SPNG_EZLIB.
            return absl::InternalError(spng_strerror(code));
    }
}

constexpr struct CtxDeleter {
    void operator()(spng_ctx* ptr) const noexcept { spng_ctx_free(ptr); }
} kDeleter;

spng_alloc allocator{
    &mi_malloc,
    &mi_realloc,
    &mi_calloc,
    &mi_free,
};

absl::StatusOr<std::unique_ptr<spng_ctx, CtxDeleter>> CreateContext(int flags) {
    auto ptr = std::unique_ptr<spng_ctx, CtxDeleter>(
        spng_ctx_new2(&allocator, flags), kDeleter);
    YSM_ASSERT(ptr,
               absl::ResourceExhaustedError("Png codec allocation failed."sv));
    return ptr;
}
}  // namespace

bool PngDecoder::Is(BufferViewR img) const {
    return img.size() > 16 && Cmp(img.subspan(0, 8), kPngSignature);
}

absl::StatusOr<ImageInfo> PngDecoder::Probe(BufferViewR img) const {
    YSM_DECLARE_OR_RETURN(ctx, CreateContext(0));
    YSM_RETURN_IF_ERROR(PngStatus(
        spng_set_png_buffer(ctx.get(), img.data(), img.size())));

    spng_ihdr ihdr{};
    YSM_RETURN_IF_ERROR(PngStatus(spng_get_ihdr(ctx.get(), &ihdr)));

    return ImageInfo{ihdr.width, ihdr.height, ImageFormat::kPng, 1,
                     HasAnimationControl(img.subspan(kPngSignature.size()))};
}

absl::Status PngDecoder::Decode(BufferViewR img, const ImageInfo&,
                                BufferView dst) const {
    YSM_DECLARE_OR_RETURN(ctx, CreateContext(SPNG_CTX_IGNORE_ADLER32));
    YSM_RETURN_IF_ERROR(PngStatus(
        spng_set_png_buffer(ctx.get(), img.data(), img.size())));
    YSM_RETURN_IF_ERROR(PngStatus(spng_decode_image(
        ctx.get(), dst.data(), dst.size(), SPNG_FMT_RGBA8, SPNG_DECODE_TRNS)));
    return PngStatus(spng_decode_chunks(ctx.get()));
}
}  // namespace ysm::codec::image
