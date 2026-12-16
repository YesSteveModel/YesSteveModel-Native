#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <memory>
#include <optional>
#include <span>
#include <vector>

#include <pimpl.h>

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

enum class ParameterField : uint8_t {
    kGravity,
    kBodyActive, kGravityScale, kGravityFalloff, kImmobile, kFriction, kRestitution,
    kLinearDecayRate, kAngularDecayRate,
    kJointActive, kTargetPose, kConeHalfAngle, kLinearSpringP1, kLinearSpringP2, kAngularSpringP1, kAngularSpringP2,
    kDistanceActive, kMinDistance, kMaxDistance, kDistanceSpringP1, kDistanceSpringP2
};

// The field selects the object table. Gravity always binds all three axes at
// index zero. Scalar fields use axis zero. Each destination occurs at most once.
struct ParameterSlot {
    ParameterField field;
    uint16_t index = 0;
    uint8_t axis = 0;
};

enum class InitialField : uint8_t { kShapeParameter, kLocalPosition, kMass, kRotationLimit };

// axis indexes shape_params, local_pos or rot_limit directly. Mass uses zero.
struct InitialSlot {
    InitialField field;
    uint16_t index;
    uint8_t axis = 0;
};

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
    bool active = true;
    float additional_inertia = 0;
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
    bool active = true;
    TargetPose limit_pose = TargetPose::kRest;
};

struct DistanceJointDesc {
    uint16_t body_a = 0, body_b = 0;
    SpringMode spring_mode = SpringMode::kFrequency;
    bool disable_collisions = false;
    Float3 local_anchor_a{}, local_anchor_b{};
    float min_distance = 0, max_distance = 0;
    float spring_p1 = 0, spring_p2 = 0;
    bool active = true;
};

struct AssetDesc {
    Float3 gravity{0, -9.81f, 0};
    std::vector<BoneBindDesc> bones;
    std::vector<RigidBodyDesc> bodies;
    std::vector<JointDesc> joints;
    std::vector<DistanceJointDesc> distance_joints;
    std::vector<ParameterSlot> slots;
    std::vector<InitialSlot> initial_slots;
};

class ConfigurationFailure final : public std::exception {
   public:
    const char* what() const noexcept override { return "Unrepresentable physics configuration"; }
};

class PhysicsAsset {
   public:
    // Only complete descriptors can be used to construct a world.
    explicit PhysicsAsset(AssetDesc admitted);
    ~PhysicsAsset();
    [[nodiscard]] size_t BoneCount() const;
    [[nodiscard]] std::span<const BoneBindDesc> Bones() const;
    [[nodiscard]] std::span<const RigidBodyDesc> Bodies() const;
    [[nodiscard]] size_t ParameterCount() const;
    [[nodiscard]] std::span<const uint16_t> DynamicBoneIndices() const;
    // One body index per six-DOF joint. Auxiliary joints have no unique child (-1).
    [[nodiscard]] std::span<const int32_t> HardLimitChildren() const;

   private:
    friend class PhysicsTemplate;
    friend class PhysicsWorld;
    struct Data;
    explicit PhysicsAsset(std::unique_ptr<const Data> resolved);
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
enum class BodyDisableReason : uint8_t { kNone, kHidden, kZeroScale, kAuthor };
enum class ConstraintDisableReason : uint8_t { kNone, kAuthor, kEndpoint };
enum class InvalidInputReason : uint8_t {
    kNone,
    kNonFiniteDt,
    kNonFiniteRoot,
    kNonFiniteAttribute,
    kInvalidDtRange,
    kNegativeScale,
    kScaleOutOfRange,
    kNonUniformScale,
    kNonFiniteParameter
};

struct InputDiagnostic {
    InvalidInputReason reason = InvalidInputReason::kNone;
    int32_t bone_index = -1;
};

// Immutable. The caller supplies at least one initial slot and expresses
// anchors on movable centers relative to the bone pivot, in body axes.
class PhysicsTemplate {
   public:
    explicit PhysicsTemplate(AssetDesc admitted);
    ~PhysicsTemplate();
    [[nodiscard]] size_t BoneCount() const;
    [[nodiscard]] std::span<const BoneBindDesc> Bones() const;
    // Only use the static layout. Fields bound to initial slots are placeholders.
    [[nodiscard]] std::span<const RigidBodyDesc> Bodies() const;
    [[nodiscard]] size_t ParameterCount() const;
    [[nodiscard]] size_t InitialCount() const;
    [[nodiscard]] std::span<const uint16_t> DynamicBoneIndices() const;
    [[nodiscard]] std::span<const int32_t> HardLimitChildren() const;
    // Same checks as Hold before a complete configuration is available.
    [[nodiscard]] InputDiagnostic ValidateInput(const EntityRootTransform& root, double dt,
                                                std::span<const float> attributes) const;
    // Borrows an admitted batch in initial_slots order. ConfigurationFailure
    // rejects this installation only. The result can outlive the template.
    [[nodiscard]] std::shared_ptr<const PhysicsAsset> Resolve(std::span<const float> values) const;

