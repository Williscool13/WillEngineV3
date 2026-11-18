//
// Created by William on 2026-11-18.
//

#ifndef WILL_ENGINE_SKINNED_MODEL_FORMAT_H
#define WILL_ENGINE_SKINNED_MODEL_FORMAT_H

#include <optional>

#include "core/containers/vector.h"
#include "core/types/math.h"
#include "model_format.h"

namespace Assets
{
constexpr uint32_t SKINNEDMODEL_VERSION = 1;
constexpr uint32_t MAX_SKIN_JOINTS = 256;
constexpr size_t ANIMATION_CLIP_NAME_LENGTH = 64;

/**
 * Four joints into the skin's joint list and their weights, summing to 255.
 */
struct SkinVertex
{
    uint8_t joints[4]{};
    uint8_t weights[4]{};
};
static_assert(sizeof(SkinVertex) == 8);

/**
 * A primitive's vertices in the model's vertex buffer, the template one deform slot reads.
 */
struct SkinnedPrimitiveRange
{
    uint32_t vertexOffset{0};
    uint32_t vertexCount{0};
};
static_assert(sizeof(SkinnedPrimitiveRange) == 8);

/**
 * Rotation, translation and uniform scale.
 */
struct JointTransform
{
    Quat rotation{1.0f, 0.0f, 0.0f, 0.0f};
    Vec3 translation{0.0f};
    float scale{1.0f};
};

struct SkinJoint
{
    JointTransform inverseBind{};
    // Index into the model's sorted nodes
    uint32_t node{~0u};
    uint32_t _pad{0};
};
static_assert(sizeof(SkinJoint) == 40);

enum class AnimationPath : uint8_t
{
    Translation,
    Rotation,
    Scale,
};

enum class AnimationInterpolation : uint8_t
{
    Linear,
    Step,
};

/**
 * Keys keyCount times from keyOffset; values from valueOffset, 3 floats per key for translation and scale, 4 (xyzw) for rotation.
 */
struct AnimationChannel
{
    uint32_t node{~0u};
    AnimationPath path{};
    AnimationInterpolation interpolation{};
    uint16_t _pad{0};
    uint32_t keyOffset{0};
    uint32_t keyCount{0};
    uint32_t valueOffset{0};
};
static_assert(sizeof(AnimationChannel) == 20);

struct AnimationClip
{
    char name[ANIMATION_CLIP_NAME_LENGTH]{};
    float duration{0.0f};
    uint32_t channelOffset{0};
    uint32_t channelCount{0};
};
static_assert(sizeof(AnimationClip) == ANIMATION_CLIP_NAME_LENGTH + 12);

/**
 * The static model's geometry sections, then skinVertices (one per vertex), primitiveRanges (one per primitive), joints, clips, channels, keyTimes and keyValues.
 */
struct WSkinnedModelHeader
{
    WStaticModelHeader geometry{};
    uint32_t version{SKINNEDMODEL_VERSION};
    // The geometry sections' layout
    uint32_t geometryVersion{STATICMODEL_VERSION};

    uint32_t skinVertexOffset{0};
    uint32_t primitiveRangeOffset{0};
    uint32_t jointOffset{0};
    uint32_t jointCount{0};
    uint32_t clipOffset{0};
    uint32_t clipCount{0};
    uint32_t channelOffset{0};
    uint32_t channelCount{0};
    uint32_t keyTimeOffset{0};
    uint32_t keyTimeCount{0};
    uint32_t keyValueOffset{0};
    uint32_t keyValueCount{0};
};

bool WriteWSkinnedModelHeader(Core::Vector<std::byte>& out, const WSkinnedModelHeader& header);

std::optional<WSkinnedModelHeader> ReadWSkinnedModelHeader(const void* data, uint64_t size);
std::optional<WSkinnedModelHeader> ReadWSkinnedModelHeader(const Core::Path& path);

/**
 * Reads the header without rejecting on version mismatch, for the asset generator to detect stale files.
 */
std::optional<WSkinnedModelHeader> ReadWSkinnedModelHeaderAnyVersion(const Core::Path& path);
} // Assets

#endif //WILL_ENGINE_SKINNED_MODEL_FORMAT_H
