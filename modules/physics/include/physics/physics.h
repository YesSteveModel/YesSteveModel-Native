#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <memory>
#include <optional>
#include <span>
#include <vector>

namespace ysm::physics {
using Float3 = std::array<float, 3>;
using Quaternion = std::array<float, 4>;
inline constexpr Quaternion kIdentityRotation{0, 0, 0, 1};
inline constexpr size_t kBoneAttributeFloats = 14;
inline constexpr size_t kBoneDeltaFloats = 7;

struct AllocatorHooks {
    void* (*allocate)(size_t);
    void* (*reallocate)(void*, size_t old_size, size_t new_size);
    void (*free)(void*);
    void* (*aligned_allocate)(size_t, size_t alignment);
    void (*aligned_free)(void*);
};

// The first call installs the process allocator before any asset or world is built.
void InitializePhysics(std::optional<AllocatorHooks> allocator = std::nullopt);

enum class BodyMode : uint8_t { kBone, kPhysics, kPhysicsBone };
enum class ShapeType : uint8_t { kNone, kSphere, kBox, kCapsule };
enum class RotationLimit : uint8_t { kSwingTwist, kCone };
enum class SpringMode : uint8_t { kStiffness, kFrequency };
enum class TargetPose : uint8_t { kRest, kAnimation };

struct BoneBindDesc {
    int32_t parent_index = -1;
    Float3 geom_pivot_px{};
    Float3 bind_pos_m{};
    Quaternion bind_rot_quat = kIdentityRotation;
    bool requires_uniform_scale = false;
};

struct RigidBodyDesc {
    int32_t bone_index = -1;
    int32_t immobile_ref_bone_index = -1;
    BodyMode mode = BodyMode::kPhysics;
    ShapeType shape_type = ShapeType::kSphere;
    uint8_t collision_group = 0;
    uint16_t non_collision_mask = 0;
    uint16_t non_collision_set = 0;
    Float3 shape_params{};
    Float3 local_pos{};
    Quaternion local_rot = kIdentityRotation;
    float mass = 1;
    float linear_decay_rate = 0;
    float angular_decay_rate = 0;
    float restitution = 0;
    float friction = 0;
    float gravity_scale = 1;
    float gravity_falloff = 0;
    float immobile = 0;
    bool disable_when_hidden = true;
};

struct JointDesc {
    uint16_t body_a = 0, body_b = 0;
    RotationLimit rot_limit_type = RotationLimit::kSwingTwist;
    SpringMode spring_mode = SpringMode::kStiffness;
    TargetPose target_pose = TargetPose::kRest;
    bool disable_collisions = false;
    Float3 local_anchor_a{}, local_anchor_b{};
    Quaternion local_frame_a = kIdentityRotation, local_frame_b = kIdentityRotation;
    Float3 trans_min{}, trans_max{};
    // Twist min/max, then pyramid Y min/max and Z min/max or cone half angle.
    std::array<float, 6> rot_limit{};
    Float3 lin_spring_p1{}, lin_spring_p2{}, ang_spring_p1{}, ang_spring_p2{};
};

struct DistanceJointDesc {
    uint16_t body_a = 0, body_b = 0;
    SpringMode spring_mode = SpringMode::kFrequency;
    bool disable_collisions = false;
    Float3 local_anchor_a{}, local_anchor_b{};
    float min_distance = 0, max_distance = 0;
    float spring_p1 = 0, spring_p2 = 0;
};

struct AssetDesc {
    Float3 gravity{0, -9.81f, 0};
    std::vector<BoneBindDesc> bones;
    std::vector<RigidBodyDesc> bodies;
    std::vector<JointDesc> joints;
    std::vector<DistanceJointDesc> distance_joints;
};

class PhysicsAsset {
   public:
    explicit PhysicsAsset(AssetDesc admitted);
    ~PhysicsAsset();
    [[nodiscard]] size_t BoneCount() const;
    [[nodiscard]] std::span<const uint16_t> DynamicBoneIndices() const;

   private:
    friend class PhysicsWorld;
    struct Data;
    std::unique_ptr<const Data> data_;
};

struct WorldConfig {
    std::optional<uint32_t> max_body_pairs, max_contact_constraints;
};

struct EntityRootTransform {
    std::array<double, 3> position{};
    Quaternion rotation = kIdentityRotation;
};

enum class SampleAction : uint8_t { kHold, kReuse, kReset, kAdvance };
enum class StepResult : uint8_t { kOk, kSkipped, kReset, kInvalidInput, kSolverFault };
enum class BodyDisableReason : uint8_t { kNone, kHidden, kZeroScale };
enum class InvalidInputReason : uint8_t {
    kNone,
    kNonFiniteDt,
    kNonFiniteRoot,
    kNonFiniteAttribute,
    kInvalidDtRange,
    kNegativeScale,
    kScaleOutOfRange,
    kNonUniformScale
};

struct InputDiagnostic {
    InvalidInputReason reason = InvalidInputReason::kNone;
    int32_t bone_index = -1;
};

struct DebugBody {
    BodyMode mode;
    ShapeType shape_type;
    Float3 shape_params, position;
    Quaternion rotation;
    BodyDisableReason disable_reason;
    float effective_scale;
};

struct DebugJoint {
    uint16_t body_a, body_b;
    RotationLimit limit;
    Float3 anchor_a, anchor_b;
    Quaternion frame_a;
    Float3 animation_target_axis;
    bool enabled;
    int32_t hard_limit_child;
    float twist, swing_y, swing_z, axis_angle;
};

struct DebugDistanceJoint {
    uint16_t body_a, body_b;
    Float3 anchor_a, anchor_b;
    float min_distance, max_distance;
    bool enabled;
};

struct DebugContacts {
    bool sampled;
    // Each author body owns a row of ceil(body_count / 64) words in both tables.
    std::vector<uint64_t> observed, touching;
};

struct DebugSnapshot {
    std::vector<DebugBody> bodies;
    std::vector<DebugJoint> joints;
    std::vector<DebugDistanceJoint> distance_joints;
    std::optional<DebugContacts> contacts;
};

class WorldCreationFailure final : public std::exception {
   public:
    const char* what() const noexcept override { return "Physics body could not acquire a slot"; }
};

class PhysicsWorld {
   public:
    explicit PhysicsWorld(std::shared_ptr<const PhysicsAsset> asset, WorldConfig config = {});
    ~PhysicsWorld();

    // Authoritative preorder, 14 floats per bone. Output has 7 floats per dynamic
    // bone and is committed only on kOk or kReset. The host chooses the action.
    StepResult Process(SampleAction action, const EntityRootTransform& root, double dt,
                       std::span<const float> bone_attributes, std::span<float> packed_output);
    [[nodiscard]] InputDiagnostic LastInvalidInput() const;
    // The caller must hold the world's execution window outside Process.
    void SetDebugContactCapture(bool enabled);
    [[nodiscard]] DebugSnapshot ReadDebugSnapshot() const;

   private:
    friend struct WorldAccess;

    // TODO
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}  // namespace ysm::physics
