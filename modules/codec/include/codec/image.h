#pragma once

#include "buffer_managed.h"
#include "err.h"

namespace ysm::codec {
enum class ImageFormat : uint32_t {
    kRgba = 0,
    kPng = 1,
    kJpeg = 2,
    kWebp = 3,
    kAvif = 4,
    kZtx = 5,

    kSize
};

struct ImageInfo {
    uint32_t width = 0;
    uint32_t height = 0;
    ImageFormat format = ImageFormat::kRgba;
    uint32_t frame_count = 0;
    bool animated = false;
};

struct EncodedImage {
    ImageInfo info;
    BufferManaged bytes;
};

// Probe and decode return DataLoss only for a confirmed media rejection.
absl::StatusOr<ImageInfo> ImageProbe(BufferViewR image_buffer);

absl::Status ImageDecode(BufferViewR img, const ImageInfo& info,
                         BufferView dst);

absl::StatusOr<EncodedImage> ImageEncodeLossy(BufferViewR pixels,
                                              uint32_t width, uint32_t height,
                                              uint32_t max_width,
                                              uint32_t max_height);

absl::StatusOr<EncodedImage> ImageEncodeLossless(BufferViewR pixels,
                                                 uint32_t width,
                                                 uint32_t height);
}  // namespace ysm::codec
