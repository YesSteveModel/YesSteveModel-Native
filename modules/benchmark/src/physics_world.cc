#include "physics_world.h"

#include <algorithm>
#include <cmath>

#include <benchmark/benchmark.h>
#include <mimalloc.h>

#include "physics/physics.h"

namespace ysm::benchmarking {
namespace {
enum class SampleVariation { kConstant, kGarment, kScale, kBound, kModulated };

size_t allocation_calls;
size_t requested_bytes;

template<SampleVariation variation>
void AdvanceHairChain(benchmark::State& state) {
    using namespace physics;
    InitializePhysics(AllocatorHooks{
        .allocate = [](size_t size) {
            ++allocation_calls;
            requested_bytes += size;
            return mi_malloc(size);
        },
        .reallocate = [](void* block, size_t, size_t size) {
            ++allocation_calls;
            requested_bytes += size;
            return mi_realloc(block, size);
        },
        .free = mi_free,
        .aligned_allocate = [](size_t size, size_t alignment) {
            ++allocation_calls;
            requested_bytes += size;
            return mi_malloc_aligned(size, alignment);
        },
        .aligned_free = mi_free,
    });
    constexpr int segments = 16;
    AssetDesc desc;
    std::vector<float> parameters;
    for (int i = 0; i <= segments; ++i) {
        auto& bone = desc.bones.emplace_back();
        bone.parent_index = i - 1;
        bone.geom_pivot_px[1] = -1.6f * i;
        bone.bind_pos_m[1] = -.1f * i;
        bone.requires_uniform_scale = true;
        auto& body = desc.bodies.emplace_back();
        body.mode = i == 0 ? BodyMode::kBone : BodyMode::kPhysicsBone;
        body.shape_type = i == 0 ? ShapeType::kNone : ShapeType::kCapsule;
        body.shape_params = {.025f, .05f, 0};
        body.bone_index = i;
        body.local_pos[1] = i == 0 ? 0 : -.05f;
        body.immobile = .6f;
        body.linear_decay_rate = 1;
        if (i == 0) continue;
        auto& joint = desc.joints.emplace_back();
        joint.body_a = i - 1;
        joint.body_b = i;
        joint.local_anchor_a[1] = i == 1 ? -.1f : -.05f;
        joint.local_anchor_b[1] = .05f;
        joint.rot_limit_type = RotationLimit::kCone;
        joint.rot_limit = {-.5f, .5f, .75f};
        joint.spring_mode = SpringMode::kFrequency;
        joint.ang_spring_p1 = {2, 2, 2};
        joint.ang_spring_p2 = {.6f, .6f, .6f};
        joint.disable_collisions = true;
        if constexpr (variation == SampleVariation::kBound || variation == SampleVariation::kModulated) {
            desc.slots.push_back({ParameterField::kImmobile, static_cast<uint16_t>(i)});
            desc.slots.push_back({ParameterField::kConeHalfAngle, static_cast<uint16_t>(i - 1)});
            parameters.push_back(body.immobile);
            parameters.push_back(joint.rot_limit[2]);
        }
    }
    PhysicsWorld world(std::make_shared<PhysicsAsset>(std::move(desc)));
    std::array<float, (segments + 1) * 14> attributes{};
    for (int i = 0; i <= segments; ++i) std::fill_n(attributes.begin() + i * 14 + 6, 3, 1.f);
    std::array<float, segments * 7> output{};
    EntityRootTransform root;
    if (world.Process(SampleAction::kReset, root, 0, attributes, output, parameters) != StepResult::kReset) {
        state.SkipWithError("World reset failed");
        return;
    }
    int frame = 0;
    const double dt = 1. / state.range(0);
    constexpr size_t branch = (segments / 2 + 1) * 14;
    allocation_calls = requested_bytes = 0;
    for (auto _ : state) {
        root.position[0] = .2 * std::sin(++frame * dt * 3);
        if constexpr (variation == SampleVariation::kGarment)
            attributes[branch + 9] = attributes[branch + 10] = frame % 2;
        if constexpr (variation == SampleVariation::kScale)
            std::fill_n(attributes.begin() + branch + 6, 3, frame % 2 ? .99f : 1.01f);
        if constexpr (variation == SampleVariation::kModulated) {
            for (size_t i = 0; i < parameters.size(); i += 2) {
                parameters[i] = .6f + static_cast<float>(root.position[0]);
                parameters[i + 1] = .75f + static_cast<float>(root.position[0]);
            }
        }
        if (world.Process(SampleAction::kAdvance, root, dt, attributes, output, parameters) != StepResult::kOk) {
            state.SkipWithError("World update failed");
            break;
        }
        benchmark::DoNotOptimize(output);
    }
    state.counters["jolt_allocations"] = benchmark::Counter(allocation_calls, benchmark::Counter::kAvgIterations);
    state.counters["jolt_requested_bytes"] = benchmark::Counter(requested_bytes, benchmark::Counter::kAvgIterations);
}
}  // namespace

void RegisterPhysicsWorldBenchmark() {
    benchmark::RegisterBenchmark("PhysicsWorld/Advance16", AdvanceHairChain<SampleVariation::kConstant>)
        ->Arg(60)->Arg(10)->UseRealTime()->Unit(benchmark::kMicrosecond);
    benchmark::RegisterBenchmark("PhysicsWorld/Garment16", AdvanceHairChain<SampleVariation::kGarment>)
        ->Arg(60)->Arg(10)->UseRealTime()->Unit(benchmark::kMicrosecond);
    benchmark::RegisterBenchmark("PhysicsWorld/Scale16", AdvanceHairChain<SampleVariation::kScale>)
        ->Arg(60)->Arg(10)->UseRealTime()->Unit(benchmark::kMicrosecond);
    benchmark::RegisterBenchmark("PhysicsWorld/Bound16", AdvanceHairChain<SampleVariation::kBound>)
        ->Arg(60)->Arg(10)->UseRealTime()->Unit(benchmark::kMicrosecond);
    benchmark::RegisterBenchmark("PhysicsWorld/Modulated16", AdvanceHairChain<SampleVariation::kModulated>)
        ->Arg(60)->Arg(10)->UseRealTime()->Unit(benchmark::kMicrosecond);
}
}  // namespace ysm::benchmarking
