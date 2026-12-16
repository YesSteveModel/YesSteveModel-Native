#include <gtest/gtest.h>

#include <array>
#include <cstring>

#include <codec/image.h>
#include <codec/image/ztx.h>

namespace ysm::codec {
namespace {
TEST(ImageCodecTest, LosslessOutputRoundTripsThroughSharedDecoder) {
    std::array<Byte, 4 * 4 * 4> pixels{};
    for (std::size_t index = 0; index < pixels.size(); ++index) {
        pixels[index] = static_cast<Byte>(index * 37U);
    }

    const auto encoded = ImageEncodeLossless(pixels, 4, 4);
    ASSERT_TRUE(encoded.ok()) << encoded.status();
#ifdef YSM_ANDROID
    EXPECT_EQ(encoded->info.format, ImageFormat::kZtx);
#else
    EXPECT_EQ(encoded->info.format, ImageFormat::kWebp);
#endif

    const BufferViewR bytes(encoded->bytes);
    const auto probed = ImageProbe(bytes);
    ASSERT_TRUE(probed.ok()) << probed.status();
    EXPECT_EQ(probed->format, encoded->info.format);
    EXPECT_EQ(probed->width, encoded->info.width);
    EXPECT_EQ(probed->height, encoded->info.height);

    BufferManaged decoded(pixels.size());
    const auto status = ImageDecode(bytes, *probed, decoded);
    ASSERT_TRUE(status.ok()) << status;
    EXPECT_TRUE(Cmp(decoded, pixels));
}

TEST(ImageCodecTest, LargeThumbnailReductionPreservesUniformAlpha) {
    // A 21x21 box exposes precision loss in fixed-point reciprocal averaging.
    constexpr uint32_t kOutput = 64;
    constexpr uint32_t kInput = 21 * kOutput;
    constexpr Byte kAlpha = 192;
    BufferManaged pixels(kInput * kInput * 4);
    std::memset(pixels.data(), kAlpha, pixels.size());

    const auto encoded =
        ImageEncodeLossy(pixels, kInput, kInput, kOutput, kOutput);
    ASSERT_TRUE(encoded.ok()) << encoded.status();
    const auto info = ImageProbe(encoded->bytes);
    ASSERT_TRUE(info.ok()) << info.status();
    ASSERT_EQ(info->width, kOutput);
    ASSERT_EQ(info->height, kOutput);

    BufferManaged decoded(kOutput * kOutput * 4);
    const auto status = ImageDecode(encoded->bytes, *info, decoded);
    ASSERT_TRUE(status.ok()) << status;
    for (size_t index = 3; index < decoded.size(); index += 4) {
        ASSERT_EQ(decoded.data()[index], kAlpha) << "pixel " << index / 4;
    }
}

TEST(ImageCodecTest, TinyZtxIncludesSpaceForTheHeaderAndZstdFrame) {
    const BufferFixed<8> pixels{0xff, 0, 0, 0xff, 0x10, 0x32, 0x54, 0};
    const auto encoded = image::ZtxEncodeLossless(pixels, 2, 1, 2, 1);
    ASSERT_TRUE(encoded.ok()) << encoded.status();
    EXPECT_GT(encoded->bytes.size(), pixels.size());
    const auto info = ImageProbe(encoded->bytes);
    ASSERT_TRUE(info.ok()) << info.status();
    EXPECT_EQ(info->format, ImageFormat::kZtx);
    EXPECT_EQ(info->width, 2);
    EXPECT_EQ(info->height, 1);

    BufferFixed<8> decoded{};
    const auto status = ImageDecode(encoded->bytes, *info, decoded);
    ASSERT_TRUE(status.ok()) << status;
    EXPECT_EQ(decoded, pixels);
}
}  // namespace
}  // namespace ysm::codec
