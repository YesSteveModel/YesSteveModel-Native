#include <string>
#include <string_view>
#include <vector>

#include <gtest/gtest.h>
#include <ylt/struct_pb.hpp>

#include "c_string_view.h"
#include "proto/manifest/asset/render_target.proto.h"

namespace ysm::test {
namespace {

using proto::manifest::asset::RenderTarget;

constexpr CStringView kEmptyRoamingFieldsWire = ""_sv;
constexpr CStringView kRoamingFieldsWire = "\x42\x04\x63\x61\x70\x65\x42\x03\x68\x61\x74"_sv;
// Value members always carry submessage presence in struct_pb.
constexpr CStringView kEmptySettingsAndStatsWire = "\x32\x00\x3A\x00"_sv;

TEST(RenderTargetProtoTest, MatchesRoamingFieldsGolden) {
    const std::vector<std::string> expected{std::string{"cape"_sv}, std::string{"hat"_sv}};
    RenderTarget decoded{};
    ASSERT_NO_THROW(struct_pb::from_pb(decoded, std::string_view(kRoamingFieldsWire)));
    EXPECT_EQ(decoded.roaming_fields, expected);

    RenderTarget target{};
    target.roaming_fields = expected;
    std::string encoded;
    struct_pb::to_pb(target, encoded);
    std::string expected_wire{kEmptySettingsAndStatsWire};
    expected_wire.append(kRoamingFieldsWire);
    EXPECT_EQ(encoded, expected_wire);
}

TEST(RenderTargetProtoTest, MatchesEmptyRoamingFieldsGolden) {
    RenderTarget decoded{};
    ASSERT_NO_THROW(struct_pb::from_pb(decoded, std::string_view(kEmptyRoamingFieldsWire)));
    EXPECT_TRUE(decoded.roaming_fields.empty());

    std::string encoded;
    struct_pb::to_pb(RenderTarget{}, encoded);
    EXPECT_EQ(encoded, std::string_view(kEmptySettingsAndStatsWire));
}

}  // namespace
}  // namespace ysm::test
