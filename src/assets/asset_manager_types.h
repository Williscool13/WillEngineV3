//
// Created by William on 2025-12-22.
//

#ifndef WILL_ENGINE_ASSET_MANAGER_TYPES_H
#define WILL_ENGINE_ASSET_MANAGER_TYPES_H
#include "core/memory/handle.h"

namespace Audio
{
struct WillAudio;
}

namespace Assets
{
struct StaticModel;
struct SkinnedModel;
struct Sampler;
struct Texture;
struct Cubemap;
struct TextureArray;
struct Font;
struct PhysicsColliderAsset;

using StaticModelHandle = Core::Handle<StaticModel>;
using SkinnedModelHandle = Core::Handle<SkinnedModel>;
using TextureHandle = Core::Handle<Texture>;
using SamplerHandle = Core::Handle<Sampler>;
using CubemapHandle = Core::Handle<Cubemap>;
using TextureArrayHandle = Core::Handle<TextureArray>;
using AudioHandle = Core::Handle<Audio::WillAudio>;
using FontHandle = Core::Handle<Font>;
using PhysicsColliderHandle = Core::Handle<PhysicsColliderAsset>;
}

#endif //WILL_ENGINE_ASSET_MANAGER_TYPES_H