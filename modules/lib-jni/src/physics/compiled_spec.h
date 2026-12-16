#pragma once

#include <buffer.h>
#include <physics/physics.h>

namespace ysm::lib::physics_bridge {
// The producer has already admitted model semantics. The reader owns the
// versioned byte layout, array extents and references into these arrays.
absl::StatusOr<physics::AssetDesc> DecodeCompiledSpec(BufferViewR bytes, size_t dynamic_count);
}
