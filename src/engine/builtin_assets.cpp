//
// Created by William on 2026-06-14.
//

#include "builtin_assets.h"

#include "asset_manager.h"
#include "assets/resources/model/model_types.h"

namespace Engine
{
static Assets::StaticModelHandle GetOrLoad(IAssetLoader* assetLoader, Assets::StaticModelHandle& cache, Assets::ProceduralParams params)
{
    if (!cache.IsValid()) {
        cache = assetLoader->LoadProceduralModel(params);
    }
    return cache;
}

Assets::StaticModelHandle BuiltinAssets::GetUnitQuad(IAssetLoader* assetLoader) { return GetOrLoad(assetLoader, unitQuad, Assets::PlaneParams{.sizeX = 1.0f, .sizeZ = 1.0f, .tilesX = 1, .tilesZ = 1}); }
Assets::StaticModelHandle BuiltinAssets::GetUnitDisk(IAssetLoader* assetLoader) { return GetOrLoad(assetLoader, unitDisk, Assets::RingParams{.outerRadius = 0.5f, .innerRadius = 0.0f, .slices = 128, .bDoubleSided = false}); }
Assets::StaticModelHandle BuiltinAssets::GetUnitCube(IAssetLoader* assetLoader) { return GetOrLoad(assetLoader, unitCube, Assets::BoxParams{.sizeX = 1.0f, .sizeY = 1.0f, .sizeZ = 1.0f}); }
Assets::StaticModelHandle BuiltinAssets::GetUnitSphere(IAssetLoader* assetLoader) { return GetOrLoad(assetLoader, unitSphere, Assets::SphereParams{.radius = 0.5f, .slices = 32, .stacks = 16}); }
Assets::StaticModelHandle BuiltinAssets::GetUnitCylinder(IAssetLoader* assetLoader) { return GetOrLoad(assetLoader, unitCylinder, Assets::CylinderParams{.radius = 0.5f, .height = 1.0f, .slices = 32, .bCapped = true}); }
Assets::StaticModelHandle BuiltinAssets::GetUnitCone(IAssetLoader* assetLoader) { return GetOrLoad(assetLoader, unitCone, Assets::ConeParams{.radius = 0.5f, .height = 1.0f, .slices = 32, .bCapped = true}); }
Assets::StaticModelHandle BuiltinAssets::GetUnitCapsule(IAssetLoader* assetLoader) { return GetOrLoad(assetLoader, unitCapsule, Assets::CapsuleParams{.radius = 0.25f, .height = 0.5f, .slices = 32, .rings = 8}); }
Assets::StaticModelHandle BuiltinAssets::GetUnitTorus(IAssetLoader* assetLoader) { return GetOrLoad(assetLoader, unitTorus, Assets::TorusParams{.ringRadius = 0.375f, .tubeRadius = 0.125f, .slices = 32, .stacks = 16}); }
Assets::StaticModelHandle BuiltinAssets::GetUnitHemisphere(IAssetLoader* assetLoader) { return GetOrLoad(assetLoader, unitHemisphere, Assets::HemisphereParams{.radius = 0.5f, .slices = 32, .stacks = 16}); }
Assets::StaticModelHandle BuiltinAssets::GetUnitTetrahedron(IAssetLoader* assetLoader) { return GetOrLoad(assetLoader, unitTetrahedron, Assets::TetrahedronParams{.radius = 0.5f}); }
Assets::StaticModelHandle BuiltinAssets::GetUnitOctahedron(IAssetLoader* assetLoader) { return GetOrLoad(assetLoader, unitOctahedron, Assets::OctahedronParams{.radius = 0.5f}); }
Assets::StaticModelHandle BuiltinAssets::GetUnitIcosahedron(IAssetLoader* assetLoader) { return GetOrLoad(assetLoader, unitIcosahedron, Assets::IcosahedronParams{.radius = 0.5f}); }
Assets::StaticModelHandle BuiltinAssets::GetUnitDodecahedron(IAssetLoader* assetLoader) { return GetOrLoad(assetLoader, unitDodecahedron, Assets::DodecahedronParams{.radius = 0.5f}); }
} // Engine