   private:
    struct Data;
    std::unique_ptr<const Data> data_;
};

struct DebugBody {
    BodyMode mode;
    ShapeType shape_type;
    Float3 shape_params, position;
    Quaternion rotation;
    BodyDisableReason disable_reason;
    float effective_scale;
    bool active;
    float gravity_scale, gravity_falloff, immobile, linear_decay_rate, angular_decay_rate;
    float friction, restitution;
    float mass;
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
    ConstraintDisableReason disable_reason;
    bool active;
    TargetPose target_pose;
    float cone_half_angle;
    Float3 lin_spring_p1, lin_spring_p2, ang_spring_p1, ang_spring_p2;
    Float3 target_position_cs;
    Quaternion target_rotation_cs;
    std::array<float, 6> rot_limit;
    bool translation_locked;
};

struct DebugDistanceJoint {
    uint16_t body_a, body_b;
    Float3 anchor_a, anchor_b;
    float min_distance, max_distance;
    bool enabled;
    ConstraintDisableReason disable_reason;
    bool active;
    float spring_p1, spring_p2;
};

struct DebugContacts {
    bool sampled;
    // Each author body owns a row of ceil(body_count / 64) words in both tables.
    std::vector<uint64_t> observed, touching;
};

struct DebugSnapshot {
    Float3 gravity;
    std::vector<DebugBody> bodies;
    std::vector<DebugJoint> joints;
    std::vector<DebugDistanceJoint> distance_joints;
    std::optional<DebugContacts> contacts;
    // Recording only, in body order. Inactive and kinematic bodies have no value (NaN).
    std::vector<float> gravity_factors;
};

class WorldCreationFailure final : public std::exception {
   public:
    const char* what() const noexcept override { return "Physics body could not acquire a slot"; }
};

class PhysicsWorld {
   public:
    explicit PhysicsWorld(std::shared_ptr<const PhysicsAsset> asset, WorldConfig config = {});
    ~PhysicsWorld();

    // Jolt retains the address of the embedded step listener.
    PhysicsWorld(const PhysicsWorld&) = delete;
    PhysicsWorld& operator=(const PhysicsWorld&) = delete;
    PhysicsWorld(PhysicsWorld&&) = delete;
    PhysicsWorld& operator=(PhysicsWorld&&) = delete;

    // Authoritative preorder, 14 floats per bone. Output has 7 floats per dynamic
    // bone and is committed only on kOk or kReset. The host chooses the action.
    // Reset and Advance borrow a complete, admitted batch in AssetDesc::slots
    // order. Values use descriptor units, switches and target use 0 or 1.
    // Hold and Reuse take no parameters. Invalid input requires a new Reset.
    StepResult Process(SampleAction action, const EntityRootTransform& root, double dt,
                       std::span<const float> bone_attributes, std::span<float> packed_output,
                       std::span<const float> parameters = {});
    [[nodiscard]] InputDiagnostic LastInvalidInput() const;
    // The caller must hold the world's execution window outside Process.
    void SetDebugContactCapture(bool enabled);
    // Only publish after a completed Reset / Advance or its successful Reuse.
    // Recording needs this sample's pure animation before the next Process call.
    [[nodiscard]] DebugSnapshot ReadDebugSnapshot(bool recording = false) const;

   private:
    friend struct WorldAccess;
    YSM_PIMPL_DECLARE_ALIGN(Impl, 2048, 16)
};
}  // namespace ysm::physics
