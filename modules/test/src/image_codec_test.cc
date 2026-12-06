#include <gtest/gtest.h>

#include <array>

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
