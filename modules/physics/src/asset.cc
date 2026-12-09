#include "asset.h"

#include <new>
#include <utility>

#include <Jolt/Core/Factory.h>
#include <Jolt/Physics/Body/MotionProperties.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/CapsuleShape.h>
#include <Jolt/Physics/Collision/Shape/EmptyShape.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>
#include <Jolt/RegisterTypes.h>

namespace ysm::physics {
namespace {
AllocatorHooks allocation;

void* RequireMemory(void* block) {
    if (!block) throw std::bad_alloc();
    return block;
}

struct Runtime {
    struct FactoryDeleter {
        void operator()(JPH::Factory* factory) const {
            JPH::UnregisterTypes();
            JPH::Factory::sInstance = nullptr;
            delete factory;
        }
    };

    explicit Runtime(std::optional<AllocatorHooks> hooks) {
        JPH::RegisterDefaultAllocator();
        allocation = hooks.value_or(AllocatorHooks{JPH::Allocate, JPH::Reallocate, JPH::Free,
                                                   JPH::AlignedAllocate, JPH::AlignedFree});
        JPH::Allocate = [](size_t size) { return RequireMemory(allocation.allocate(size)); };
        JPH::Reallocate = [](void* ptr, size_t old_size, size_t size) {
            return RequireMemory(allocation.reallocate(ptr, old_size, size));
        };
        JPH::AlignedAllocate = [](size_t size, size_t align) {
            return RequireMemory(allocation.aligned_allocate(size, align));
        };
        JPH::Free = allocation.free;
        JPH::AlignedFree = allocation.aligned_free;
        factory.reset(new JPH::Factory);
        JPH::Factory::sInstance = factory.get();
        JPH::RegisterTypes();
    }

    std::unique_ptr<JPH::Factory, FactoryDeleter> factory;
};

JPH::ShapeRefC MakeShape(const RigidBodyDesc& body) {
    const auto& p = body.shape_params;
    switch (body.shape_type) {
        case ShapeType::kNone: return new JPH::EmptyShape();
        case ShapeType::kBox: return new JPH::BoxShape(ToVec(p), 0);
        case ShapeType::kCapsule:
            if (p[1] > 0) return new JPH::CapsuleShape(p[1], p[0]);
            // The two end caps coincide, with the same mass properties as a sphere.
            [[fallthrough]];
        case ShapeType::kSphere: return new JPH::SphereShape(p[0]);
    }
    std::unreachable();
}

std::vector<int32_t> HardLimitChildren(const AssetDesc& desc) {
    std::vector<bool> bound(desc.bones.size());
    for (const auto& body : desc.bodies)
        if (body.bone_index >= 0) bound[body.bone_index] = true;
    std::vector<int32_t> parent_bone(desc.bones.size(), -1);
    for (size_t i = 0; i < desc.bones.size(); ++i) {
        const int parent = desc.bones[i].parent_index;
        if (parent >= 0) parent_bone[i] = bound[parent] ? parent : parent_bone[parent];
    }

    const auto is_child = [&](const RigidBodyDesc& child, const RigidBodyDesc& parent) {
        if (child.mode == BodyMode::kBone) return false;
        if (child.bone_index < 0) return child.mode == BodyMode::kPhysics && parent.mode == BodyMode::kBone;
        const int ancestor = parent_bone[child.bone_index];
        return ancestor >= 0 && parent.bone_index == ancestor;
    };
    std::vector<int32_t> children(desc.joints.size(), -1);
    std::vector<unsigned> incoming(desc.bodies.size());
    for (size_t i = 0; i < desc.joints.size(); ++i) {
        const auto& joint = desc.joints[i];
        const auto& a = desc.bodies[joint.body_a];
        const auto& b = desc.bodies[joint.body_b];
        if (is_child(a, b)) children[i] = joint.body_a;
        else if (is_child(b, a)) children[i] = joint.body_b;
        if (children[i] >= 0) ++incoming[children[i]];
    }
    // Parallel rows count separately: neither can unilaterally override the other.
    for (auto& child : children)
        if (child >= 0 && incoming[child] != 1) child = -1;
    return children;
}
}  // namespace

void InitializePhysics(std::optional<AllocatorHooks> allocator) {
    static Runtime runtime(allocator);
}

PhysicsAsset::Data::Data(AssetDesc admitted)
    : desc(std::move(admitted)), base_inverse_inertia(desc.bodies.size(), JPH::Vec3::sZero()),
      filter(new JPH::GroupFilterTable(desc.bodies.size())),
      dynamic_body_by_bone(desc.bones.size(), -1), dynamic_lineage(desc.bones.size(), false),
      hard_limit_children(HardLimitChildren(desc)) {
    shapes.reserve(desc.bodies.size());
    std::vector<bool> needs_pose(desc.bones.size());
    for (uint32_t i = 0; i < desc.bodies.size(); ++i) {
        const auto& body = desc.bodies[i];
        if (body.bone_index >= 0) needs_pose[body.bone_index] = true;
        if (body.immobile_ref_bone_index >= 0) needs_pose[body.immobile_ref_bone_index] = true;
        shapes.push_back(MakeShape(body));
        if (body.mode != BodyMode::kBone) {
            auto mass = shapes.back()->GetMassProperties();
            mass.ScaleToMass(body.mass);
            JPH::MotionProperties motion;
            motion.SetMassProperties(JPH::EAllowedDOFs::All, mass);
            // Every admitted primitive is centered and has a diagonal inertia tensor in body space.
            base_inverse_inertia[i] = motion.GetLocalSpaceInverseInertiaUnchecked().GetDiagonal3();
        }
        if (body.bone_index >= 0 && body.mode != BodyMode::kBone)
            dynamic_body_by_bone[body.bone_index] = i;
        for (uint32_t j = 0; j < i; ++j) {
            const auto& other = desc.bodies[j];
            if ((body.non_collision_mask & (1u << other.collision_group)) ||
                (other.non_collision_mask & (1u << body.collision_group)) ||
                (body.non_collision_set != 0 && body.non_collision_set == other.non_collision_set))
                filter->DisableCollision(i, j);
        }
    }
    for (const auto& joint : desc.joints)
        if (joint.disable_collisions) filter->DisableCollision(joint.body_a, joint.body_b);
    for (const auto& joint : desc.distance_joints)
        if (joint.disable_collisions) filter->DisableCollision(joint.body_a, joint.body_b);
    for (size_t i = desc.bones.size(); i-- > 0;) {
        const int parent = desc.bones[i].parent_index;
        if (needs_pose[i] && parent >= 0) needs_pose[parent] = true;
    }
    for (size_t i = 0; i < desc.bones.size(); ++i) {
        const int parent = desc.bones[i].parent_index;
        dynamic_lineage[i] = dynamic_body_by_bone[i] >= 0 || (parent >= 0 && dynamic_lineage[parent]);
        if (needs_pose[i]) pose_bones.push_back(static_cast<uint16_t>(i));
        if (desc.bones[i].requires_uniform_scale) writeback_bones.push_back(static_cast<uint16_t>(i));
        if (dynamic_body_by_bone[i] >= 0) dynamic_bones.push_back(static_cast<uint16_t>(i));
    }
}

PhysicsAsset::PhysicsAsset(AssetDesc admitted) : data_(std::make_unique<Data>(std::move(admitted))) {}
PhysicsAsset::~PhysicsAsset() = default;
size_t PhysicsAsset::BoneCount() const { return data_->desc.bones.size(); }
std::span<const uint16_t> PhysicsAsset::DynamicBoneIndices() const { return data_->dynamic_bones; }
}  // namespace ysm::physics
