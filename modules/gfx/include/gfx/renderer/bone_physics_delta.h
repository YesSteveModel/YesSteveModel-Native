#pragma once

#include <cstdint>
#include <span>

namespace ysm::gfx::renderer {
struct BonePhysicsDeltaSpan {
    // Both arrays borrow the same sample. Indices are in strictly increasing bake order.
    std::span<const uint16_t> bone_indices;
    std::span<const float> packed_deltas;  // parent-local metres, then an xyzw rotation
};
}  // namespace ysm::gfx::renderer
