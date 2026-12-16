#include "asset.h"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <new>
#include <stdexcept>
#include <utility>

#include <Jolt/Core/Factory.h>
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
            if (!std::isfinite(p[1] + p[0])) throw ConfigurationFailure{};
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

void ParameterMap::Bind(size_t count, uint16_t index, size_t source) {
    if (row_by_index.empty()) row_by_index.resize(count, -1);
    auto& row = row_by_index[index];
    if (row < 0) {
        row = static_cast<int32_t>(groups.size());
        groups.push_back({index, {}});
    }
    groups[row].sources.push_back(source);
}

AssetLayout::AssetLayout(AssetDesc& desc)
    : follows(desc.bodies.size()),
      filter(new JPH::GroupFilterTable(desc.bodies.size())),
      dynamic_body_by_bone(desc.bones.size(), -1), dynamic_lineage(desc.bones.size(), false),
      hard_limit_children(HardLimitChildren(desc)) {
    for (size_t i = 0; i < desc.slots.size(); ++i) {
        const auto [field, index, axis] = desc.slots[i];
        if (field == ParameterField::kGravity) {
            gravity_slots.push_back(i);
        } else if (field < ParameterField::kJointActive) {
            body_slots.Bind(desc.bodies.size(), index, i);
            if (field == ParameterField::kImmobile) follows[index] = true;
        } else if (field < ParameterField::kDistanceActive) {
            joint_slots.Bind(desc.joints.size(), index, i);
        } else {
            distance_slots.Bind(desc.distance_joints.size(), index, i);
            // An unbound end may still contain a descriptor placeholder. Use
            // an admissible pair until Reset supplies both effective bounds.
            auto& distance = desc.distance_joints[index];
            if (field == ParameterField::kMinDistance) distance.min_distance = distance.max_distance;
            if (field == ParameterField::kMaxDistance) distance.max_distance = distance.min_distance;
        }
    }
    std::vector<bool> needs_pose(desc.bones.size());
    for (uint32_t i = 0; i < desc.bodies.size(); ++i) {
        const auto& body = desc.bodies[i];
        if (body.bone_index >= 0) needs_pose[body.bone_index] = true;
        if (body.immobile_ref_bone_index >= 0) needs_pose[body.immobile_ref_bone_index] = true;
        if (body.mode != BodyMode::kBone && body.immobile > 0) follows[i] = true;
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
    bones = std::move(desc.bones);
    slots = std::move(desc.slots);
}

InputDiagnostic AssetLayout::ValidateInput(std::span<const RigidBodyDesc> bodies, const EntityRootTransform& sample,
                                          double dt, std::span<const float> attributes,
                                          std::span<BoneFrame> frames) const {
    assert(attributes.size() == bones.size() * kBoneAttributeFloats);
    const auto finite = [](auto value) { return std::isfinite(value); };
    if (!std::isfinite(dt)) return {InvalidInputReason::kNonFiniteDt};
    if (!std::ranges::all_of(sample.position, finite) || !std::ranges::all_of(sample.rotation, finite))
        return {InvalidInputReason::kNonFiniteRoot};
    for (size_t k = 0; k < attributes.size(); ++k)
        if (!std::isfinite(attributes[k]))
            return {InvalidInputReason::kNonFiniteAttribute, static_cast<int32_t>(k / kBoneAttributeFloats)};

    const BoneFrame root{};
    for (const auto i : writeback_bones) {
        const int parent_index = bones[i].parent_index;
        const auto& parent = parent_index < 0 ? root : frames[parent_index];
        const auto a = attributes.subspan(kBoneAttributeFloats * i, kBoneAttributeFloats);
        const float sx = a[6], sy = a[7], sz = a[8];
        auto& frame = frames[i];
        frame.zero_scale = parent.zero_scale || sx == 0 || sy == 0 || sz == 0;
        const bool local_neg = sx < 0 || sy < 0 || sz < 0;
        frame.negative_scale = !frame.zero_scale && (parent.negative_scale || local_neg);
        frame.negative_source = frame.negative_scale
                                    ? (parent.negative_scale ? parent.negative_source : static_cast<int32_t>(i))
                                    : -1;
        const bool local_uniform = sx > 0 && sx == sy && sy == sz;
        frame.uniform_scale = parent.uniform_scale && local_uniform;
        frame.nonuniform_source = frame.uniform_scale
                                      ? -1
                                      : (!parent.uniform_scale ? parent.nonuniform_source : static_cast<int32_t>(i));
        if (frame.zero_scale || frame.negative_scale) {
            frame.scale = 0;
            frame.min_scale = 0;
            frame.max_scale = 0;
            frame.range_source = -1;
        } else {
            const float local_min = std::min({sx, sy, sz});
            const float local_max = std::max({sx, sy, sz});
            frame.min_scale = parent.min_scale * local_min;
            frame.max_scale = parent.max_scale * local_max;
            if (local_uniform) {
                frame.scale = parent.scale * sx;
            } else {
                // Preserve volume for Mode 0 / Mode 2 bodies under positive non-uniform ancestor animation scales.
                frame.scale = static_cast<float>(parent.scale * std::cbrt(static_cast<double>(sx) *
                                                                          static_cast<double>(sy) *
                                                                          static_cast<double>(sz)));
            }
            const bool in_range = frame.min_scale >= 0.01f && frame.max_scale <= 100.f &&
                                  frame.scale >= 0.01f && frame.scale <= 100.f;
            frame.range_source = in_range ? -1 : (parent.range_source >= 0 ? parent.range_source : static_cast<int32_t>(i));
        }
        frame.hidden = parent.hides_children || (a[9] != 0 && a[10] != 0);
        frame.hides_children = parent.hides_children || a[10] != 0;
    }
    for (const auto& body : bodies) {
        if (body.bone_index < 0) continue;
        const auto& frame = frames[body.bone_index];
        if (frame.zero_scale) continue;
        if (frame.negative_scale) return {InvalidInputReason::kNegativeScale, frame.negative_source};
        if (frame.range_source >= 0) return {InvalidInputReason::kScaleOutOfRange, frame.range_source};
        if (body.mode == BodyMode::kPhysics && !frame.uniform_scale)
            return {InvalidInputReason::kNonUniformScale, frame.nonuniform_source};
    }
    return {};
}

namespace {
bool Representable(float value) {
    return value > 0 && std::isfinite(value);
}

bool Representable(JPH::Vec3Arg v) {
    return Representable(v.GetX()) && Representable(v.GetY()) && Representable(v.GetZ());
}

void CheckFinite(JPH::Vec3Arg v) {
    if (!std::isfinite(v.GetX()) || !std::isfinite(v.GetY()) || !std::isfinite(v.GetZ()))
        throw ConfigurationFailure{};
}

void CheckCenter(const AssetLayout& layout, const RigidBodyDesc& body) {
    if (body.bone_index < 0) return;
    const auto& bone = layout.bones[body.bone_index];
    CheckFinite(ToVec(bone.bind_pos_m) + ToQuat(bone.bind_rot_quat) * ToVec(body.local_pos));
}

void CheckMass(const RigidBodyDesc& body) {
    if (body.mode != BodyMode::kBone && !Representable(1.f / body.mass)) throw ConfigurationFailure{};
}

struct AnchorEnd {
    uint16_t joint;
    bool second;
};

std::vector<AnchorEnd> MovableEnds(const auto& joints, const std::vector<bool>& movable) {
    std::vector<AnchorEnd> result;
    for (uint16_t i = 0; i < joints.size(); ++i) {
        if (movable[joints[i].body_a]) result.push_back({i, false});
        if (movable[joints[i].body_b]) result.push_back({i, true});
    }
    return result;
}

void ResolveAnchors(auto& joints, std::span<const AnchorEnd> ends, std::span<const RigidBodyDesc> bodies) {
    for (const auto [i, second] : ends) {
        auto& joint = joints[i];
        auto& anchor = second ? joint.local_anchor_b : joint.local_anchor_a;
        const auto& body = bodies[second ? joint.body_b : joint.body_a];
        // The template used the pivot even on constant axes. Subtract the full center exactly once.
        const auto position = ToVec(anchor) - ToQuat(body.local_rot).Conjugated() * ToVec(body.local_pos);
        CheckFinite(position);
        anchor = ToArray(position);
    }
}
}  // namespace

PhysicsAsset::Data::Data(AssetDesc admitted)
    : layout(std::make_shared<AssetLayout>(admitted)),
      desc{admitted.gravity, std::move(admitted.bodies), std::move(admitted.joints), std::move(admitted.distance_joints)},
      shapes(desc.bodies.size()), mass_properties(desc.bodies.size()),
      base_inverse_inertia(desc.bodies.size(), JPH::Vec3::sZero()) {}

void PhysicsAsset::Data::BuildShape(size_t i) {
    const auto& body = desc.bodies[i];
    shapes[i] = MakeShape(body);
    if (body.mode == BodyMode::kBone) return;
    // Retain the shape's reference density when only the desired mass is pending.
    auto& mass = mass_properties[i];
    mass = shapes[i]->GetMassProperties();
    if (!Representable(mass.mMass) || !Representable(mass.mInertia.GetDiagonal3())) throw ConfigurationFailure{};
}

void PhysicsAsset::Data::FinishMass(size_t i) {
    const auto& body = desc.bodies[i];
    if (body.mode == BodyMode::kBone) return;
    auto& mass = mass_properties[i];
    mass.ScaleToMass(body.mass);
    // Principal axes are the local axes of every admitted primitive, including
    // zero-height capsules whose collision shape alone is a sphere.
    const auto base = mass.mInertia.GetDiagonal3();
    const float b = body.additional_inertia;
    const auto principal = base + JPH::Vec3(b, body.shape_type == ShapeType::kCapsule ? .25f * b : b, b);
    if (!Representable(base) || !Representable(principal)) throw ConfigurationFailure{};
    const auto inverse = principal.Reciprocal();
    if (!Representable(inverse)) throw ConfigurationFailure{};
    mass.mInertia.SetDiagonal3(principal);
    base_inverse_inertia[i] = inverse;
}

PhysicsAsset::PhysicsAsset(AssetDesc admitted) {
    if (!admitted.initial_slots.empty()) throw std::invalid_argument("Unresolved physics asset");
    auto data = std::make_unique<Data>(std::move(admitted));
    for (size_t i = 0; i < data->desc.bodies.size(); ++i) {
        CheckCenter(*data->layout, data->desc.bodies[i]);
        CheckMass(data->desc.bodies[i]);
        data->BuildShape(i);
        data->FinishMass(i);
    }
    data_ = std::move(data);
}

PhysicsAsset::PhysicsAsset(std::unique_ptr<const Data> resolved) : data_(std::move(resolved)) {}
PhysicsAsset::~PhysicsAsset() = default;
size_t PhysicsAsset::BoneCount() const { return Bones().size(); }
std::span<const BoneBindDesc> PhysicsAsset::Bones() const { return data_->layout->bones; }
std::span<const RigidBodyDesc> PhysicsAsset::Bodies() const { return data_->desc.bodies; }
size_t PhysicsAsset::ParameterCount() const { return data_->layout->slots.size(); }
std::span<const uint16_t> PhysicsAsset::DynamicBoneIndices() const { return data_->layout->dynamic_bones; }
std::span<const int32_t> PhysicsAsset::HardLimitChildren() const { return data_->layout->hard_limit_children; }

struct PhysicsTemplate::Data {
    explicit Data(AssetDesc admitted)
        : slots(std::move(admitted.initial_slots)), prototype(std::move(admitted)) {
        if (slots.empty()) throw std::invalid_argument("Physics template without initial slots");
        const auto& desc = prototype.desc;
        std::vector<bool> shape(desc.bodies.size()), mass(desc.bodies.size()), center(desc.bodies.size());
        for (const auto slot : slots) {
            switch (slot.field) {
                case InitialField::kShapeParameter: shape[slot.index] = true; break;
                case InitialField::kMass: mass[slot.index] = true; break;
                case InitialField::kLocalPosition: center[slot.index] = true; break;
                case InitialField::kRotationLimit: break;
            }
        }
        for (uint16_t i = 0; i < desc.bodies.size(); ++i) {
            if (center[i]) movable.push_back(i);
            else CheckCenter(*prototype.layout, desc.bodies[i]);
            if (!mass[i]) CheckMass(desc.bodies[i]);
            if (!shape[i]) prototype.BuildShape(i);
            if (shape[i] || mass[i]) pending.push_back(i);
            else prototype.FinishMass(i);
        }
        if (!movable.empty()) {
            joint_ends = MovableEnds(desc.joints, center);
            distance_ends = MovableEnds(desc.distance_joints, center);
        }
    }

    std::vector<InitialSlot> slots;
    PhysicsAsset::Data prototype;
    std::vector<uint16_t> pending, movable;
    std::vector<AnchorEnd> joint_ends, distance_ends;
};

PhysicsTemplate::PhysicsTemplate(AssetDesc admitted) : data_(std::make_unique<Data>(std::move(admitted))) {}
PhysicsTemplate::~PhysicsTemplate() = default;
size_t PhysicsTemplate::BoneCount() const { return Bones().size(); }
std::span<const BoneBindDesc> PhysicsTemplate::Bones() const { return data_->prototype.layout->bones; }
std::span<const RigidBodyDesc> PhysicsTemplate::Bodies() const { return data_->prototype.desc.bodies; }
size_t PhysicsTemplate::ParameterCount() const { return data_->prototype.layout->slots.size(); }
size_t PhysicsTemplate::InitialCount() const { return data_->slots.size(); }
std::span<const uint16_t> PhysicsTemplate::DynamicBoneIndices() const { return data_->prototype.layout->dynamic_bones; }
std::span<const int32_t> PhysicsTemplate::HardLimitChildren() const {
    return data_->prototype.layout->hard_limit_children;
}

InputDiagnostic PhysicsTemplate::ValidateInput(const EntityRootTransform& sample, double dt,
                                               std::span<const float> attributes) const {
    if (attributes.size() != BoneCount() * kBoneAttributeFloats) throw std::invalid_argument("Wrong attribute count");
    JPH::Array<BoneFrame> frames(BoneCount());
    const auto& prototype = data_->prototype;
    return prototype.layout->ValidateInput(prototype.desc.bodies, sample, dt, attributes, frames);
}

std::shared_ptr<const PhysicsAsset> PhysicsTemplate::Resolve(std::span<const float> values) const {
    if (values.size() != InitialCount()) throw std::invalid_argument("Wrong initial parameter count");
    auto result = std::make_unique<PhysicsAsset::Data>(data_->prototype);
    auto& desc = result->desc;
    for (size_t i = 0; i < values.size(); ++i) {
        const auto [field, index, axis] = data_->slots[i];
        switch (field) {
            case InitialField::kShapeParameter: desc.bodies[index].shape_params[axis] = values[i]; break;
            case InitialField::kLocalPosition: desc.bodies[index].local_pos[axis] = values[i]; break;
            case InitialField::kMass:
                desc.bodies[index].mass = values[i];
                CheckMass(desc.bodies[index]);
                break;
            case InitialField::kRotationLimit: desc.joints[index].rot_limit[axis] = values[i]; break;
        }
    }
    for (const auto i : data_->pending) {
        if (!result->shapes[i]) result->BuildShape(i);
        result->FinishMass(i);
    }
    for (const auto i : data_->movable) CheckCenter(*result->layout, desc.bodies[i]);
    ResolveAnchors(desc.joints, data_->joint_ends, desc.bodies);
    ResolveAnchors(desc.distance_joints, data_->distance_ends, desc.bodies);
    return std::shared_ptr<const PhysicsAsset>(new PhysicsAsset(std::move(result)));
}
}  // namespace ysm::physics
