//
// Created by William on 2026-06-14.
//

#ifndef WILL_ENGINE_BUILTIN_ASSETS_H
#define WILL_ENGINE_BUILTIN_ASSETS_H

#include "assets/asset_manager_types.h"

namespace Engine
{
class IAssetLoader;

/**
 * Owns engine-provided built-in assets that are generated on demand rather than authored on disk. Handles are loaded lazily on first request and kept resident for the engine's lifetime.
 * Currently primitive meshes, built-in textures, and similar are expected to live here as it grows.
 * Lazy-loaded.
 */
class BuiltinAssets
{
public:
    Assets::StaticModelHandle GetUnitQuad(IAssetLoader* assetLoader); // 1x1 XZ plane, +Y normal

    Assets::StaticModelHandle GetUnitDisk(IAssetLoader* assetLoader);

    Assets::StaticModelHandle GetUnitCube(IAssetLoader* assetLoader);

    Assets::StaticModelHandle GetUnitSphere(IAssetLoader* assetLoader);

    Assets::StaticModelHandle GetUnitCylinder(IAssetLoader* assetLoader);

    Assets::StaticModelHandle GetUnitCone(IAssetLoader* assetLoader);

    Assets::StaticModelHandle GetUnitCapsule(IAssetLoader* assetLoader);

    Assets::StaticModelHandle GetUnitTorus(IAssetLoader* assetLoader);

    Assets::StaticModelHandle GetUnitHemisphere(IAssetLoader* assetLoader);

    Assets::StaticModelHandle GetUnitTetrahedron(IAssetLoader* assetLoader);

    Assets::StaticModelHandle GetUnitOctahedron(IAssetLoader* assetLoader);

    Assets::StaticModelHandle GetUnitIcosahedron(IAssetLoader* assetLoader);

    Assets::StaticModelHandle GetUnitDodecahedron(IAssetLoader* assetLoader);

private:
    Assets::StaticModelHandle unitQuad{};
    Assets::StaticModelHandle unitDisk{};
    Assets::StaticModelHandle unitCube{};
    Assets::StaticModelHandle unitSphere{};
    Assets::StaticModelHandle unitCylinder{};
    Assets::StaticModelHandle unitCone{};
    Assets::StaticModelHandle unitCapsule{};
    Assets::StaticModelHandle unitTorus{};
    Assets::StaticModelHandle unitHemisphere{};
    Assets::StaticModelHandle unitTetrahedron{};
    Assets::StaticModelHandle unitOctahedron{};
    Assets::StaticModelHandle unitIcosahedron{};
    Assets::StaticModelHandle unitDodecahedron{};
};
} // Engine

#endif //WILL_ENGINE_BUILTIN_ASSETS_H
