//
// Created by William on 2026-03-14.
//

#include "procedural_model_load_slot.h"

#include "assets/asset_load_config.h"
#include "core/math/constants.h"
#include "core/overloaded.h"
#include "assets/resources/model/static_model.h"
#include "assets/resources/model/spline_shards.h"
#include "core/math/spline_frames.h"
#include "render/resource_manager.h"
#include "render/shaders/constants_interop.h"
#include "render/vulkan/vk_context.h"
#include "render/vulkan/vk_utils.h"
#include "tracy/Tracy.hpp"

#include <algorithm>
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/constants.hpp>
#include <mutex>

#include "assets/asset_load_utils.h"
#include "assets/meshlet_lods.h"
#include "render/render_utils.h"
#include "core/containers/heap_array.h"
#include "core/memory/memory_manager.h"
#include "par/par_shapes.h"
#include "par/par_shapes_ext.h"
#include "meshoptimizer/src/meshoptimizer.h"
#include "text3d_geometry.h"
#include "procedural_geometry.h"

namespace Assets
{
ProceduralModelLoadSlot::ProceduralModelLoadSlot() = default;

ProceduralModelLoadSlot::~ProceduralModelLoadSlot()
{
    if (uploadCompleteSemaphore != VK_NULL_HANDLE) {
        vkDestroySemaphore(context->device, uploadCompleteSemaphore, context->HostAllocCallbacks());
    }
    transferSubmit.Destroy(context);
    graphicsSubmit.Destroy(context);
}

void ProceduralModelLoadSlot::Initialize(
    enki::TaskScheduler* _scheduler,
    Render::VulkanContext* _context,
    Render::ResourceManager* _resourceManager,
    Core::MemoryManager* _memoryManager,
    Core::InlineFunction<void(VkCommandBuffer cmd, VkFence fence, std::binary_semaphore* completionSignal, VkSemaphore signalSemaphore)> transferDispatchCallback,
    Core::InlineFunction<void(VkCommandBuffer cmd, VkFence fence, std::binary_semaphore* completionSignal, VkSemaphore waitSemaphore)> graphicsDispatchCallback,
    Core::InlineFunction<void(bool success, ProceduralModelSlotHandle slotHandle)> notifyCallback)
{
    scheduler = _scheduler;
    context = _context;
    resourceManager = _resourceManager;
    memoryManager = _memoryManager;
    _requestTransferDispatchCallback = std::move(transferDispatchCallback);
    _requestGraphicsDispatchCallback = std::move(graphicsDispatchCallback);
    _notifyCallback = std::move(notifyCallback);

    VkSemaphoreCreateInfo semaphoreInfo = Render::VkHelpers::SemaphoreCreateInfo();
    VK_CHECK(vkCreateSemaphore(context->device, &semaphoreInfo, context->HostAllocCallbacks(), &uploadCompleteSemaphore));

    transferSubmit.Initialize(context, context->transferQueueFamily);
    graphicsSubmit.Initialize(context, context->graphicsQueueFamily);
}

void ProceduralModelLoadSlot::Launch(
    ProceduralModelSlotHandle _slotHandle,
    UploadStaging* _uploadStaging,
    Assets::StaticModel* _outputModel)
{
    slotHandle = _slotHandle;
    uploadStaging = _uploadStaging;
    outputModel = _outputModel;

    if (!task.GetIsComplete()) {
        scheduler->WaitforTask(&task);
    }
    task.loadSlot = this;
    scheduler->AddTaskSetToPipe(&task);
}

void ProceduralModelLoadSlot::Clear()
{
    slotHandle = {};
    outputModel = nullptr;
    uploadStaging = nullptr;

    // RAII dealloc
    rawData = {};
    blasTransients = {};
}

void ProceduralModelLoadSlot::GenerateModelTask::ExecuteRange(enki::TaskSetPartition range, uint32_t threadNum)
{
    if (!loadSlot->GenerateGeometry()) {
        loadSlot->_notifyCallback(false, loadSlot->slotHandle);
        loadSlot->Clear();
        return;
    }
    const bool bDeformTemplate = loadSlot->outputModel->moduleParams == nullptr && !loadSlot->outputModel->proceduralRepeat.IsActive() &&
                                 std::holds_alternative<Assets::TubeParams>(loadSlot->outputModel->proceduralParams);
    Assets::ExpandLodIndices(loadSlot->memoryManager, loadSlot->rawData, loadSlot->outputModel->modelData.lodIndices, bDeformTemplate);
    loadSlot->outputModel->modelData.bLocalLodIndices = bDeformTemplate;

    if (!loadSlot->AllocateGPUResources()) {
        loadSlot->_notifyCallback(false, loadSlot->slotHandle);
        loadSlot->Clear();
        return;
    }

    loadSlot->PrepareUploadData();

#ifdef WDEBUG
    Render::TrackGeometryLoadBegin(loadSlot->transferSubmit.cmd, loadSlot->graphicsSubmit.cmd,
                                   loadSlot->outputModel->modelData.vertexPositionAllocation.offset, loadSlot->rawData.vertices.Size() * sizeof(VertexPosition),
                                   loadSlot->outputModel->modelData.indexAllocation.offset, (loadSlot->rawData.indices.Size() + loadSlot->rawData.lodIndices.Size()) * sizeof(uint32_t),
                                   loadSlot->outputModel->name.c_str());
#endif

    VkCommandBuffer cmd = loadSlot->transferSubmit.cmd;
    VkFence fence = loadSlot->transferSubmit.fence;
    VkSemaphore uploadCompleteSemaphore = loadSlot->uploadCompleteSemaphore;

    auto submitAndWait = [&](bool reset) {
        ZoneScopedN("SubmitAndWait");

        VK_CHECK(vkEndCommandBuffer(cmd));
        std::binary_semaphore done(0);
        loadSlot->_requestTransferDispatchCallback(cmd, fence, &done, VK_NULL_HANDLE);
        done.acquire();
        VK_CHECK(vkWaitForFences(loadSlot->context->device, 1, &fence, VK_TRUE, UINT64_MAX));

        if (reset) {
            VK_CHECK(vkResetFences(loadSlot->context->device, 1, &fence));
            VK_CHECK(vkResetCommandBuffer(cmd, 0));

            VkCommandBufferBeginInfo beginInfo = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
            VK_CHECK(vkBeginCommandBuffer(cmd, &beginInfo));
        }
    };

    VkCommandBufferBeginInfo beginInfo = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    VK_CHECK(vkBeginCommandBuffer(cmd, &beginInfo));

    loadSlot->UploadGeometry(cmd, submitAndWait);

    VK_CHECK(vkEndCommandBuffer(cmd));
    std::binary_semaphore done(0);
    loadSlot->_requestTransferDispatchCallback(cmd, fence, &done, uploadCompleteSemaphore);
    done.acquire();
    VK_CHECK(vkWaitForFences(loadSlot->context->device, 1, &fence, VK_TRUE, UINT64_MAX));

    loadSlot->transferSubmit.Reset(loadSlot->context);

    // Build BLAS on graphics queue (requires transfer ownership acquire first)
    {
        VkCommandBuffer graphicsCmd = loadSlot->graphicsSubmit.cmd;
        VkFence graphicsFence = loadSlot->graphicsSubmit.fence;

        VkCommandBufferBeginInfo graphicsBeginInfo = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        VK_CHECK(vkBeginCommandBuffer(graphicsCmd, &graphicsBeginInfo));

        VkSemaphore waitSemaphore = uploadCompleteSemaphore;
        auto graphicsSubmitAndWait = [&](bool reset) {
            ZoneScopedN("GraphicsSubmitAndWait");
            VK_CHECK(vkEndCommandBuffer(graphicsCmd));
            std::binary_semaphore done(0);
            loadSlot->_requestGraphicsDispatchCallback(graphicsCmd, graphicsFence, &done, waitSemaphore);
            waitSemaphore = VK_NULL_HANDLE;
            done.acquire();
            VK_CHECK(vkWaitForFences(loadSlot->context->device, 1, &graphicsFence, VK_TRUE, UINT64_MAX));
            if (reset) {
                VK_CHECK(vkResetFences(loadSlot->context->device, 1, &graphicsFence));
                VK_CHECK(vkResetCommandBuffer(graphicsCmd, 0));
                VkCommandBufferBeginInfo restartInfo = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
                VK_CHECK(vkBeginCommandBuffer(graphicsCmd, &restartInfo));
            }
        };

        const bool bBlasBuilt = loadSlot->BuildBLAS(graphicsCmd, graphicsSubmitAndWait);

        loadSlot->graphicsSubmit.Reset(loadSlot->context);

#ifdef WDEBUG
        Render::TrackGeometryLoadEnd(cmd);
#endif
        loadSlot->_notifyCallback(bBlasBuilt, loadSlot->slotHandle);
    }
}

bool ProceduralModelLoadSlot::GenerateGeometry()
{
    ZoneScopedN("GenerateGeometry");

    if (outputModel->text3DParams != nullptr) {
        return GenerateText3D(*outputModel->text3DParams);
    }

    if (outputModel->splineParams != nullptr) {
        return GenerateSpline(*outputModel->splineParams);
    }

    if (outputModel->moduleParams != nullptr) {
        return GenerateModule(*outputModel->moduleParams);
    }

    if (outputModel->proceduralRepeat.IsActive()) {
        return GenerateRepeated(outputModel->proceduralParams, outputModel->proceduralRepeat);
    }

    return GenerateShapeVariant(outputModel->proceduralParams);
}

bool ProceduralModelLoadSlot::GenerateRepeated(Assets::ProceduralParams& params, const Assets::ProceduralRepeat& repeat)
{
    ZoneScopedN("GenerateRepeated");

    Core::Vector<Assets::FullVertex> vertices(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel);
    Core::Vector<uint32_t> indices(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel);
    moduleSinkVertices = &vertices;
    moduleSinkIndices = &indices;
    const bool bOk = GenerateShapeVariant(params);
    moduleSinkVertices = nullptr;
    moduleSinkIndices = nullptr;
    if (!bOk || vertices.IsEmpty()) { return false; }

    const size_t baseVertexCount = vertices.Size();
    const size_t baseIndexCount = indices.Size();
    const int32_t count = repeat.Total();
    vertices.Reserve(baseVertexCount * count);
    indices.Reserve(baseIndexCount * count);
    for (int32_t k = 1; k < count; ++k) {
        const Vec3 offset = repeat.Offset(k);
        const auto indexBase = static_cast<uint32_t>(baseVertexCount * k);
        for (size_t i = 0; i < baseVertexCount; ++i) {
            Assets::FullVertex v = vertices[i];
            v.position += offset;
            vertices.PushBack(v);
        }
        for (size_t i = 0; i < baseIndexCount; ++i) {
            indices.PushBack(indices[i] + indexBase);
        }
    }

    return FinalizeGeometry(Core::Span<const Assets::FullVertex>(vertices.Data(), vertices.Size()), Core::Span<const uint32_t>(indices.Data(), indices.Size()));
}

bool ProceduralModelLoadSlot::GenerateShapeVariant(Assets::ProceduralParams& params)
{
    bool bSuccess = false;
    std::visit(Core::overloaded{
                   [](std::monostate) {},
                   [&](const Assets::StaircaseParams& p) { bSuccess = GenerateStaircase(p); },
                   [&](const Assets::BoxParams& p) { bSuccess = GenerateBox(p); },
                   [&](const Assets::CylinderParams& p) { bSuccess = GenerateCylinder(p); },
                   [&](const Assets::CapsuleParams& p) { bSuccess = GenerateCapsule(p); },
                   [&](const Assets::TorusParams& p) { bSuccess = GenerateTorus(p); },
                   [&](const Assets::ArchParams& p) { bSuccess = GenerateArch(p); },
                   [&](const Assets::WedgeParams& p) { bSuccess = GenerateWedge(p); },
                   [&](const Assets::ConeParams& p) { bSuccess = GenerateCone(p); },
                   [&](const Assets::DoorParams& p) { bSuccess = GenerateDoor(p); },
                   [&](const Assets::PlaneParams& p) { bSuccess = GeneratePlane(p); },
                   [&](const Assets::SphereParams& p) { bSuccess = GenerateSphere(p); },
                   [&](const Assets::SubdividedSphereParams& p) { bSuccess = GenerateSubdividedSphere(p); },
                   [&](const Assets::HemisphereParams& p) { bSuccess = GenerateHemisphere(p); },
                   [&](const Assets::PipeParams& p) { bSuccess = GeneratePipe(p); },
                   [&](const Assets::TetrahedronParams& p) { bSuccess = GenerateTetrahedron(p); },
                   [&](const Assets::OctahedronParams& p) { bSuccess = GenerateOctahedron(p); },
                   [&](const Assets::IcosahedronParams& p) { bSuccess = GenerateIcosahedron(p); },
                   [&](const Assets::DodecahedronParams& p) { bSuccess = GenerateDodecahedron(p); },
                   [&](const Assets::KleinBottleParams& p) { bSuccess = GenerateKleinBottle(p); },
                   [&](const Assets::TrefoilKnotParams& p) { bSuccess = GenerateTrefoilKnot(p); },
                   [&](const Assets::CurvedRampParams& p) { bSuccess = GenerateCurvedRamp(p); },
                   [&](const Assets::BowlParams& p) { bSuccess = GenerateBowl(p); },
                   [&](const Assets::SpiralStaircaseParams& p) { bSuccess = GenerateSpiralStaircase(p); },
                   [&](const Assets::RingParams& p) { bSuccess = GenerateRing(p); },
                   [&](const Assets::WallParams& p) { bSuccess = GenerateWall(p); },
                   [&](const Assets::LatticeParams& p) { bSuccess = GenerateLattice(p); },
                   [&](const Assets::CorrugatedPanelParams& p) { bSuccess = GenerateCorrugatedPanel(p); },
                   [&](const Assets::TerraceParams& p) { bSuccess = GenerateTerrace(p); },
                   [&](const Assets::PyramidParams& p) { bSuccess = GeneratePyramid(p); },
                   [&](const Assets::SlantedBeamParams& p) { bSuccess = GenerateSlantedBeam(p); },
                   [&](const Assets::PilasterParams& p) { bSuccess = GeneratePilaster(p); },
                   [&](const Assets::CofferedSlabParams& p) { bSuccess = GenerateCofferedSlab(p); },
                   [&](const Assets::TubeParams& p) { bSuccess = GenerateTube(p); },
               }, params);
    return bSuccess;
}

bool ProceduralModelLoadSlot::GenerateText3D(const Assets::Text3DParams& p)
{
    ZoneScopedN("GenerateText3D");

    if (p.font == nullptr) { return false; }

    Core::Vector<Assets::FullVertex> vertices(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel);
    Core::Vector<uint32_t> indices(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel);
    if (!BuildText3DGeometry(*p.font, p, memoryManager->AssetsScratch(), vertices, indices)) {
        return false;
    }

    return FinalizeGeometry(Core::Span<const Assets::FullVertex>(vertices.Data(), vertices.Size()), Core::Span<const uint32_t>(indices.Data(), indices.Size()));
}

bool ProceduralModelLoadSlot::GenerateStaircase(const Assets::StaircaseParams& p)
{
    ZoneScopedN("GenerateStaircase");

    if (p.stepCount <= 0) return false;
    if (Assets::StaircaseIsSlab(p) || Assets::StaircaseHasSideWalls(p) || p.stepChamfer > 0.0f || Assets::StaircaseIsSkewed(p)) { return GenerateStaircaseDetailed(p); }

    par_shapes_mesh* merged = par_shapes_create_staircase(p.stepCount, p.width, Assets::StaircaseTotalDepth(p),p.totalHeight, p.bSpecifyStepHeight ? p.stepHeight : 0.0f, p.bIsClosed ? 1 : 0);

    if (!merged) { return false; }

    par_shapes_unweld(merged, true);
    par_shapes_compute_normals(merged);

    // Convert to engine vertex format
    Core::HeapArray<Assets::FullVertex> vertices(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel, merged->npoints);
    for (int32_t i = 0; i < merged->npoints; ++i) {
        const Vec3 pos = {merged->points[i * 3 + 0], merged->points[i * 3 + 1], merged->points[i * 3 + 2]};
        const Vec3 n = merged->normals ? Vec3(merged->normals[i * 3 + 0], merged->normals[i * 3 + 1], merged->normals[i * 3 + 2]) : Vec3(0, 1, 0);

        // World-space triplanar UV (1 unit = 1 world unit)
        const Vec3 absN = glm::abs(n);
        float u, v;
        if (absN.y >= absN.x && absN.y >= absN.z) {
            u = (n.y > 0.0f) ? -pos.x : pos.x;
            v = pos.z;
        } // tread / bottom
        else if (absN.x >= absN.z) {
            u = (n.x > 0.0f) ? -pos.z : pos.z;
            v = pos.y;
        } // cap faces
        else {
            u = (n.z < 0.0f) ? -pos.x : pos.x;
            v = pos.y;
        } // riser / back wall

        vertices[i].position = pos;
        vertices[i].normal = n;
        vertices[i].uv = {u, v};
        vertices[i].tangent = {1.0f, 0.0f, 0.0f, 1.0f};
        vertices[i].color = {1.0f, 1.0f, 1.0f, 1.0f};
    }

    Core::HeapArray<uint32_t> indices(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel, merged->ntriangles * 3);
    for (int32_t i = 0; i < merged->ntriangles * 3; ++i) {
        indices[i] = static_cast<uint32_t>(merged->triangles[i]);
    }

    par_shapes_free_mesh(merged);

    return FinalizeGeometry(vertices, indices);
}

static constexpr uint32_t PROCEDURAL_LOD_MIN_TRIANGLES = 2048;

static uint32_t ProceduralLodLevels(size_t indexCount)
{
    return indexCount / 3 >= PROCEDURAL_LOD_MIN_TRIANGLES ? LOD_COUNT : 1;
}

struct LodSizes
{
    size_t meshlets{0};
    size_t meshletVertices{0};
    size_t meshletTriangles{0};
};

static LodSizes SumLodSizes(const MeshletLods& lods, uint32_t levelCount)
{
    LodSizes sizes;
    for (uint32_t lod = 0; lod < levelCount; ++lod) {
        sizes.meshlets += lods[lod].meshletCount;
        sizes.meshletVertices += lods[lod].meshletVertexCount;
        sizes.meshletTriangles += lods[lod].meshletTriangleCount;
    }
    return sizes;
}

/** Writes each built level's meshlets from base on; LOD slots past levelCount reuse the last built level. */
static void WriteLods(const MeshletLods& lods, uint32_t levelCount, Core::Span<const FullVertex> vertices, uint32_t vertexOffset, LodSizes base, UnpackedStaticModel& raw, Primitive& primitive)
{
    IVec4 levelOffset{0};
    IVec4 levelMeshlets{0};
    for (uint32_t lod = 0; lod < levelCount; ++lod) {
        const MeshletLod& level = lods[lod];
        for (uint32_t i = 0; i < level.meshletVertexCount; ++i) {
            raw.meshletVertices[base.meshletVertices + i] = level.meshletVertices[i];
        }
        for (uint32_t i = 0; i < level.meshletTriangleCount; ++i) {
            raw.meshletTriangles[base.meshletTriangles + i] = level.meshletTriangles[i];
        }
        for (uint32_t i = 0; i < level.meshletCount; ++i) {
            const meshopt_Meshlet& m = level.meshlets[i];
            const meshopt_Bounds mBounds = meshopt_computeMeshletBounds(
                &level.meshletVertices[m.vertex_offset], &level.meshletTriangles[m.triangle_offset], m.triangle_count,
                reinterpret_cast<const float*>(vertices.Data()), vertices.Size(), sizeof(FullVertex));

            raw.meshlets[base.meshlets + i] = {
                .meshletBoundingSphere = {mBounds.center[0], mBounds.center[1], mBounds.center[2], mBounds.radius},
                .coneApex = {mBounds.cone_apex[0], mBounds.cone_apex[1], mBounds.cone_apex[2]},
                .coneCutoff = mBounds.cone_cutoff,
                .coneAxis = {mBounds.cone_axis[0], mBounds.cone_axis[1], mBounds.cone_axis[2]},
                .vertexOffset = vertexOffset,
                .meshletVertexOffset = static_cast<uint32_t>(base.meshletVertices) + m.vertex_offset,
                .meshletTriangleOffset = static_cast<uint32_t>(base.meshletTriangles) + m.triangle_offset,
                .meshletVertexCount = m.vertex_count,
                .meshletTriangleCount = m.triangle_count,
            };
        }
        levelOffset[lod] = static_cast<int>(base.meshlets);
        levelMeshlets[lod] = static_cast<int>(level.meshletCount);
        base.meshlets += level.meshletCount;
        base.meshletVertices += level.meshletVertexCount;
        base.meshletTriangles += level.meshletTriangleCount;
    }
    for (uint32_t lod = 0; lod < LOD_COUNT; ++lod) {
        const uint32_t level = glm::min(lod, levelCount - 1);
        primitive.meshletOffset[lod] = levelOffset[level];
        primitive.meshletCount[lod] = levelMeshlets[level];
    }
}

bool ProceduralModelLoadSlot::FinalizeGeometry(Core::Span<const Assets::FullVertex> vertices, Core::Span<const uint32_t> indices)
{
    if (vertices.IsEmpty() || indices.IsEmpty()) return false;

    if (moduleSinkVertices != nullptr) {
        const auto base = static_cast<uint32_t>(moduleSinkVertices->Size());
        for (size_t i = 0; i < vertices.Size(); ++i) {
            moduleSinkVertices->PushBack(vertices[i]);
        }
        for (size_t i = 0; i < indices.Size(); ++i) {
            moduleSinkIndices->PushBack(base + indices[i]);
        }
        return true;
    }

    // Meshoptimizer remap pipeline
    Core::HeapArray<uint32_t> remap(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel, vertices.Size());
    size_t uniqueVertices = meshopt_generateVertexRemap(remap.Data(), indices.Data(), indices.Size(), vertices.Data(), vertices.Size(), sizeof(Assets::FullVertex));

    Core::HeapArray<uint32_t> remappedIndices(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel, indices.Size());
    meshopt_remapIndexBuffer(remappedIndices.Data(), indices.Data(), indices.Size(), remap.Data());

    Core::HeapArray<Assets::FullVertex> remappedVertices(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel, uniqueVertices);
    meshopt_remapVertexBuffer(remappedVertices.Data(), vertices.Data(), vertices.Size(), sizeof(Assets::FullVertex), remap.Data());

    meshopt_optimizeVertexCache(remappedIndices.Data(), remappedIndices.Data(), remappedIndices.Size(), uniqueVertices);
    meshopt_optimizeOverdraw(remappedIndices.Data(), remappedIndices.Data(), remappedIndices.Size(), &remappedVertices[0].position.x, uniqueVertices, sizeof(Assets::FullVertex), 1.05f);
    meshopt_optimizeVertexFetch(remappedVertices.Data(), remappedIndices.Data(), remappedIndices.Size(), remappedVertices.Data(), uniqueVertices, sizeof(Assets::FullVertex));

    const uint32_t levelCount = ProceduralLodLevels(remappedIndices.Size());
    MeshletLods lods;
    BuildMeshletLods(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel, Core::Span<const FullVertex>(remappedVertices.Data(), remappedVertices.Size()), std::move(remappedIndices), levelCount, lods);
    return WriteSinglePrimitive(Core::Span<FullVertex>(remappedVertices.Data(), remappedVertices.Size()), lods, levelCount);
}

bool ProceduralModelLoadSlot::WriteSinglePrimitive(Core::Span<Assets::FullVertex> vertices, const MeshletLods& lods, uint32_t levelCount)
{
    const LodSizes sizes = SumLodSizes(lods, levelCount);
    const size_t indexCount = lods[0].indexCount;

    // Compute bounds for position quantization and rendering
    Assets::MeshBounds bounds = CalculateMeshBounds(vertices);
    if (bounds.aabbExtents.x < DIVISION_EPSILON) { bounds.aabbExtents.x = 1.0f; }
    if (bounds.aabbExtents.y < DIVISION_EPSILON) { bounds.aabbExtents.y = 1.0f; }
    if (bounds.aabbExtents.z < DIVISION_EPSILON) { bounds.aabbExtents.z = 1.0f; }

    // Fill rawData
    assert(rawData.vertices.Size() == 0);
    assert(rawData.indices.Size() == 0);

    rawData.vertices = Core::HeapArray<Assets::Vertex>(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel, vertices.Size());
    rawData.indices = Core::HeapArray<uint32_t>(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel, indexCount);
    rawData.meshletVertices = Core::HeapArray<uint32_t>(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel, sizes.meshletVertices);
    rawData.meshletTriangles = Core::HeapArray<uint8_t>(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel, sizes.meshletTriangles);
    rawData.meshlets = Core::HeapArray<Meshlet>(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel, sizes.meshlets);

    CompressVertices(scheduler, vertices.Data(), static_cast<uint32_t>(vertices.Size()), bounds, rawData.vertices.Data());
    for (size_t i = 0; i < indexCount; ++i) {
        rawData.indices[i] = lods[0].indices[i];
    }

    rawData.allMeshes = Core::HeapArray<Assets::MeshInformation>(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel, 1);
    rawData.allMeshes[0].name = Core::InlineString<64>(outputModel->name.c_str());
    rawData.allMeshes[0].primitiveProperties.PushBack({static_cast<uint32_t>(rawData.primitives.Size()), -1});

    rawData.primitives = Core::HeapArray<Primitive>(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel, 1);
    WriteLods(lods, levelCount, vertices, 0, {}, rawData, rawData.primitives[0]);
    rawData.primitives[0].boundingSphere = {bounds.sphere.center, bounds.sphere.radius};
    rawData.primitives[0].boundingBoxMin = bounds.aabb.min;
    rawData.primitives[0].boundingBoxMax = bounds.aabb.max;
    rawData.primitives[0].bHasTransparent = 0;
    rawData.primitives[0].indexOffset = 0;

    // Procedural models strictly do not come with a material.
    // rawData.materials = Core::HeapArray<Primitive>(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel, materials.size());

    // Calculate procedural model bounds from full fidelity buffers
    {
        Core::HeapArray<Vec3> allPositions(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel, vertices.Size());
        for (size_t i = 0; i < vertices.Size(); ++i) {
            allPositions[i] = vertices[i].position;
        }
        outputModel->bounds = ComputeBounds(allPositions);
    }

    return true;
}

bool ProceduralModelLoadSlot::FinalizeGeometryGroups(Core::Span<const Assets::FullVertex> vertices, Core::Span<const uint32_t> indices, Core::Span<const ModuleGroupRange> groups)
{
    if (vertices.IsEmpty() || indices.IsEmpty() || groups.IsEmpty() || groups.Size() > Assets::MAX_MODULE_SLOTS) { return false; }

    // Per-group mirror of FinalizeGeometry
    struct GroupBuild
    {
        Core::HeapArray<Assets::FullVertex> verts;
        size_t indexCount{0};
        MeshletLods lods;
        uint32_t levelCount{1};
        LodSizes sizes;
        Assets::MeshBounds bounds{};
    };
    GroupBuild builds[Assets::MAX_MODULE_SLOTS];
    const size_t groupCount = groups.Size();

    size_t totalVerts = 0, totalIndices = 0, totalMeshlets = 0, totalMeshletVerts = 0, totalMeshletTris = 0;

    for (size_t g = 0; g < groupCount; ++g) {
        const uint32_t* groupIdx = indices.Data() + groups[g].indexStart;
        const size_t groupIdxCount = groups[g].indexCount;
        if (groupIdxCount == 0) { return false; }
        GroupBuild& gb = builds[g];

        Core::HeapArray<uint32_t> remap(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel, vertices.Size());
        size_t uniqueVertices = meshopt_generateVertexRemap(remap.Data(), groupIdx, groupIdxCount, vertices.Data(), vertices.Size(), sizeof(Assets::FullVertex));

        Core::HeapArray<uint32_t> groupIndices(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel, groupIdxCount);
        meshopt_remapIndexBuffer(groupIndices.Data(), groupIdx, groupIdxCount, remap.Data());

        gb.verts = Core::HeapArray<Assets::FullVertex>(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel, uniqueVertices);
        meshopt_remapVertexBuffer(gb.verts.Data(), vertices.Data(), vertices.Size(), sizeof(Assets::FullVertex), remap.Data());

        meshopt_optimizeVertexCache(groupIndices.Data(), groupIndices.Data(), groupIdxCount, uniqueVertices);
        meshopt_optimizeOverdraw(groupIndices.Data(), groupIndices.Data(), groupIdxCount, &gb.verts[0].position.x, uniqueVertices, sizeof(Assets::FullVertex), 1.05f);
        meshopt_optimizeVertexFetch(gb.verts.Data(), groupIndices.Data(), groupIdxCount, gb.verts.Data(), uniqueVertices, sizeof(Assets::FullVertex));

        gb.indexCount = groupIdxCount;
        gb.levelCount = ProceduralLodLevels(groupIdxCount);
        BuildMeshletLods(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel, Core::Span<const FullVertex>(gb.verts.Data(), gb.verts.Size()), std::move(groupIndices), gb.levelCount, gb.lods);
        gb.sizes = SumLodSizes(gb.lods, gb.levelCount);

        gb.bounds = CalculateMeshBounds(gb.verts);
        if (gb.bounds.aabbExtents.x < DIVISION_EPSILON) { gb.bounds.aabbExtents.x = 1.0f; }
        if (gb.bounds.aabbExtents.y < DIVISION_EPSILON) { gb.bounds.aabbExtents.y = 1.0f; }
        if (gb.bounds.aabbExtents.z < DIVISION_EPSILON) { gb.bounds.aabbExtents.z = 1.0f; }

        totalVerts += gb.verts.Size();
        totalIndices += groupIdxCount;
        totalMeshlets += gb.sizes.meshlets;
        totalMeshletVerts += gb.sizes.meshletVertices;
        totalMeshletTris += gb.sizes.meshletTriangles;
    }

    assert(rawData.vertices.Size() == 0);
    assert(rawData.indices.Size() == 0);

    rawData.vertices = Core::HeapArray<Assets::Vertex>(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel, totalVerts);
    rawData.indices = Core::HeapArray<uint32_t>(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel, totalIndices);
    rawData.meshletVertices = Core::HeapArray<uint32_t>(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel, totalMeshletVerts);
    rawData.meshletTriangles = Core::HeapArray<uint8_t>(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel, totalMeshletTris);
    rawData.meshlets = Core::HeapArray<Meshlet>(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel, totalMeshlets);
    rawData.primitives = Core::HeapArray<Primitive>(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel, groupCount);
    rawData.allMeshes = Core::HeapArray<Assets::MeshInformation>(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel, 1);
    rawData.allMeshes[0].name = Core::InlineString<64>(outputModel->name.c_str());

    size_t vBase = 0, iBase = 0, mBase = 0, mvBase = 0, mtBase = 0;
    for (size_t g = 0; g < groupCount; ++g) {
        GroupBuild& gb = builds[g];
        CompressVertices(scheduler, gb.verts.Data(), static_cast<uint32_t>(gb.verts.Size()), gb.bounds, rawData.vertices.Data() + vBase);
        for (size_t i = 0; i < gb.indexCount; ++i) {
            rawData.indices[iBase + i] = gb.lods[0].indices[i] + static_cast<uint32_t>(vBase);
        }
        WriteLods(gb.lods, gb.levelCount, Core::Span<const FullVertex>(gb.verts.Data(), gb.verts.Size()), static_cast<uint32_t>(vBase), {mBase, mvBase, mtBase}, rawData, rawData.primitives[g]);
        rawData.primitives[g].boundingSphere = {gb.bounds.sphere.center, gb.bounds.sphere.radius};
        rawData.primitives[g].boundingBoxMin = gb.bounds.aabb.min;
        rawData.primitives[g].boundingBoxMax = gb.bounds.aabb.max;
        rawData.primitives[g].bHasTransparent = 0;
        rawData.primitives[g].indexOffset = static_cast<uint32_t>(iBase);
        rawData.allMeshes[0].primitiveProperties.PushBack({static_cast<uint32_t>(g), groups[g].slot});

        vBase += gb.verts.Size();
        iBase += gb.indexCount;
        mBase += gb.sizes.meshlets;
        mvBase += gb.sizes.meshletVertices;
        mtBase += gb.sizes.meshletTriangles;
    }

    {
        Core::HeapArray<Vec3> allPositions(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel, vertices.Size());
        for (size_t i = 0; i < vertices.Size(); ++i) {
            allPositions[i] = vertices[i].position;
        }
        outputModel->bounds = ComputeBounds(allPositions);
    }

    return true;
}

struct ConvexPlane
{
    Vec3 n;
    float d;
    Vec3 t;
    float uOffset;
    /** Rounded-chamfer chord: vertex normals blend from arcN0 at arcP0 to arcN1 at arcP1 instead of the flat n. */
    bool bArc{false};
    Vec3 arcP0{0.0f};
    Vec3 arcP1{0.0f};
    Vec3 arcN0{0.0f};
    Vec3 arcN1{0.0f};
};
// 7 faces (wedge with underside) plus every box edge chamfered twice (wedge top and underside sets) at full rounding.
constexpr int32_t MAX_CONVEX_PLANES = 7 + 24 * Assets::MAX_CHAMFER_SEGMENTS;

/**
 * Cuts the shared edge back depth along setbackA on face a and setbackB on face b. One segment is a flat bevel; more follow a conic arc
 * tangent to both faces (circular when the setbacks match) with one chord plane per segment. axis picks the tangent's sign.
 */
static void AppendEdgeChamfer(ConvexPlane* planes, int32_t& planeCount, const ConvexPlane& a, const ConvexPlane& b, Vec3 setbackA, Vec3 setbackB, float depth, int32_t axis,
                              int32_t segments)
{
    const float k = glm::dot(a.n, b.n);
    segments = glm::clamp(segments, 1, Assets::MAX_CHAMFER_SEGMENTS);
    if (depth <= GEOMETRY_EPSILON || glm::abs(k) > 0.9999f || planeCount + segments > MAX_CONVEX_PLANES) { return; }
    const Vec3 edgeDir = glm::normalize(glm::cross(a.n, b.n));
    const Vec3 edgePoint = ((a.d - k * b.d) * a.n + (b.d - k * a.d) * b.n) / (1.0f - k * k);
    const Vec3 tangent = edgeDir[axis] < 0.0f ? -edgeDir : edgeDir;
    const Vec3 pa = edgePoint + setbackA * depth;
    const Vec3 pb = edgePoint + setbackB * depth;
    const Vec3 outward = a.n + b.n;

    auto chordPlane = [&](Vec3 p0, Vec3 p1) {
        Vec3 n = glm::normalize(glm::cross(edgeDir, p1 - p0));
        if (glm::dot(n, outward) < 0.0f) { n = -n; }
        return ConvexPlane{n, glm::dot(n, p0), tangent, 0.0f};
    };
    if (segments == 1) {
        planes[planeCount++] = chordPlane(pa, pb);
        return;
    }

    // Rational quadratic Bezier pa -> edgePoint -> pb; weight cos(half the turn) makes it a circular arc for equal setbacks.
    const float w = glm::sqrt(glm::max(0.5f * (1.0f + k), 0.0f));
    auto arc = [&](float t) {
        const float b0 = (1.0f - t) * (1.0f - t), b1 = 2.0f * t * (1.0f - t) * w, b2 = t * t;
        return (b0 * pa + b1 * edgePoint + b2 * pb) / (b0 + b1 + b2);
    };
    auto arcNormal = [&](int32_t i) {
        if (i == 0) { return a.n; }
        if (i == segments) { return b.n; }
        const float t = static_cast<float>(i) / static_cast<float>(segments);
        Vec3 n = glm::normalize(glm::cross(edgeDir, arc(t + 1e-3f) - arc(t - 1e-3f)));
        return glm::dot(n, outward) < 0.0f ? -n : n;
    };
    for (int32_t i = 0; i < segments; i++) {
        const Vec3 p0 = arc(static_cast<float>(i) / static_cast<float>(segments));
        const Vec3 p1 = arc(static_cast<float>(i + 1) / static_cast<float>(segments));
        ConvexPlane chord = chordPlane(p0, p1);
        chord.bArc = true;
        chord.arcP0 = p0;
        chord.arcP1 = p1;
        chord.arcN0 = arcNormal(i);
        chord.arcN1 = arcNormal(i + 1);
        planes[planeCount++] = chord;
    }
}

/** faces[0..5] are the +X -X +Y -Y +Z -Z faces of a box sheared in Y; chamfers use BoxParams' edge layout, depth measured along the box axes. */
static void AppendBoxEdgeChamfers(const ConvexPlane* faces, ConvexPlane* planes, int32_t& planeCount, const bool* bPresent, const float* const* chamfers, Vec3 size, int32_t segments)
{
    auto setbackOn = [](const ConvexPlane& face, int32_t axis, bool bHigh) {
        Vec3 w{0.0f};
        w[axis] = bHigh ? -1.0f : 1.0f;
        const float off = glm::dot(face.n, w);
        if (glm::abs(face.n.y) > DIVISION_EPSILON && glm::abs(off) > GEOMETRY_EPSILON) { w.y -= off / face.n.y; }
        return w;
    };
    for (int32_t c = 0; c < 3; c++) {
        const int32_t a = c == 0 ? 1 : 0;
        const int32_t b = c == 2 ? 1 : 2;
        const float maxDepth = 0.5f * glm::min(size[a], size[b]);
        for (int32_t i = 0; i < 4; i++) {
            const bool bHighA = (i & 1) != 0;
            const bool bHighB = (i >> 1) != 0;
            const int32_t faceA = a * 2 + (bHighA ? 0 : 1);
            const int32_t faceB = b * 2 + (bHighB ? 0 : 1);
            if (!bPresent[faceA] || !bPresent[faceB]) { continue; }
            const Vec3 setbackA = setbackOn(faces[faceA], b, bHighB);
            const Vec3 setbackB = setbackOn(faces[faceB], a, bHighA);
            AppendEdgeChamfer(planes, planeCount, faces[faceA], faces[faceB], setbackA, setbackB, glm::clamp(chamfers[c][i], 0.0f, maxDepth), c, segments);
        }
    }
}

/** Flat-shaded faces of the convex solid bounded by the planes. corners is scratch. */
static void BuildConvexFaces(const ConvexPlane* planes, int32_t planeCount, float eps, Core::Vector<Vec3>& corners, Core::Vector<Assets::FullVertex>& vertices,
                             Core::Vector<uint32_t>& indices)
{
    for (int32_t i = 0; i < planeCount; i++) {
        for (int32_t j = i + 1; j < planeCount; j++) {
            const Vec3 nij = glm::cross(planes[i].n, planes[j].n);
            for (int32_t k = j + 1; k < planeCount; k++) {
                const float det = glm::dot(nij, planes[k].n);
                if (glm::abs(det) < DIVISION_EPSILON) { continue; }
                const Vec3 pt = (planes[i].d * glm::cross(planes[j].n, planes[k].n) + planes[j].d * glm::cross(planes[k].n, planes[i].n) + planes[k].d * nij) / det;

                bool bInside = true;
                for (int32_t m = 0; m < planeCount && bInside; m++) {
                    bInside = glm::dot(planes[m].n, pt) <= planes[m].d + eps;
                }
                if (!bInside) { continue; }

                bool bDuplicate = false;
                for (size_t m = 0; m < corners.Size() && !bDuplicate; m++) {
                    bDuplicate = glm::length(corners[m] - pt) < eps;
                }
                if (!bDuplicate) { corners.PushBack(pt); }
            }
        }
    }

    // A face bordered by four rounded edges carries every arc point of each.
    constexpr int32_t MAX_FACE_VERTS = 8 + 4 * (Assets::MAX_CHAMFER_SEGMENTS + 1) * 2;
    for (int32_t i = 0; i < planeCount; i++) {
        const ConvexPlane& plane = planes[i];
        const Vec3 bitangent = glm::cross(plane.n, plane.t);

        Vec3 face[MAX_FACE_VERTS];
        float angle[MAX_FACE_VERTS];
        int32_t count = 0;
        Vec3 centroid{0.0f};
        for (size_t m = 0; m < corners.Size() && count < MAX_FACE_VERTS; m++) {
            if (glm::abs(glm::dot(plane.n, corners[m]) - plane.d) < eps) {
                face[count++] = corners[m];
                centroid += corners[m];
            }
        }
        if (count < 3) { continue; }
        centroid /= static_cast<float>(count);

        // CCW around n, since cross(t, bitangent) == n
        for (int32_t m = 0; m < count; m++) {
            const Vec3 rel = face[m] - centroid;
            angle[m] = glm::atan(glm::dot(rel, bitangent), glm::dot(rel, plane.t));
        }
        for (int32_t m = 1; m < count; m++) {
            const Vec3 fv = face[m];
            const float fa = angle[m];
            int32_t k = m - 1;
            while (k >= 0 && angle[k] > fa) {
                face[k + 1] = face[k];
                angle[k + 1] = angle[k];
                k--;
            }
            face[k + 1] = fv;
            angle[k + 1] = fa;
        }

        const auto base = static_cast<uint32_t>(vertices.Size());
        for (int32_t m = 0; m < count; m++) {
            Assets::FullVertex v{};
            v.position = face[m];
            v.normal = plane.n;
            if (plane.bArc) {
                const Vec3 chord = plane.arcP1 - plane.arcP0;
                const float s = glm::clamp(glm::dot(face[m] - plane.arcP0, chord) / glm::max(glm::dot(chord, chord), DIVISION_EPSILON), 0.0f, 1.0f);
                v.normal = glm::normalize(glm::mix(plane.arcN0, plane.arcN1, s));
            }
            v.uv = {glm::dot(face[m], plane.t) + plane.uOffset, glm::dot(face[m], bitangent)};
            v.tangent = {plane.t.x, plane.t.y, plane.t.z, 1.0f};
            v.color = {1, 1, 1, 1};
            vertices.PushBack(v);
        }
        for (int32_t m = 1; m + 1 < count; m++) {
            const float area = glm::length(glm::cross(face[m] - face[0], face[m + 1] - face[0]));
            if (area < eps * eps) { continue; }
            indices.PushBack(base);
            indices.PushBack(base + m);
            indices.PushBack(base + m + 1);
        }
    }
}

bool ProceduralModelLoadSlot::GenerateBox(const Assets::BoxParams& p)
{
    ZoneScopedN("GenerateBox");

    const Vec3 size{p.sizeX, p.sizeY, p.sizeZ};
    if (size.x <= 0.0f || size.y <= 0.0f || size.z <= 0.0f) { return false; }
    if (p.IsFractured()) { return GenerateFracturedBox(p); }

    ConvexPlane planes[MAX_CONVEX_PLANES];
    int32_t planeCount = 0;

    planes[planeCount++] = {{1, 0, 0}, size.x, {0, 0, -1}, size.z};
    planes[planeCount++] = {{-1, 0, 0}, 0.0f, {0, 0, 1}, 0.0f};
    planes[planeCount++] = {{0, 1, 0}, size.y, {-1, 0, 0}, size.x};
    planes[planeCount++] = {{0, -1, 0}, 0.0f, {1, 0, 0}, 0.0f};
    planes[planeCount++] = {{0, 0, 1}, size.z, {1, 0, 0}, 0.0f};
    planes[planeCount++] = {{0, 0, -1}, 0.0f, {-1, 0, 0}, size.x};

    const float* chamfers[3] = {p.chamferX, p.chamferY, p.chamferZ};
    const bool bPresent[6] = {true, true, true, true, true, true};
    const ConvexPlane faces[6] = {planes[0], planes[1], planes[2], planes[3], planes[4], planes[5]};
    AppendBoxEdgeChamfers(faces, planes, planeCount, bPresent, chamfers, size, p.chamferSegments);

    const float eps = GEOMETRY_EPSILON * glm::max(1.0f, glm::max(size.x, glm::max(size.y, size.z)));
    Core::Vector<Vec3> corners(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel);
    Core::Vector<Assets::FullVertex> vertices(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel);
    Core::Vector<uint32_t> indices(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel);
    BuildConvexFaces(planes, planeCount, eps, corners, vertices, indices);

    return FinalizeGeometry(Core::Span<const Assets::FullVertex>(vertices.Data(), vertices.Size()), Core::Span<const uint32_t>(indices.Data(), indices.Size()));
}

bool ProceduralModelLoadSlot::GenerateFracturedBox(const Assets::BoxParams& p)
{
    ZoneScopedN("GenerateFracturedBox");

    const int32_t nx = p.FractureCellsX();
    const int32_t nz = p.FractureCellsZ();
    auto corner = [&p](int32_t i, int32_t k, bool bTop) { return p.FractureCorner(i, k, bTop); };

    Core::Vector<Assets::FullVertex> vertices(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel);
    Core::Vector<uint32_t> indices(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel);
    auto tri = [&](Vec3 a, Vec3 b, Vec3 c, Vec3 outward, Vec3 uAxis, Vec3 vAxis) {
        Vec3 n = glm::cross(b - a, c - a);
        if (glm::dot(n, outward) < 0.0f) {
            std::swap(b, c);
            n = -n;
        }
        const float length = glm::length(n);
        if (length < 1e-10f) { return; }
        n /= length;
        const Vec3 t = glm::normalize(uAxis - n * glm::dot(uAxis, n));
        for (const Vec3& q : {a, b, c}) {
            Assets::FullVertex v{};
            v.position = q;
            v.normal = n;
            v.uv = {glm::dot(q, uAxis), glm::dot(q, vAxis)};
            v.tangent = {t.x, t.y, t.z, 1.0f};
            v.color = {1, 1, 1, 1};
            indices.PushBack(static_cast<uint32_t>(vertices.Size()));
            vertices.PushBack(v);
        }
    };
    auto quad = [&](Vec3 a, Vec3 b, Vec3 c, Vec3 d, Vec3 outward, Vec3 uAxis, Vec3 vAxis) {
        tri(a, b, c, outward, uAxis, vAxis);
        tri(a, c, d, outward, uAxis, vAxis);
    };

    const Vec3 X{1.0f, 0.0f, 0.0f}, Y{0.0f, 1.0f, 0.0f}, Z{0.0f, 0.0f, 1.0f};
    for (const bool bTop : {true, false}) {
        for (int32_t i = 0; i < nx; i++) {
            for (int32_t k = 0; k < nz; k++) {
                quad(corner(i, k, bTop), corner(i + 1, k, bTop), corner(i + 1, k + 1, bTop), corner(i, k + 1, bTop), bTop ? Y : -Y, bTop ? -X : X, Z);
            }
        }
    }
    for (const int32_t i : {0, nx}) {
        for (int32_t k = 0; k < nz; k++) {
            quad(corner(i, k, false), corner(i, k + 1, false), corner(i, k + 1, true), corner(i, k, true), i == 0 ? -X : X, i == 0 ? Z : -Z, -Y);
        }
    }
    for (const int32_t k : {0, nz}) {
        for (int32_t i = 0; i < nx; i++) {
            quad(corner(i, k, false), corner(i + 1, k, false), corner(i + 1, k, true), corner(i, k, true), k == 0 ? -Z : Z, k == 0 ? -X : X, -Y);
        }
    }

    return FinalizeGeometry(Core::Span<const Assets::FullVertex>(vertices.Data(), vertices.Size()), Core::Span<const uint32_t>(indices.Data(), indices.Size()));
}

bool ProceduralModelLoadSlot::GenerateCylinder(const Assets::CylinderParams& p)
{
    ZoneScopedN("GenerateCylinder");

    const int N = std::max(3, p.slices);
    const float r = p.radius;
    const float h = p.height;
    const float hh = h * 0.5f;

    // par_shapes cylinder: Z-up, Z=0 bottom, Z=1 top, radius=1, no caps, smooth normals.
    // Remap to Y-up (proper rotation, winding preserved): engine = (par.x*r, par.z*h-hh, -par.y*r)
    par_shapes_mesh* m = par_shapes_create_cylinder(N, 1);
    if (!m) return false;

    const int baseVerts = m->npoints;
    const int baseIdxs = m->ntriangles * 3;
    const int capVerts = p.bCapped ? (N + 1) * 2 : 0;
    const int capIdxs = p.bCapped ? N * 3 * 2 : 0;

    Core::HeapArray<Assets::FullVertex> vertices(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel, baseVerts + capVerts);
    Core::HeapArray<uint32_t> indices(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel, baseIdxs + capIdxs);

    for (int i = 0; i < baseVerts; ++i) {
        const float px = m->points[i * 3 + 0], py = m->points[i * 3 + 1], pz = m->points[i * 3 + 2];
        vertices[i].position = {px * r, pz * h - hh, -py * r};
        const float nx = m->normals[i * 3 + 0], ny = m->normals[i * 3 + 1], nz = m->normals[i * 3 + 2];
        vertices[i].normal = glm::normalize(Vec3{nx, nz, -ny});
        vertices[i].uv = {m->tcoords[i * 2 + 0], m->tcoords[i * 2 + 1]}; // u = height 0→1, v = angle 0→1
        vertices[i].tangent = {1, 0, 0, 1};
        vertices[i].color = {1, 1, 1, 1};
    }
    for (int i = 0; i < baseIdxs; ++i) {
        indices[i] = static_cast<uint32_t>(m->triangles[i]);
    }
    par_shapes_free_mesh(m);

    if (p.bCapped) {
        size_t vi = baseVerts;
        size_t ii = baseIdxs;

        // Top cap (+Y): {center, ring[j+1], ring[j]} → +Y ✓
        auto capBase = static_cast<uint32_t>(vi);
        Assets::FullVertex cv{};
        cv.position = {0, hh, 0};
        cv.normal = {0, 1, 0};
        cv.uv = {0.5f, 0.5f};
        cv.tangent = {-1, 0, 0, 1};
        cv.color = {1, 1, 1, 1};
        vertices[vi++] = cv;
        for (int j = 0; j < N; j++) {
            const float angle = static_cast<float>(j) / static_cast<float>(N) * 2.0f * glm::pi<float>();
            // Same phase as the par_shapes wall ring: (sin, -cos)
            const float x = sinf(angle), z = -cosf(angle);
            Assets::FullVertex v{};
            v.position = {x * r, hh, z * r};
            v.normal = {0, 1, 0};
            v.uv = {-x * 0.5f + 0.5f, z * 0.5f + 0.5f};
            v.tangent = {-1, 0, 0, 1};
            v.color = {1, 1, 1, 1};
            vertices[vi++] = v;
        }
        for (int j = 0; j < N; j++) {
            indices[ii++] = capBase;
            indices[ii++] = capBase + 1 + (j + 1) % N;
            indices[ii++] = capBase + 1 + j;
        }

        // Bottom cap (-Y): {center, ring[j], ring[j+1]} → -Y ✓
        capBase = static_cast<uint32_t>(vi);
        cv.position = {0, -hh, 0};
        cv.normal = {0, -1, 0};
        vertices[vi++] = cv;
        for (int j = 0; j < N; j++) {
            const float angle = static_cast<float>(j) / static_cast<float>(N) * 2.0f * glm::pi<float>();
            const float x = sinf(angle), z = -cosf(angle);
            Assets::FullVertex v{};
            v.position = {x * r, -hh, z * r};
            v.normal = {0, -1, 0};
            v.uv = {x * 0.5f + 0.5f, z * 0.5f + 0.5f};
            v.tangent = {1, 0, 0, 1};
            v.color = {1, 1, 1, 1};
            vertices[vi++] = v;
        }
        for (int j = 0; j < N; j++) {
            indices[ii++] = capBase;
            indices[ii++] = capBase + 1 + j;
            indices[ii++] = capBase + 1 + (j + 1) % N;
        }
    }

    return FinalizeGeometry(vertices, indices);
}

bool ProceduralModelLoadSlot::GenerateCapsule(const Assets::CapsuleParams& p)
{
    ZoneScopedN("GenerateCapsule");

    const int N = std::max(3, p.slices);
    const int HR = std::max(2, p.rings);
    const float r = p.radius;
    const float bhh = std::max(0.0f, p.height * 0.5f - r); // half body height

    // verts: 2 poles + 2*HR*(N+1) rings; indices: 6*N*(2*HR-1)
    Core::Vector<Assets::FullVertex> vertices(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel, 2 + 2 * HR * (N + 1));
    Core::Vector<uint32_t> indices(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel, 6 * N * (2 * HR - 1));

    const auto pi = glm::pi<float>();
    const float pi2 = 2.0f * pi;

    // Helper: add a ring of (N+1) vertices at given y, ringR, outward normal y-component
    auto addRing = [&](float ringY, float ringR, float nY, float nXZScale) {
        for (int j = 0; j <= N; j++) {
            const float angle = static_cast<float>(j) / static_cast<float>(N) * pi2;
            const float cx = cosf(angle), cz = sinf(angle);
            Assets::FullVertex v{};
            v.position = {cx * ringR, ringY, cz * ringR};
            v.normal = {cx * nXZScale, nY, cz * nXZScale};
            v.uv = {1.0f - static_cast<float>(j) / static_cast<float>(N), (ringY + bhh + r) / (2.0f * (bhh + r))};
            v.tangent = {cz, 0, -cx, 1.0f};
            v.color = {1, 1, 1, 1};
            vertices.PushBack(v);
        }
    };

    // Connect two adjacent rings (each has N+1 verts starting at baseA / baseB)
    auto connectRings = [&](uint32_t baseA, uint32_t baseB) {
        for (int j = 0; j < N; j++) {
            uint32_t a0 = baseA + j, a1 = baseA + j + 1;
            uint32_t b0 = baseB + j, b1 = baseB + j + 1;
            const uint32_t quad[] = {a0, a1, b0, b0, a1, b1};
            indices.Append(quad, quad + 6);
        }
    };

    // Top pole
    {
        Assets::FullVertex v{};
        v.position = {0, bhh + r, 0};
        v.normal = {0, 1, 0};
        v.uv = {0.5f, 1.0f};
        v.tangent = {1, 0, 0, 1};
        v.color = {1, 1, 1, 1};
        vertices.PushBack(v);
    }
    const uint32_t topPole = 0;

    // Top hemisphere rings (ring 1 = near pole, ring HR = equator)
    Core::HeapArray<uint32_t> topRingBase(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel, HR + 1);
    for (int i = 1; i <= HR; i++) {
        const float phi = pi * 0.5f * static_cast<float>(i) / static_cast<float>(HR); // 0→pi/2
        topRingBase[i] = static_cast<uint32_t>(vertices.Size());
        addRing(r * cosf(phi) + bhh, r * sinf(phi), cosf(phi), sinf(phi));
    }

    // Bottom hemisphere rings (ring 1 = equator, ring HR = near pole)
    Core::HeapArray<uint32_t> botRingBase(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel, HR + 1);
    for (int i = 1; i <= HR; i++) {
        const float psi = pi * 0.5f * static_cast<float>(i) / static_cast<float>(HR); // 0→pi/2
        botRingBase[i] = static_cast<uint32_t>(vertices.Size());
        addRing(-r * sinf(psi) - bhh, r * cosf(psi), -sinf(psi), cosf(psi));
    }

    // Bottom pole
    const auto botPole = static_cast<uint32_t>(vertices.Size()); {
        Assets::FullVertex v{};
        v.position = {0, -(bhh + r), 0};
        v.normal = {0, -1, 0};
        v.uv = {0.5f, 0.0f};
        v.tangent = {1, 0, 0, 1};
        v.color = {1, 1, 1, 1};
        vertices.PushBack(v);
    }

    // Top pole fan → first top ring
    for (int j = 0; j < N; j++) {
        const uint32_t tri[] = {topPole, topRingBase[1] + j + 1, topRingBase[1] + j};
        indices.Append(tri, tri + 3);
    }

    // Top hemisphere strips
    for (int i = 1; i < HR; i++) {
        connectRings(topRingBase[i], topRingBase[i + 1]);
    }

    // Body strip (top equator → bottom equator)
    connectRings(topRingBase[HR], botRingBase[1]);

    // Bottom hemisphere strips (stop at HR-1: ring[HR] has ringR=0 and is degenerate)
    for (int i = 1; i < HR - 1; i++) {
        connectRings(botRingBase[i], botRingBase[i + 1]);
    }

    // Last non-degenerate bottom ring → bottom pole fan
    const uint32_t lastBot = botRingBase[HR - 1];
    for (int j = 0; j < N; j++) {
        const uint32_t tri[] = {botPole, lastBot + j, lastBot + j + 1};
        indices.Append(tri, tri + 3);
    }

    return FinalizeGeometry(vertices, indices);
}

bool ProceduralModelLoadSlot::GenerateTorus(const Assets::TorusParams& p)
{
    ZoneScopedN("GenerateTorus");

    const int slices = std::max(3, p.slices);
    const int stacks = std::max(3, p.stacks);
    const float rr = std::max(0.01f, p.ringRadius);
    const float tr = std::max(0.001f, p.tubeRadius);

    // par_shapes asserts ratio in [0.1, 1.0] — clamp as safety net
    const float ratio = glm::clamp(tr / rr, 0.1f, 0.99f);
    par_shapes_mesh* m = par_shapes_create_torus(slices, stacks, ratio);
    if (!m) return false;

    // Scale by ring radius
    for (int i = 0; i < m->npoints; ++i) {
        m->points[i * 3 + 0] *= rr;
        m->points[i * 3 + 1] *= rr;
        m->points[i * 3 + 2] *= rr;
    }
    if (m->normals) {
        // par_shapes generates unit normals — no rescaling needed
    }

    Core::HeapArray<Assets::FullVertex> vertices(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel, m->npoints);
    for (int i = 0; i < m->npoints; ++i) {
        vertices[i].position = {m->points[i * 3 + 0], m->points[i * 3 + 1], m->points[i * 3 + 2]};
        vertices[i].normal = m->normals ? Vec3(m->normals[i * 3 + 0], m->normals[i * 3 + 1], m->normals[i * 3 + 2]) : Vec3(0, 1, 0);
        vertices[i].uv = {m->tcoords ? m->tcoords[i * 2 + 0] : 0.0f, m->tcoords ? m->tcoords[i * 2 + 1] : 0.0f};
        vertices[i].tangent = {1, 0, 0, 1};
        vertices[i].color = {1, 1, 1, 1};
    }
    Core::HeapArray<uint32_t> indices(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel, m->ntriangles * 3);
    for (int i = 0; i < m->ntriangles * 3; ++i) {
        indices[i] = static_cast<uint32_t>(m->triangles[i]);
    }

    par_shapes_free_mesh(m);

    return FinalizeGeometry(vertices, indices);
}

bool ProceduralModelLoadSlot::GenerateRing(const Assets::RingParams& p)
{
    ZoneScopedN("GenerateRing");

    const int N = std::max(3, p.slices);
    const float ro = std::max(0.01f, p.outerRadius);
    const float ri = glm::clamp(p.innerRadius, 0.0f, ro - 0.001f);
    const bool bDisc = ri <= POSITION_EPSILON;
    const auto pi = glm::pi<float>();

    const int faces = p.bDoubleSided ? 2 : 1;
    const size_t vertsPerFace = bDisc ? static_cast<size_t>(N + 2) : static_cast<size_t>(2 * (N + 1));
    const size_t indicesPerFace = bDisc ? static_cast<size_t>(3 * N) : static_cast<size_t>(6 * N);

    Core::HeapArray<Assets::FullVertex> vertices(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel, vertsPerFace * faces);
    Core::HeapArray<uint32_t> indices(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel, indicesPerFace * faces);
    size_t vi = 0, ii = 0;

    // ny = +1 for the top face (+Y normal), -1 for the mirrored back face.
    auto addFace = [&](float ny) {
        const auto base = static_cast<uint32_t>(vi);
        const float invD = 0.5f / ro;
        if (bDisc) {
            Assets::FullVertex c{};
            c.position = {0, 0, 0};
            c.normal = {0, ny, 0};
            c.uv = {0.5f, 0.5f};
            c.tangent = {1, 0, 0, ny};
            c.color = {1, 1, 1, 1};
            vertices[vi++] = c;
            for (int j = 0; j <= N; j++) {
                const float a = static_cast<float>(j) / static_cast<float>(N) * 2.0f * pi;
                const float cx = cosf(a), cz = sinf(a);
                Assets::FullVertex v{};
                v.position = {cx * ro, 0, cz * ro};
                v.normal = {0, ny, 0};
                v.uv = {cx * ro * invD + 0.5f, cz * ro * invD + 0.5f};
                v.tangent = {1, 0, 0, ny};
                v.color = {1, 1, 1, 1};
                vertices[vi++] = v;
            }
            for (int j = 0; j < N; j++) {
                const uint32_t r0 = base + 1 + j, r1 = base + 2 + j;
                if (ny > 0.0f) {
                    indices[ii++] = r0; indices[ii++] = base; indices[ii++] = r1;
                }
                else {
                    indices[ii++] = r0; indices[ii++] = r1; indices[ii++] = base;
                }
            }
        }
        else {
            for (int j = 0; j <= N; j++) {
                const float a = static_cast<float>(j) / static_cast<float>(N) * 2.0f * pi;
                const float cx = cosf(a), cz = sinf(a);
                Assets::FullVertex vo{};
                vo.position = {cx * ro, 0, cz * ro};
                vo.normal = {0, ny, 0};
                vo.uv = {cx * ro * invD + 0.5f, cz * ro * invD + 0.5f};
                vo.tangent = {1, 0, 0, ny};
                vo.color = {1, 1, 1, 1};
                vertices[vi++] = vo;
                Assets::FullVertex vin{};
                vin.position = {cx * ri, 0, cz * ri};
                vin.normal = {0, ny, 0};
                vin.uv = {cx * ri * invD + 0.5f, cz * ri * invD + 0.5f};
                vin.tangent = {1, 0, 0, ny};
                vin.color = {1, 1, 1, 1};
                vertices[vi++] = vin;
            }
            for (int j = 0; j < N; j++) {
                const uint32_t oa = base + j * 2, oi = base + j * 2 + 1;
                const uint32_t na = base + (j + 1) * 2, ni = base + (j + 1) * 2 + 1;
                if (ny > 0.0f) {
                    indices[ii++] = oa; indices[ii++] = oi; indices[ii++] = na;
                    indices[ii++] = oi; indices[ii++] = ni; indices[ii++] = na;
                }
                else {
                    indices[ii++] = oa; indices[ii++] = na; indices[ii++] = oi;
                    indices[ii++] = oi; indices[ii++] = na; indices[ii++] = ni;
                }
            }
        }
    };

    addFace(1.0f);
    if (p.bDoubleSided) { addFace(-1.0f); }

    return FinalizeGeometry(vertices, indices);
}

bool ProceduralModelLoadSlot::GenerateWall(const Assets::WallParams& p)
{
    ZoneScopedN("GenerateWall");

    const float sx = p.sizeX, sy = p.sizeY, sz = p.sizeZ;
    if (sx <= 0.0f || sy <= 0.0f || sz <= 0.0f) { return false; }

    struct Rect { float x0, y0, x1, y1; };
    Rect holes[Assets::WallParams::MAX_OPENINGS];
    int holeCount = 0;
    const int32_t count = glm::clamp(p.openingCount, 0, Assets::WallParams::MAX_OPENINGS);
    for (int32_t i = 0; i < count; i++) {
        const Assets::WallOpening& o = p.openings[i];
        const Rect r{glm::clamp(o.x, 0.0f, sx), glm::clamp(o.y, 0.0f, sy), glm::clamp(o.x + o.w, 0.0f, sx), glm::clamp(o.y + o.h, 0.0f, sy)};
        if (r.x1 - r.x0 > GEOMETRY_EPSILON && r.y1 - r.y0 > GEOMETRY_EPSILON) { holes[holeCount++] = r; }
    }

    // Full-span cuts so cells share corners exactly (no T-junctions)
    constexpr int MAX_CUTS = 2 + 2 * Assets::WallParams::MAX_OPENINGS;
    float xs[MAX_CUTS], ys[MAX_CUTS];
    int xn = 0, yn = 0;
    auto insertCut = [](float* arr, int& n, float v) {
        for (int i = 0; i < n; i++) {
            if (glm::abs(arr[i] - v) < GEOMETRY_EPSILON) { return; }
            if (v < arr[i]) {
                for (int j = n; j > i; j--) { arr[j] = arr[j - 1]; }
                arr[i] = v;
                n++;
                return;
            }
        }
        arr[n++] = v;
    };
    insertCut(xs, xn, 0.0f);
    insertCut(xs, xn, sx);
    insertCut(ys, yn, 0.0f);
    insertCut(ys, yn, sy);
    for (int i = 0; i < holeCount; i++) {
        insertCut(xs, xn, holes[i].x0);
        insertCut(xs, xn, holes[i].x1);
        insertCut(ys, yn, holes[i].y0);
        insertCut(ys, yn, holes[i].y1);
    }

    const int cols = xn - 1, rows = yn - 1;
    bool solid[(MAX_CUTS - 1) * (MAX_CUTS - 1)];
    for (int cy = 0; cy < rows; cy++) {
        for (int cx = 0; cx < cols; cx++) {
            const float mx = (xs[cx] + xs[cx + 1]) * 0.5f;
            const float my = (ys[cy] + ys[cy + 1]) * 0.5f;
            bool inHole = false;
            for (int i = 0; i < holeCount; i++) {
                if (mx > holes[i].x0 && mx < holes[i].x1 && my > holes[i].y0 && my < holes[i].y1) {
                    inHole = true;
                    break;
                }
            }
            solid[cy * cols + cx] = !inHole;
        }
    }
    auto cellSolid = [&](int cx, int cy) { return solid[cy * cols + cx]; };

    Core::Vector<Assets::FullVertex> vertices(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel);
    Core::Vector<uint32_t> indices(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel);

    auto addQuad = [&](Vec3 n, Vec3 t,
                       Vec3 v0, Vec3 v1, Vec3 v2, Vec3 v3,
                       Vec2 uv0, Vec2 uv1, Vec2 uv2, Vec2 uv3) {
        const auto base = static_cast<uint32_t>(vertices.Size());
        auto push = [&](Vec3 pos, Vec2 uv) {
            Assets::FullVertex v{};
            v.position = pos;
            v.normal = n;
            v.uv = {uv.x, uv.y};
            v.tangent = {t.x, t.y, t.z, 1.0f};
            v.color = {1, 1, 1, 1};
            vertices.PushBack(v);
        };
        push(v0, uv0);
        push(v1, uv1);
        push(v2, uv2);
        push(v3, uv3);
        indices.PushBack(base); indices.PushBack(base + 1); indices.PushBack(base + 2);
        indices.PushBack(base); indices.PushBack(base + 2); indices.PushBack(base + 3);
    };

    // Per-face conventions match GenerateBox; boundary faces point from solid into void
    for (int cy = 0; cy < rows; cy++) {
        for (int cx = 0; cx < cols; cx++) {
            if (!cellSolid(cx, cy)) { continue; }
            const float x0 = xs[cx], x1 = xs[cx + 1], y0 = ys[cy], y1 = ys[cy + 1];

            addQuad({0, 0, 1}, {1, 0, 0},
                    {x0, y0, sz}, {x1, y0, sz}, {x1, y1, sz}, {x0, y1, sz},
                    {x0, y0}, {x1, y0}, {x1, y1}, {x0, y1});
            addQuad({0, 0, -1}, {1, 0, 0},
                    {x0, y0, 0}, {x0, y1, 0}, {x1, y1, 0}, {x1, y0, 0},
                    {sx - x0, y0}, {sx - x0, y1}, {sx - x1, y1}, {sx - x1, y0});

            const bool voidL = cx == 0 || !cellSolid(cx - 1, cy);
            const bool voidR = cx == cols - 1 || !cellSolid(cx + 1, cy);
            const bool voidB = cy == 0 || !cellSolid(cx, cy - 1);
            const bool voidT = cy == rows - 1 || !cellSolid(cx, cy + 1);

            if (voidR) {
                addQuad({1, 0, 0}, {0, 0, -1},
                        {x1, y0, 0}, {x1, y1, 0}, {x1, y1, sz}, {x1, y0, sz},
                        {sz, y0}, {sz, y1}, {0, y1}, {0, y0});
            }
            if (voidL) {
                addQuad({-1, 0, 0}, {0, 0, -1},
                        {x0, y0, sz}, {x0, y1, sz}, {x0, y1, 0}, {x0, y0, 0},
                        {sz, y0}, {sz, y1}, {0, y1}, {0, y0});
            }
            if (voidT) {
                addQuad({0, 1, 0}, {-1, 0, 0},
                        {x0, y1, 0}, {x0, y1, sz}, {x1, y1, sz}, {x1, y1, 0},
                        {sx - x0, 0}, {sx - x0, sz}, {sx - x1, sz}, {sx - x1, 0});
            }
            if (voidB) {
                addQuad({0, -1, 0}, {1, 0, 0},
                        {x0, y0, 0}, {x1, y0, 0}, {x1, y0, sz}, {x0, y0, sz},
                        {x0, 0}, {x1, 0}, {x1, sz}, {x0, sz});
            }
        }
    }

    if (vertices.Size() == 0) { return false; }

    return FinalizeGeometry(Core::Span<const Assets::FullVertex>(vertices.Data(), vertices.Size()), Core::Span<const uint32_t>(indices.Data(), indices.Size()));
}

bool ProceduralModelLoadSlot::GenerateLattice(const Assets::LatticeParams& p)
{
    ZoneScopedN("GenerateLattice");

    const float sx = p.sizeX, sy = p.sizeY, sz = p.sizeZ;
    if (sx <= 0.0f || sy <= 0.0f || sz <= 0.0f) { return false; }
    const int bays = glm::max(1, p.bayCount);
    const float chord = glm::clamp(p.chordSize, 0.005f, glm::min(sx, sz));
    const float brace = glm::clamp(p.braceSize, 0.005f, glm::min(sx, sz));

    Core::Vector<Assets::FullVertex> vertices(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel);
    Core::Vector<uint32_t> indices(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel);

    auto addRect = [&](Vec3 v0, Vec3 v1, Vec3 v2, Vec3 v3) {
        const Vec3 e1 = v1 - v0;
        const Vec3 e2 = v3 - v0;
        const Vec3 n = glm::normalize(glm::cross(e1, v2 - v0));
        const float lu = glm::length(e1), lv = glm::length(e2);
        const Vec3 t = e1 / lu;
        const auto base = static_cast<uint32_t>(vertices.Size());
        auto push = [&](Vec3 pos, Vec2 uv) {
            Assets::FullVertex v{};
            v.position = pos;
            v.normal = n;
            v.uv = {uv.x, uv.y};
            v.tangent = {t.x, t.y, t.z, 1.0f};
            v.color = {1, 1, 1, 1};
            vertices.PushBack(v);
        };
        push(v0, {0, 0});
        push(v1, {lu, 0});
        push(v2, {lu, lv});
        push(v3, {0, lv});
        indices.PushBack(base); indices.PushBack(base + 1); indices.PushBack(base + 2);
        indices.PushBack(base); indices.PushBack(base + 2); indices.PushBack(base + 3);
    };

    auto addMember = [&](Vec3 a, Vec3 b, float t) {
        const Vec3 seg = b - a;
        const float len = glm::length(seg);
        if (len < GEOMETRY_EPSILON) { return; }
        const Vec3 fwd = seg / len;
        const Vec3 ref = glm::abs(fwd.y) < 0.99f ? Vec3(0, 1, 0) : Vec3(1, 0, 0);
        const Vec3 right = glm::normalize(glm::cross(ref, fwd));
        const Vec3 up = glm::cross(fwd, right);
        const float h = t * 0.5f;
        const Vec3 n00 = a - right * h - up * h, n10 = a + right * h - up * h;
        const Vec3 n11 = a + right * h + up * h, n01 = a - right * h + up * h;
        const Vec3 f00 = n00 + seg, f10 = n10 + seg, f11 = n11 + seg, f01 = n01 + seg;
        addRect(n00, n01, n11, n10);
        addRect(f00, f10, f11, f01);
        addRect(n10, n11, f11, f10);
        addRect(n00, f00, f01, n01);
        addRect(f01, n01, n11, f11);
        addRect(n00, n10, f10, f00);
    };

    // Membership must stay in lockstep with CompoundLattice in collider_generation.cpp
    const float ch = chord * 0.5f, bh = brace * 0.5f;
    const float cxs[2] = {ch, sx - ch}, czs[2] = {ch, sz - ch};
    const float bayH = sy / static_cast<float>(bays);
    auto ringY = [&](int i) { return glm::clamp(static_cast<float>(i) * bayH, bh, sy - bh); };

    for (int ix = 0; ix < 2; ix++) {
        for (int iz = 0; iz < 2; iz++) {
            addMember({cxs[ix], 0, czs[iz]}, {cxs[ix], sy, czs[iz]}, chord);
        }
    }
    for (int i = 0; i <= bays; i++) {
        const float y = ringY(i);
        addMember({cxs[0], y, czs[0]}, {cxs[1], y, czs[0]}, brace);
        addMember({cxs[0], y, czs[1]}, {cxs[1], y, czs[1]}, brace);
        addMember({cxs[0], y, czs[0]}, {cxs[0], y, czs[1]}, brace);
        addMember({cxs[1], y, czs[0]}, {cxs[1], y, czs[1]}, brace);
    }
    // Side faces: 0/1 = czs[0]/czs[1] planes (corners vary in X), 2/3 = cxs planes (corners vary in Z)
    for (int i = 0; i < bays; i++) {
        const float y0 = ringY(i), y1 = ringY(i + 1);
        for (int face = 0; face < 4; face++) {
            Vec3 c0, c1;
            if (face < 2) {
                c0 = {cxs[0], 0, czs[face]};
                c1 = {cxs[1], 0, czs[face]};
            }
            else {
                c0 = {cxs[face - 2], 0, czs[0]};
                c1 = {cxs[face - 2], 0, czs[1]};
            }
            if (p.pattern == 0 || ((i + face) & 1) == 0) {
                addMember({c0.x, y0, c0.z}, {c1.x, y1, c1.z}, brace);
            }
            if (p.pattern == 0 || ((i + face) & 1) == 1) {
                addMember({c1.x, y0, c1.z}, {c0.x, y1, c0.z}, brace);
            }
        }
    }

    if (vertices.Size() == 0) { return false; }

    return FinalizeGeometry(Core::Span<const Assets::FullVertex>(vertices.Data(), vertices.Size()), Core::Span<const uint32_t>(indices.Data(), indices.Size()));
}

bool ProceduralModelLoadSlot::GenerateCorrugatedPanel(const Assets::CorrugatedPanelParams& p)
{
    ZoneScopedN("GenerateCorrugatedPanel");

    const float sx = p.sizeX, sy = p.sizeY, base = p.sizeZ;
    if (sx <= 0.0f || sy <= 0.0f || base <= 0.0f) { return false; }
    const int ribs = glm::max(1, p.ribCount);

    // Front profile breakpoints (x, z), left to right; valleys at z=base, plateaus at base+depth
    Core::Vector<Vec2> prof(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel);
    auto addPoint = [&](float x, float z) {
        if (prof.Size() > 0 && glm::abs(prof[prof.Size() - 1].x - x) < GEOMETRY_EPSILON && glm::abs(prof[prof.Size() - 1].y - z) < GEOMETRY_EPSILON) { return; }
        prof.PushBack({x, z});
    };
    addPoint(0.0f, base);
    for (int i = 0; i < ribs; i++) {
        const Assets::CorrugatedRib rib = Assets::CorrugatedPanelRib(p, i);
        if (rib.depth <= 0.0f || rib.width <= 0.0f) { continue; }
        addPoint(rib.center - rib.width * 0.5f - rib.flank, base);
        addPoint(rib.center - rib.width * 0.5f, base + rib.depth);
        addPoint(rib.center + rib.width * 0.5f, base + rib.depth);
        addPoint(rib.center + rib.width * 0.5f + rib.flank, base);
    }
    addPoint(sx, base);

    Core::Vector<Assets::FullVertex> vertices(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel);
    Core::Vector<uint32_t> indices(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel);

    auto addQuad = [&](Vec3 n, Vec3 t,
                       Vec3 v0, Vec3 v1, Vec3 v2, Vec3 v3,
                       Vec2 uv0, Vec2 uv1, Vec2 uv2, Vec2 uv3) {
        const auto vbase = static_cast<uint32_t>(vertices.Size());
        auto push = [&](Vec3 pos, Vec2 uv) {
            Assets::FullVertex v{};
            v.position = pos;
            v.normal = n;
            v.uv = {uv.x, uv.y};
            v.tangent = {t.x, t.y, t.z, 1.0f};
            v.color = {1, 1, 1, 1};
            vertices.PushBack(v);
        };
        push(v0, uv0);
        push(v1, uv1);
        push(v2, uv2);
        push(v3, uv3);
        indices.PushBack(vbase); indices.PushBack(vbase + 1); indices.PushBack(vbase + 2);
        indices.PushBack(vbase); indices.PushBack(vbase + 2); indices.PushBack(vbase + 3);
    };

    // Front: one Y-extruded strip per profile segment; U = arc length so the texture does not stretch on flanks
    float arc = 0.0f;
    for (size_t s = 0; s + 1 < prof.Size(); s++) {
        const Vec2 a = prof[s], b = prof[s + 1];
        const float dx = b.x - a.x, dz = b.y - a.y;
        const float segLen = glm::sqrt(dx * dx + dz * dz);
        if (segLen < GEOMETRY_EPSILON) { continue; }
        const Vec3 n = Vec3(-dz, 0.0f, dx) / segLen;
        const Vec3 t = Vec3(dx, 0.0f, dz) / segLen;
        addQuad(n, t,
                {a.x, 0, a.y}, {b.x, 0, b.y}, {b.x, sy, b.y}, {a.x, sy, a.y},
                {arc, 0}, {arc + segLen, 0}, {arc + segLen, sy}, {arc, sy});
        arc += segLen;
    }
    // Back
    addQuad({0, 0, -1}, {1, 0, 0},
            {0, 0, 0}, {0, sy, 0}, {sx, sy, 0}, {sx, 0, 0},
            {sx, 0}, {sx, sy}, {0, sy}, {0, 0});
    // Ends (profile starts and ends in a valley, so both are plain base-thickness rects)
    addQuad({-1, 0, 0}, {0, 0, -1},
            {0, 0, base}, {0, sy, base}, {0, sy, 0}, {0, 0, 0},
            {base, 0}, {base, sy}, {0, sy}, {0, 0});
    addQuad({1, 0, 0}, {0, 0, -1},
            {sx, 0, 0}, {sx, sy, 0}, {sx, sy, base}, {sx, 0, base},
            {base, 0}, {base, sy}, {0, sy}, {0, 0});
    // Caps: one vertical strip per profile segment, back line to profile
    for (size_t s = 0; s + 1 < prof.Size(); s++) {
        const Vec2 a = prof[s], b = prof[s + 1];
        if (b.x - a.x < GEOMETRY_EPSILON) { continue; }
        addQuad({0, 1, 0}, {0, 0, 1},
                {a.x, sy, 0}, {a.x, sy, a.y}, {b.x, sy, b.y}, {b.x, sy, 0},
                {a.x, 0}, {a.x, a.y}, {b.x, b.y}, {b.x, 0});
        addQuad({0, -1, 0}, {1, 0, 0},
                {a.x, 0, 0}, {b.x, 0, 0}, {b.x, 0, b.y}, {a.x, 0, a.y},
                {a.x, 0}, {b.x, 0}, {b.x, b.y}, {a.x, a.y});
    }

    return FinalizeGeometry(Core::Span<const Assets::FullVertex>(vertices.Data(), vertices.Size()), Core::Span<const uint32_t>(indices.Data(), indices.Size()));
}

static void AppendTerracePolygon(Core::Vector<Assets::FullVertex>& vertices, Core::Vector<uint32_t>& indices, Vec3 n, Vec3 t, const Vec3* v, const Vec2* uv, int count)
{
    Vec3 winding{0.0f};
    for (int c = 0; c < count; ++c) { winding += glm::cross(v[c], v[(c + 1) % count]); }
    const bool bFlip = glm::dot(winding, n) < 0.0f;
    const auto vbase = static_cast<uint32_t>(vertices.Size());
    for (int c = 0; c < count; ++c) {
        const int src = bFlip ? count - 1 - c : c;
        Assets::FullVertex vert{};
        vert.position = v[src];
        vert.normal = n;
        vert.uv = {uv[src].x, uv[src].y};
        vert.tangent = {t.x, t.y, t.z, 1.0f};
        vert.color = {1, 1, 1, 1};
        vertices.PushBack(vert);
    }
    for (int c = 1; c + 1 < count; ++c) {
        indices.PushBack(vbase);
        indices.PushBack(vbase + c);
        indices.PushBack(vbase + c + 1);
    }
}

bool ProceduralModelLoadSlot::GenerateTerraceRamp(const Assets::TerraceParams& p)
{
    Core::Vector<Assets::FullVertex> vertices(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel);
    Core::Vector<uint32_t> indices(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel);

    const float hole = Assets::TerraceHoleInset(p, Assets::TerraceRun(p));
    const Assets::TerraceRect outer = Assets::TerraceLevelRect(p, Assets::TerraceRun(p), 0);
    auto onHoleEdge = [&](const Vec3& a) {
        return !p.bFloor && glm::abs(glm::min(Assets::TerraceInsetX(p, a.x), Assets::TerraceInsetZ(p, a.z)) - hole) < GEOMETRY_EPSILON;
    };

    Assets::TerraceRampPieces(p, [&](const Vec3* v, int count) {
        Vec2 uv[6];
        Vec3 centroid{0.0f};
        bool bSolid = false;
        for (int c = 0; c < count; ++c) {
            uv[c] = {v[c].x, v[c].z};
            centroid += v[c];
            bSolid |= v[c].y > GEOMETRY_EPSILON;
        }
        centroid /= static_cast<float>(count);
        if (bSolid) {
            Vec3 normal{0.0f};
            for (int c = 0; c < count; ++c) { normal += glm::cross(v[c], v[(c + 1) % count]); }
            normal = glm::normalize(normal.y < 0.0f ? -normal : normal);
            const Vec3 tangent = glm::normalize(Vec3(normal.y, -normal.x, 0.0f));
            AppendTerracePolygon(vertices, indices, normal, tangent, v, uv, count);
            Vec3 bottom[6];
            for (int c = 0; c < count; ++c) { bottom[c] = {v[c].x, 0.0f, v[c].z}; }
            AppendTerracePolygon(vertices, indices, {0, -1, 0}, {1, 0, 0}, bottom, uv, count);
        }

        for (int c = 0; c < count; ++c) {
            const Vec3 a = v[c];
            const Vec3 b = v[(c + 1) % count];
            if (a.y <= GEOMETRY_EPSILON && b.y <= GEOMETRY_EPSILON) { continue; }
            const bool bOuter = (a.x <= outer.x0 + GEOMETRY_EPSILON && b.x <= outer.x0 + GEOMETRY_EPSILON) || (a.x >= outer.x1 - GEOMETRY_EPSILON && b.x >= outer.x1 - GEOMETRY_EPSILON)
                || (a.z <= outer.z0 + GEOMETRY_EPSILON && b.z <= outer.z0 + GEOMETRY_EPSILON) || (a.z >= outer.z1 - GEOMETRY_EPSILON && b.z >= outer.z1 - GEOMETRY_EPSILON);
            if (!bOuter && !(onHoleEdge(a) && onHoleEdge(b))) { continue; }
            const Vec3 away = (a + b) * 0.5f - centroid;
            const Vec3 n = glm::abs(away.x) > glm::abs(away.z) ? Vec3(glm::sign(away.x), 0, 0) : Vec3(0, 0, glm::sign(away.z));
            const bool bAlongZ = n.x != 0.0f;
            const Vec3 wall[4] = {{a.x, 0.0f, a.z}, {b.x, 0.0f, b.z}, b, a};
            Vec2 wallUv[4];
            for (int k = 0; k < 4; ++k) { wallUv[k] = {bAlongZ ? wall[k].z : wall[k].x, wall[k].y}; }
            AppendTerracePolygon(vertices, indices, n, bAlongZ ? Vec3(0, 0, 1) : Vec3(1, 0, 0), wall, wallUv, 4);
        }
    });

    if (indices.IsEmpty()) { return false; }
    return FinalizeGeometry(Core::Span<const Assets::FullVertex>(vertices.Data(), vertices.Size()), Core::Span<const uint32_t>(indices.Data(), indices.Size()));
}

bool ProceduralModelLoadSlot::GeneratePyramid(const Assets::PyramidParams& p)
{
    ZoneScopedN("GeneratePyramid");

    Vec3 c[8];
    Assets::PyramidCorners(p, c);
    const bool bPoint = p.topScale <= POSITION_EPSILON;
    const Vec3 center{0.0f, glm::max(p.height, 0.001f) * 0.5f, 0.0f};

    Core::Vector<Assets::FullVertex> vertices(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel);
    Core::Vector<uint32_t> indices(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel);

    for (int i = 0; i < 4; ++i) {
        const int j = (i + 1) % 4;
        const Vec3 face[4] = {c[i], c[j], c[j + 4], c[i + 4]};
        const int count = bPoint ? 3 : 4;
        const Vec3 edge = glm::normalize(c[j] - c[i]);
        Vec3 n = glm::normalize(glm::cross(edge, face[count - 1] - c[i]));
        if (glm::dot(n, (c[i] + c[j]) * 0.5f - center) < 0.0f) { n = -n; }
        const Vec3 up = glm::normalize(glm::cross(n, edge));
        Vec2 uv[4];
        for (int k = 0; k < count; ++k) {
            uv[k] = {glm::dot(face[k] - c[i], edge), glm::dot(face[k] - c[i], up)};
        }
        AppendTerracePolygon(vertices, indices, n, edge, face, uv, count);
    }

    auto addCap = [&](int first, Vec3 n) {
        const Vec3 cap[4] = {c[first], c[first + 1], c[first + 2], c[first + 3]};
        const Vec2 uv[4] = {{cap[0].x, cap[0].z}, {cap[1].x, cap[1].z}, {cap[2].x, cap[2].z}, {cap[3].x, cap[3].z}};
        AppendTerracePolygon(vertices, indices, n, {1, 0, 0}, cap, uv, 4);
    };
    if (p.bCapped) { addCap(0, {0, -1, 0}); }
    if (!bPoint) { addCap(4, {0, 1, 0}); }

    return FinalizeGeometry(Core::Span<const Assets::FullVertex>(vertices.Data(), vertices.Size()), Core::Span<const uint32_t>(indices.Data(), indices.Size()));
}

bool ProceduralModelLoadSlot::GenerateStaircaseDetailed(const Assets::StaircaseParams& p)
{
    ZoneScopedN("GenerateStaircaseDetailed");

    const float width = p.width;
    const float totalDepth = Assets::StaircaseTotalDepth(p);
    const float stepDepth = totalDepth / static_cast<float>(p.stepCount);

    Core::Vector<Assets::FullVertex> vertices(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel);
    Core::Vector<uint32_t> indices(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel);

    constexpr int MAX_POLY = 8;
    const bool bSkewed = Assets::StaircaseIsSkewed(p);
    auto addPoly = [&](Vec3 n, const Vec3* v, int count) {
        const Vec3 absN = glm::abs(n);
        Vec2 uv[MAX_POLY];
        for (int c = 0; c < count; ++c) {
            if (absN.y >= absN.x && absN.y >= absN.z) { uv[c] = {n.y > 0.0f ? -v[c].x : v[c].x, v[c].z}; }
            else if (absN.x >= absN.z) { uv[c] = {n.x > 0.0f ? -v[c].z : v[c].z, v[c].y}; }
            else { uv[c] = {n.z < 0.0f ? -v[c].x : v[c].x, v[c].y}; }
        }
        if (!bSkewed) {
            AppendTerracePolygon(vertices, indices, n, {1, 0, 0}, v, uv, count);
            return;
        }
        Vec3 mapped[MAX_POLY];
        Vec3 newell{0.0f};
        for (int c = 0; c < count; ++c) { mapped[c] = {Assets::StaircaseSkewX(p, v[c].x, v[c].z), v[c].y, v[c].z}; }
        for (int c = 0; c < count; ++c) {
            const Vec3& a = mapped[c];
            const Vec3& b = mapped[(c + 1) % count];
            newell += Vec3((a.y - b.y) * (a.z + b.z), (a.z - b.z) * (a.x + b.x), (a.x - b.x) * (a.y + b.y));
        }
        Vec3 skewedN = glm::length(newell) > DIVISION_EPSILON ? glm::normalize(newell) : n;
        if (glm::dot(skewedN, n) < 0.0f) { skewedN = -skewedN; }
        AppendTerracePolygon(vertices, indices, skewedN, {1, 0, 0}, mapped, uv, count);
    };
    auto addQuad = [&](Vec3 n, const Vec3 (&v)[4]) { addPoly(n, v, 4); };

    for (int32_t i = 0; i < p.stepCount; ++i) {
        const float z0 = static_cast<float>(i) * stepDepth;
        const float z1 = z0 + stepDepth;
        const float top = Assets::StaircaseStepTop(p, i);
        const float riserFoot = i == 0 ? 0.0f : Assets::StaircaseStepTop(p, i - 1);
        const float chamfer = glm::clamp(p.stepChamfer, 0.0f, 0.45f * glm::min(top - riserFoot, stepDepth));
        addQuad({0, 1, 0}, {{0, top, z0 + chamfer}, {width, top, z0 + chamfer}, {width, top, z1}, {0, top, z1}});
        addQuad({0, 0, -1}, {{0, riserFoot, z0}, {width, riserFoot, z0}, {width, top - chamfer, z0}, {0, top - chamfer, z0}});
        if (chamfer > 0.0f) {
            addQuad(glm::normalize(Vec3(0.0f, 1.0f, -1.0f)), {{0, top - chamfer, z0}, {width, top - chamfer, z0}, {width, top, z0 + chamfer}, {0, top, z0 + chamfer}});
        }

        float breaks[4];
        const int32_t breakCount = Assets::StaircaseUndersideBreaks(p, z0, z1, breaks);
        Vec2 side[MAX_POLY];
        int sideCount = 0;
        for (int32_t k = 0; k < breakCount; ++k) { side[sideCount++] = {breaks[k], Assets::StaircaseUndersideHeight(p, breaks[k])}; }
        side[sideCount++] = {z1, top};
        side[sideCount++] = {z0 + chamfer, top};
        if (chamfer > 0.0f) { side[sideCount++] = {z0, top - chamfer}; }

        for (int32_t k = 0; k + 1 < breakCount; ++k) {
            addQuad(glm::normalize(Vec3(0.0f, -(side[k + 1].x - side[k].x), side[k + 1].y - side[k].y)),
                    {{0, side[k].y, side[k].x}, {width, side[k].y, side[k].x}, {width, side[k + 1].y, side[k + 1].x}, {0, side[k + 1].y, side[k + 1].x}});
        }
        if (p.bIsClosed) {
            for (const float x : {0.0f, width}) {
                Vec3 cap[MAX_POLY];
                for (int c = 0; c < sideCount; ++c) { cap[c] = {x, side[c].y, side[c].x}; }
                addPoly({x > 0.0f ? 1.0f : -1.0f, 0, 0}, cap, sideCount);
            }
        }
    }
    if (p.bIsClosed) {
        const float back = Assets::StaircaseUndersideHeight(p, totalDepth);
        addQuad({0, 0, 1}, {{0, back, totalDepth}, {width, back, totalDepth}, {width, p.totalHeight, totalDepth}, {0, p.totalHeight, totalDepth}});
    }

    if (Assets::StaircaseHasSideWalls(p)) {
        const float start = glm::max(p.sideWallStart, 0.0f);
        auto wallTop = [&](float z) { return Assets::StaircaseLineHeight(p, z) + p.sideWallHeight; };
        const float chamfer = glm::clamp(p.sideWallChamfer, 0.0f, 0.45f * glm::min(p.sideWallThickness, p.sideWallHeight));
        auto addWall = [&](float x0, float x1) {
            float breaks[4];
            const int32_t breakCount = Assets::StaircaseUndersideBreaks(p, start, totalDepth, breaks);
            for (int32_t k = 0; k + 1 < breakCount; ++k) {
                const float za = breaks[k];
                const float zb = breaks[k + 1];
                const float ya = Assets::StaircaseUndersideHeight(p, za);
                const float yb = Assets::StaircaseUndersideHeight(p, zb);
                const float ta = wallTop(za) - chamfer;
                const float tb = wallTop(zb) - chamfer;
                addQuad({-1, 0, 0}, {{x0, ya, za}, {x0, yb, zb}, {x0, tb, zb}, {x0, ta, za}});
                addQuad({1, 0, 0}, {{x1, ya, za}, {x1, yb, zb}, {x1, tb, zb}, {x1, ta, za}});
                addQuad(glm::normalize(Vec3(0.0f, -(zb - za), yb - ya)), {{x0, ya, za}, {x1, ya, za}, {x1, yb, zb}, {x0, yb, zb}});
            }
            const float topStart = wallTop(start);
            const float topEnd = wallTop(totalDepth);
            const float footStart = Assets::StaircaseUndersideHeight(p, start);
            const float footEnd = Assets::StaircaseUndersideHeight(p, totalDepth);
            const float run = totalDepth - start;
            const float drop = topStart - topEnd;
            addQuad(glm::normalize(Vec3(0.0f, run, drop)),
                    {{x0 + chamfer, topStart, start}, {x1 - chamfer, topStart, start}, {x1 - chamfer, topEnd, totalDepth}, {x0 + chamfer, topEnd, totalDepth}});
            if (chamfer > 0.0f) {
                addQuad(glm::normalize(Vec3(-run, run, drop)),
                        {{x0, topStart - chamfer, start}, {x0 + chamfer, topStart, start}, {x0 + chamfer, topEnd, totalDepth}, {x0, topEnd - chamfer, totalDepth}});
                addQuad(glm::normalize(Vec3(run, run, drop)),
                        {{x1 - chamfer, topStart, start}, {x1, topStart - chamfer, start}, {x1, topEnd - chamfer, totalDepth}, {x1 - chamfer, topEnd, totalDepth}});
            }
            const Vec3 startCap[6] = {{x0, footStart, start}, {x1, footStart, start}, {x1, topStart - chamfer, start},
                                      {x1 - chamfer, topStart, start}, {x0 + chamfer, topStart, start}, {x0, topStart - chamfer, start}};
            const Vec3 endCap[6] = {{x0, footEnd, totalDepth}, {x1, footEnd, totalDepth}, {x1, topEnd - chamfer, totalDepth},
                                    {x1 - chamfer, topEnd, totalDepth}, {x0 + chamfer, topEnd, totalDepth}, {x0, topEnd - chamfer, totalDepth}};
            if (chamfer > 0.0f) {
                addPoly({0, 0, -1}, startCap, 6);
                addPoly({0, 0, 1}, endCap, 6);
            }
            else {
                addQuad({0, 0, -1}, {startCap[0], startCap[1], startCap[2], startCap[5]});
                addQuad({0, 0, 1}, {endCap[0], endCap[1], endCap[2], endCap[5]});
            }
        };
        if (p.bSideWallNegX) { addWall(-p.sideWallThickness, 0.0f); }
        if (p.bSideWallPosX) { addWall(width, width + p.sideWallThickness); }
    }

    return FinalizeGeometry(Core::Span<const Assets::FullVertex>(vertices.Data(), vertices.Size()), Core::Span<const uint32_t>(indices.Data(), indices.Size()));
}

bool ProceduralModelLoadSlot::GenerateSlantedBeam(const Assets::SlantedBeamParams& p)
{
    ZoneScopedN("GenerateSlantedBeam");

    const float sx = glm::max(p.sizeX, 0.001f);
    const float len = glm::max(p.length, 0.001f);
    const float thickness = glm::max(p.thickness, 0.001f);
    const Vec3 slopeN = glm::normalize(Vec3(0.0f, len, -p.rise));

    ConvexPlane planes[MAX_CONVEX_PLANES];
    int32_t planeCount = 0;
    planes[planeCount++] = {{1, 0, 0}, sx, {0, 0, -1}, len};
    planes[planeCount++] = {{-1, 0, 0}, 0.0f, {0, 0, 1}, 0.0f};
    planes[planeCount++] = {slopeN, slopeN.y * thickness, {-1, 0, 0}, sx};
    planes[planeCount++] = {-slopeN, 0.0f, {1, 0, 0}, 0.0f};
    planes[planeCount++] = {{0, 0, 1}, len, {1, 0, 0}, 0.0f};
    planes[planeCount++] = {{0, 0, -1}, 0.0f, {-1, 0, 0}, sx};

    const float* chamfers[3] = {p.chamferX, p.chamferY, p.chamferZ};
    const bool bPresent[6] = {true, true, true, true, true, true};
    const ConvexPlane faces[6] = {planes[0], planes[1], planes[2], planes[3], planes[4], planes[5]};
    AppendBoxEdgeChamfers(faces, planes, planeCount, bPresent, chamfers, {sx, thickness, len}, p.chamferSegments);

    const float eps = GEOMETRY_EPSILON * glm::max(1.0f, glm::max(sx, glm::max(thickness + glm::abs(p.rise), len)));
    Core::Vector<Vec3> corners(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel);
    Core::Vector<Assets::FullVertex> vertices(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel);
    Core::Vector<uint32_t> indices(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel);
    BuildConvexFaces(planes, planeCount, eps, corners, vertices, indices);

    return FinalizeGeometry(Core::Span<const Assets::FullVertex>(vertices.Data(), vertices.Size()), Core::Span<const uint32_t>(indices.Data(), indices.Size()));
}

bool ProceduralModelLoadSlot::GeneratePilaster(const Assets::PilasterParams& p)
{
    ZoneScopedN("GeneratePilaster");

    Core::Vector<Vec3> corners(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel);
    Core::Vector<Assets::FullVertex> vertices(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel);
    Core::Vector<uint32_t> indices(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel);

    const int32_t segmentCount = glm::clamp(p.segmentCount, 1, Assets::MAX_PILASTER_SEGMENTS);
    float y0 = 0.0f;
    for (int32_t i = 0; i < segmentCount; ++i) {
        const float h = p.segments[i].height;
        const float y1 = y0 + h;
        glm::vec2 bottom, top;
        Assets::PilasterSegmentSizes(p, i, bottom, top);
        const bool bEmpty = h <= POSITION_EPSILON || glm::max(bottom.x, top.x) <= POSITION_EPSILON || glm::max(bottom.y, top.y) <= POSITION_EPSILON;
        if (!bEmpty) {
            const Vec3 sideN = glm::normalize(Vec3(h, 0.5f * (bottom.x - top.x), 0.0f));
            const Vec3 frontN = glm::normalize(Vec3(0.0f, bottom.y - top.y, h));
            const float sideD = glm::dot(sideN, Vec3(0.5f * bottom.x, y0, 0.0f));
            ConvexPlane planes[6];
            planes[0] = {sideN, sideD, {0, 0, -1}, 0.0f};
            planes[1] = {{-sideN.x, sideN.y, 0.0f}, sideD, {0, 0, 1}, 0.0f};
            planes[2] = {{0, 1, 0}, y1, {-1, 0, 0}, 0.0f};
            planes[3] = {{0, -1, 0}, -y0, {1, 0, 0}, 0.0f};
            planes[4] = {frontN, glm::dot(frontN, Vec3(0.0f, y0, bottom.y)), {1, 0, 0}, 0.0f};
            planes[5] = {{0, 0, -1}, 0.0f, {-1, 0, 0}, 0.0f};

            const float eps = GEOMETRY_EPSILON * glm::max(1.0f, glm::max(y1, glm::max(bottom.x, bottom.y)));
            corners.Clear();
            BuildConvexFaces(planes, 6, eps, corners, vertices, indices);
        }
        y0 = y1;
    }

    if (indices.IsEmpty()) { return false; }
    return FinalizeGeometry(Core::Span<const Assets::FullVertex>(vertices.Data(), vertices.Size()), Core::Span<const uint32_t>(indices.Data(), indices.Size()));
}

bool ProceduralModelLoadSlot::GenerateCofferedSlab(const Assets::CofferedSlabParams& p)
{
    ZoneScopedN("GenerateCofferedSlab");
    if (p.bPolar) {
        Core::Vector<Assets::FullVertex> polarVertices(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel);
        Core::Vector<uint32_t> polarIndices(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel);
        if (!GeneratePolarCofferedSlabGeometry(p, memoryManager->AssetsScratch(), polarVertices, polarIndices)) { return false; }
        return FinalizeGeometry(polarVertices, polarIndices);
    }

    const float sx = glm::max(p.sizeX, 0.01f);
    const float sz = glm::max(p.sizeZ, 0.01f);
    const float beamDepth = glm::max(p.beamDepth, 0.0f);
    const float top = beamDepth + glm::max(p.slabThickness, 0.001f);
    const int32_t cellsX = glm::clamp(p.cellsX, 1, 64);
    const int32_t cellsZ = glm::clamp(p.cellsZ, 1, 64);

    glm::vec2 bandsX[Assets::MAX_COFFERED_BANDS];
    glm::vec2 bandsZ[Assets::MAX_COFFERED_BANDS];
    const int32_t bandCountX = beamDepth > 0.0f ? Assets::CofferedSlabBeamBands(p, sx, cellsX, bandsX, Assets::MAX_COFFERED_BANDS) : 0;
    const int32_t bandCountZ = beamDepth > 0.0f ? Assets::CofferedSlabBeamBands(p, sz, cellsZ, bandsZ, Assets::MAX_COFFERED_BANDS) : 0;

    Core::Vector<float> xs(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel);
    Core::Vector<float> zs(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel);
    auto addBreaks = [](Core::Vector<float>& out, float size, const glm::vec2* bands, int32_t bandCount) {
        out.PushBack(0.0f);
        out.PushBack(size);
        for (int32_t b = 0; b < bandCount; ++b) {
            out.PushBack(bands[b].x);
            out.PushBack(bands[b].y);
        }
        std::sort(out.Data(), out.Data() + out.Size());
        size_t unique = 1;
        for (size_t i = 1; i < out.Size(); ++i) {
            if (out[i] - out[unique - 1] > GEOMETRY_EPSILON) { out[unique++] = out[i]; }
        }
        while (out.Size() > unique) { out.PopBack(); }
    };
    const Assets::CofferedSlabArc arc = Assets::CofferedSlabArcOf(p);
    const int32_t arcSegments = Assets::CofferedSlabArcSegments(p);
    for (int32_t k = 1; k < arcSegments; ++k) { xs.PushBack(sx * static_cast<float>(k) / static_cast<float>(arcSegments)); }
    addBreaks(xs, sx, bandsX, bandCountX);
    addBreaks(zs, sz, bandsZ, bandCountZ);

    auto inBand = [](float v, const glm::vec2* bands, int32_t bandCount) {
        for (int32_t b = 0; b < bandCount; ++b) {
            if (v > bands[b].x && v < bands[b].y) { return true; }
        }
        return false;
    };
    const size_t nx = xs.Size() - 1;
    const size_t nz = zs.Size() - 1;
    Core::Vector<float> bottomY(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel);
    bottomY.Reserve(nx * nz);
    for (size_t j = 0; j < nz; ++j) {
        const float cz = 0.5f * (zs[j] + zs[j + 1]);
        for (size_t i = 0; i < nx; ++i) {
            const float cx = 0.5f * (xs[i] + xs[i + 1]);
            bottomY.PushBack(inBand(cx, bandsX, bandCountX) || inBand(cz, bandsZ, bandCountZ) ? 0.0f : beamDepth);
        }
    }
    auto cellBottom = [&](size_t i, size_t j) { return bottomY[j * nx + i]; };

    Core::Vector<Assets::FullVertex> vertices(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel);
    Core::Vector<uint32_t> indices(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel);
    // Corners in cyclic order; flipped to wind counter-clockwise around n.
    auto addQuad = [&](const Vec3& n, Vec3 q0, Vec3 q1, Vec3 q2, Vec3 q3) {
        if (glm::dot(glm::cross(q1 - q0, q2 - q0), n) < 0.0f) { std::swap(q1, q3); }
        Vec3 t;
        if (glm::abs(n.y) > 0.5f) { t = {n.y > 0.0f ? -1.0f : 1.0f, 0.0f, 0.0f}; }
        else if (glm::abs(n.x) > 0.5f) { t = {0.0f, 0.0f, -n.x}; }
        else { t = {n.z, 0.0f, 0.0f}; }
        const Vec3 b = glm::cross(n, t);
        const auto base = static_cast<uint32_t>(vertices.Size());
        for (const Vec3& q : {q0, q1, q2, q3}) {
            Assets::FullVertex v{};
            v.position = q;
            v.normal = n;
            v.uv = {glm::dot(q, t), glm::dot(q, b)};
            v.tangent = {t.x, t.y, t.z, 1.0f};
            v.color = {1, 1, 1, 1};
            vertices.PushBack(v);
        }
        for (const uint32_t k : {0u, 1u, 2u, 0u, 2u, 3u}) { indices.PushBack(base + k); }
    };

    for (size_t i = 0; i < nx; ++i) {
        addQuad({0, 1, 0}, {xs[i], top, 0}, {xs[i + 1], top, 0}, {xs[i + 1], top, sz}, {xs[i], top, sz});
    }
    for (size_t j = 0; j < nz; ++j) {
        for (size_t i = 0; i < nx; ++i) {
            const float y = cellBottom(i, j);
            addQuad({0, -1, 0}, {xs[i], y, zs[j]}, {xs[i + 1], y, zs[j]}, {xs[i + 1], y, zs[j + 1]}, {xs[i], y, zs[j + 1]});
        }
    }
    // Beam sides face the coffer, whose underside is higher.
    for (size_t j = 0; j < nz; ++j) {
        for (size_t i = 1; i < nx; ++i) {
            const float a = cellBottom(i - 1, j);
            const float b = cellBottom(i, j);
            if (a == b) { continue; }
            const float x = xs[i];
            const float lo = glm::min(a, b);
            const float hi = glm::max(a, b);
            addQuad({a > b ? -1.0f : 1.0f, 0, 0}, {x, lo, zs[j]}, {x, lo, zs[j + 1]}, {x, hi, zs[j + 1]}, {x, hi, zs[j]});
        }
    }
    for (size_t j = 1; j < nz; ++j) {
        for (size_t i = 0; i < nx; ++i) {
            const float a = cellBottom(i, j - 1);
            const float b = cellBottom(i, j);
            if (a == b) { continue; }
            const float z = zs[j];
            const float lo = glm::min(a, b);
            const float hi = glm::max(a, b);
            addQuad({0, 0, a > b ? -1.0f : 1.0f}, {xs[i], lo, z}, {xs[i + 1], lo, z}, {xs[i + 1], hi, z}, {xs[i], hi, z});
        }
    }
    for (size_t j = 0; j < nz; ++j) {
        const float y0 = cellBottom(0, j);
        const float y1 = cellBottom(nx - 1, j);
        addQuad({-1, 0, 0}, {0, y0, zs[j]}, {0, y0, zs[j + 1]}, {0, top, zs[j + 1]}, {0, top, zs[j]});
        addQuad({1, 0, 0}, {sx, y1, zs[j]}, {sx, y1, zs[j + 1]}, {sx, top, zs[j + 1]}, {sx, top, zs[j]});
    }
    for (size_t i = 0; i < nx; ++i) {
        const float y0 = cellBottom(i, 0);
        const float y1 = cellBottom(i, nz - 1);
        addQuad({0, 0, -1}, {xs[i], y0, 0}, {xs[i + 1], y0, 0}, {xs[i + 1], top, 0}, {xs[i], top, 0});
        addQuad({0, 0, 1}, {xs[i], y1, sz}, {xs[i + 1], y1, sz}, {xs[i + 1], top, sz}, {xs[i], top, sz});
    }

    if (arc.IsBent()) {
        for (size_t i = 0; i < vertices.Size(); ++i) {
            Assets::FullVertex& v = vertices[i];
            const float x = v.position.x;
            v.position = arc.Point(v.position);
            v.normal = arc.Direction(x, v.normal);
            const Vec3 t = arc.Direction(x, Vec3(v.tangent.x, v.tangent.y, v.tangent.z));
            v.tangent = {t.x, t.y, t.z, v.tangent.w};
        }
    }

    return FinalizeGeometry(Core::Span<const Assets::FullVertex>(vertices.Data(), vertices.Size()), Core::Span<const uint32_t>(indices.Data(), indices.Size()));
}

bool ProceduralModelLoadSlot::GenerateTerrace(const Assets::TerraceParams& p)
{
    ZoneScopedN("GenerateTerrace");
    if (p.profile == Assets::TerraceProfile::Ramp) { return GenerateTerraceRamp(p); }

    const int32_t levels = Assets::TerraceLevelCount(p);
    const float run = Assets::TerraceRun(p);
    const bool bUp = p.direction == Assets::TerraceDirection::Up;
    const float chamfer = glm::clamp(p.stepChamfer, 0.0f, 0.45f * glm::min(run, p.stepRise));
    const bool bNegX = (p.sides & Assets::TERRACE_SIDE_NEG_X) != 0;
    const bool bPosX = (p.sides & Assets::TERRACE_SIDE_POS_X) != 0;
    const bool bNegZ = (p.sides & Assets::TERRACE_SIDE_NEG_Z) != 0;
    const bool bPosZ = (p.sides & Assets::TERRACE_SIDE_POS_Z) != 0;

    Core::Vector<float> xs(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel);
    Core::Vector<float> zs(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel);
    for (int32_t k = 0; k < levels; ++k) {
        const Assets::TerraceRect r = Assets::TerraceLevelRect(p, run, k);
        xs.PushBack(r.x0);
        xs.PushBack(r.x1);
        zs.PushBack(r.z0);
        zs.PushBack(r.z1);
        // A grid line one chamfer in from each nosing, on its high side: inside the level going up, outside the next level going down.
        if (chamfer > 0.0f && (bUp || k > 0)) {
            const float inset = bUp ? chamfer : -chamfer;
            if (bNegX) { xs.PushBack(r.x0 + inset); }
            if (bPosX) { xs.PushBack(r.x1 - inset); }
            if (bNegZ) { zs.PushBack(r.z0 + inset); }
            if (bPosZ) { zs.PushBack(r.z1 - inset); }
        }
    }
    auto uniqueSorted = [](Core::Vector<float>& v) {
        std::ranges::sort(v);
        size_t n = 0;
        for (size_t i = 0; i < v.Size(); ++i) {
            if (n == 0 || v[i] - v[n - 1] > GEOMETRY_EPSILON) { v[n++] = v[i]; }
        }
        v.Resize(n);
    };
    uniqueSorted(xs);
    uniqueSorted(zs);
    if (xs.Size() < 2 || zs.Size() < 2) { return false; }

    const size_t cellsX = xs.Size() - 1;
    const size_t cellsZ = zs.Size() - 1;
    Core::Vector<float> heights(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel);
    heights.Resize(cellsX * cellsZ);
    Core::Vector<int32_t> cellLevels(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel);
    cellLevels.Resize(cellsX * cellsZ);
    for (size_t j = 0; j < cellsZ; ++j) {
        for (size_t i = 0; i < cellsX; ++i) {
            const float cx = (xs[i] + xs[i + 1]) * 0.5f;
            const float cz = (zs[j] + zs[j + 1]) * 0.5f;
            int32_t level = 0;
            while (level + 1 < levels) {
                const Assets::TerraceRect r = Assets::TerraceLevelRect(p, run, level + 1);
                if (cx < r.x0 || cx > r.x1 || cz < r.z0 || cz > r.z1) { break; }
                ++level;
            }
            heights[j * cellsX + i] = !p.bFloor && level + 1 == levels ? 0.0f : Assets::TerraceLevelHeight(p, level);
            cellLevels[j * cellsX + i] = level;
        }
    }

    // Distance (largest axis) from a point on a level to the nearest lower ground past a nosing; the chamfer drops the top by what is left of it.
    auto nosingDistance = [&](int32_t level, float x, float z) {
        constexpr float NO_NOSING = 1e30f;
        if (bUp) {
            const Assets::TerraceRect r = Assets::TerraceLevelRect(p, run, level);
            float s = NO_NOSING;
            if (bNegX) { s = glm::min(s, x - r.x0); }
            if (bPosX) { s = glm::min(s, r.x1 - x); }
            if (bNegZ) { s = glm::min(s, z - r.z0); }
            if (bPosZ) { s = glm::min(s, r.z1 - z); }
            return s;
        }
        if (level + 1 >= levels) { return NO_NOSING; }
        const Assets::TerraceRect r = Assets::TerraceLevelRect(p, run, level + 1);
        return glm::max(glm::max(glm::max(r.x0 - x, x - r.x1), glm::max(r.z0 - z, z - r.z1)), 0.0f);
    };
    auto topAt = [&](int64_t i, int64_t j, size_t vi, size_t vj) -> float {
        if (i < 0 || j < 0 || i >= static_cast<int64_t>(cellsX) || j >= static_cast<int64_t>(cellsZ)) { return 0.0f; }
        const size_t cell = static_cast<size_t>(j) * cellsX + static_cast<size_t>(i);
        const float h = heights[cell];
        if (h <= 0.0f || chamfer <= 0.0f) { return h; }
        return h - glm::max(0.0f, chamfer - glm::max(nosingDistance(cellLevels[cell], xs[vi], zs[vj]), 0.0f));
    };

    Core::Vector<Assets::FullVertex> vertices(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel);
    Core::Vector<uint32_t> indices(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel);

    auto addQuad = [&](Vec3 n, Vec3 t, const Vec3 (&v)[4], const Vec2 (&uv)[4]) {
        AppendTerracePolygon(vertices, indices, n, t, v, uv, 4);
    };
    auto addTop = [&](const Vec3* v, int count) {
        Vec3 n{0.0f};
        Vec2 uv[4];
        for (int c = 0; c < count; ++c) {
            n += glm::cross(v[c], v[(c + 1) % count]);
            uv[c] = {v[c].x, v[c].z};
        }
        if (glm::dot(n, n) < DIVISION_EPSILON * DIVISION_EPSILON) { return; }
        n = glm::normalize(n.y < 0.0f ? -n : n);
        AppendTerracePolygon(vertices, indices, n, {1, 0, 0}, v, uv, count);
    };

    for (size_t j = 0; j < cellsZ; ++j) {
        for (size_t i = 0; i < cellsX; ++i) {
            if (heights[j * cellsX + i] <= 0.0f) { continue; }
            const float x0 = xs[i], x1 = xs[i + 1], z0 = zs[j], z1 = zs[j + 1];
            const auto ci = static_cast<int64_t>(i);
            const auto cj = static_cast<int64_t>(j);
            const Vec3 top[4] = {{x0, topAt(ci, cj, i, j), z0}, {x1, topAt(ci, cj, i + 1, j), z0}, {x1, topAt(ci, cj, i + 1, j + 1), z1}, {x0, topAt(ci, cj, i, j + 1), z1}};
            if (glm::abs(top[0].y + top[2].y - top[1].y - top[3].y) < GEOMETRY_EPSILON) {
                addTop(top, 4);
            }
            else if (glm::abs(top[0].y - top[2].y) > glm::abs(top[1].y - top[3].y)) {
                const Vec3 a[3] = {top[0], top[1], top[2]};
                const Vec3 b[3] = {top[0], top[2], top[3]};
                addTop(a, 3);
                addTop(b, 3);
            }
            else {
                const Vec3 a[3] = {top[0], top[1], top[3]};
                const Vec3 b[3] = {top[1], top[2], top[3]};
                addTop(a, 3);
                addTop(b, 3);
            }
            addQuad({0, -1, 0}, {1, 0, 0}, {{x0, 0, z0}, {x1, 0, z0}, {x1, 0, z1}, {x0, 0, z1}}, {{x0, z0}, {x1, z0}, {x1, z1}, {x0, z1}});
        }
    }

    auto addWall = [&](Vec3 a, Vec3 b, float la, float lb, float ha, float hb, Vec3 n) {
        if (glm::abs(ha - la) < GEOMETRY_EPSILON && glm::abs(hb - lb) < GEOMETRY_EPSILON) { return; }
        const bool bAlongZ = n.x != 0.0f;
        const Vec3 v[4] = {{a.x, la, a.z}, {b.x, lb, b.z}, {b.x, hb, b.z}, {a.x, ha, a.z}};
        Vec2 uv[4];
        for (int c = 0; c < 4; ++c) { uv[c] = {bAlongZ ? v[c].z : v[c].x, v[c].y}; }
        AppendTerracePolygon(vertices, indices, n, bAlongZ ? Vec3(0, 0, 1) : Vec3(1, 0, 0), v, uv, 4);
    };

    for (size_t j = 0; j < cellsZ; ++j) {
        for (size_t i = 0; i <= cellsX; ++i) {
            const auto li = static_cast<int64_t>(i) - 1;
            const auto ri = static_cast<int64_t>(i);
            const auto cj = static_cast<int64_t>(j);
            const float l0 = topAt(li, cj, i, j), l1 = topAt(li, cj, i, j + 1);
            const float r0 = topAt(ri, cj, i, j), r1 = topAt(ri, cj, i, j + 1);
            const bool bLeftHigher = l0 + l1 > r0 + r1;
            addWall({xs[i], 0, zs[j]}, {xs[i], 0, zs[j + 1]}, glm::min(l0, r0), glm::min(l1, r1), glm::max(l0, r0), glm::max(l1, r1), {bLeftHigher ? 1.0f : -1.0f, 0, 0});
        }
    }
    for (size_t j = 0; j <= cellsZ; ++j) {
        for (size_t i = 0; i < cellsX; ++i) {
            const auto bj = static_cast<int64_t>(j) - 1;
            const auto fj = static_cast<int64_t>(j);
            const auto ci = static_cast<int64_t>(i);
            const float b0 = topAt(ci, bj, i, j), b1 = topAt(ci, bj, i + 1, j);
            const float f0 = topAt(ci, fj, i, j), f1 = topAt(ci, fj, i + 1, j);
            const bool bBackHigher = b0 + b1 > f0 + f1;
            addWall({xs[i], 0, zs[j]}, {xs[i + 1], 0, zs[j]}, glm::min(b0, f0), glm::min(b1, f1), glm::max(b0, f0), glm::max(b1, f1), {0, 0, bBackHigher ? 1.0f : -1.0f});
        }
    }

    if (indices.IsEmpty()) { return false; }
    return FinalizeGeometry(Core::Span<const Assets::FullVertex>(vertices.Data(), vertices.Size()), Core::Span<const uint32_t>(indices.Data(), indices.Size()));
}

bool ProceduralModelLoadSlot::GenerateTube(const Assets::TubeParams& p)
{
    ZoneScopedN("GenerateTube");

    constexpr int32_t ANGLES = Assets::TUBE_ANGLE_STEPS;
    constexpr int32_t CAP_CENTRE = ANGLES;
    constexpr uint32_t UNSET = ~0u;
    Core::TlsfAllocator* scratch = &memoryManager->AssetsScratch();
    const int32_t links = p.Links();
    const int32_t ringsPerLink = p.RingsPerLink();
    const int32_t rings = links * ringsPerLink;
    const int32_t sideKeys = (rings + 1) * (ANGLES + 1);

    Core::HeapArray<uint32_t> lookup(scratch, Core::AllocTag::AssetModel, sideKeys + 2 * (ANGLES + 1));
    for (size_t i = 0; i < lookup.Size(); ++i) { lookup[i] = UNSET; }
    const auto sideKey = [&](int32_t h, int32_t a) { return h * (ANGLES + 1) + a; };
    const auto capKey = [&](bool bTop, int32_t a) { return sideKeys + (bTop ? ANGLES + 1 : 0) + a; };

    Core::Vector<Assets::FullVertex> vertices(scratch, Core::AllocTag::AssetModel);
    vertices.Reserve(Assets::TubeLodVertexCount(p, 0));
    const auto add = [&](int32_t key, const Assets::FullVertex& v) {
        if (lookup[key] != UNSET) { return; }
        lookup[key] = static_cast<uint32_t>(vertices.Size());
        vertices.PushBack(v);
    };
    const auto sideVertex = [&](int32_t h, int32_t a) {
        const float theta = TAU * static_cast<float>(a) / ANGLES;
        const float c = glm::cos(theta);
        const float s = glm::sin(theta);
        const float y = static_cast<float>(h) / static_cast<float>(ringsPerLink);
        return Assets::FullVertex{
            .position = {c, y, s}, .uv = {static_cast<float>(a) / ANGLES, y}, .normal = {c, 0.0f, s}, .tangent = {-s, 0.0f, c, -1.0f}, .color = Vec4(1.0f)};
    };
    const auto capVertex = [&](bool bTop, int32_t a) {
        const float y = bTop ? static_cast<float>(links) : 0.0f;
        const float theta = TAU * static_cast<float>(a) / ANGLES;
        const Vec2 r = a == CAP_CENTRE ? Vec2(0.0f) : Vec2(glm::cos(theta), glm::sin(theta));
        return Assets::FullVertex{
            .position = {r.x, y, r.y}, .uv = 0.5f + 0.5f * r, .normal = {0.0f, bTop ? 1.0f : -1.0f, 0.0f}, .tangent = {1.0f, 0.0f, 0.0f, bTop ? -1.0f : 1.0f}, .color = Vec4(1.0f)};
    };
    const auto addCap = [&](bool bTop, int32_t step) {
        add(capKey(bTop, CAP_CENTRE), capVertex(bTop, CAP_CENTRE));
        for (int32_t a = 0; a < ANGLES; a += step) { add(capKey(bTop, a), capVertex(bTop, a)); }
    };

    uint32_t prefix[LOD_COUNT]{};
    for (int32_t lod = LOD_COUNT - 1; lod >= 0; --lod) {
        const int32_t step = ANGLES / p.LodSides(static_cast<uint32_t>(lod));
        const int32_t ringStep = p.LodRingStep(static_cast<uint32_t>(lod));
        for (int32_t h = 0; h <= rings; h += ringStep) {
            if (h == 0) { addCap(false, step); }
            for (int32_t a = 0; a <= ANGLES; a += step) { add(sideKey(h, a), sideVertex(h, a)); }
            if (h == rings) { addCap(true, step); }
        }
        prefix[lod] = static_cast<uint32_t>(vertices.Size());
        assert(prefix[lod] == Assets::TubeLodVertexCount(p, static_cast<uint32_t>(lod)));
    }

    MeshletLods lods;
    for (uint32_t lod = 0; lod < LOD_COUNT; ++lod) {
        const int32_t sides = p.LodSides(lod);
        const int32_t step = ANGLES / sides;
        const int32_t ringStep = p.LodRingStep(lod);
        const size_t indexCount = static_cast<size_t>(6 * sides * (rings / ringStep + 1));
        Core::HeapArray<uint32_t> indices(scratch, Core::AllocTag::AssetModel, indexCount);
        size_t cursor = 0;
        const auto tri = [&](uint32_t a, uint32_t b, uint32_t c) {
            assert(a < prefix[lod] && b < prefix[lod] && c < prefix[lod]);
            indices[cursor++] = a;
            indices[cursor++] = b;
            indices[cursor++] = c;
        };
        for (int32_t h = 0; h < rings; h += ringStep) {
            for (int32_t a0 = 0; a0 < ANGLES; a0 += step) {
                const uint32_t i00 = lookup[sideKey(h, a0)];
                const uint32_t i01 = lookup[sideKey(h, a0 + step)];
                const uint32_t i10 = lookup[sideKey(h + ringStep, a0)];
                const uint32_t i11 = lookup[sideKey(h + ringStep, a0 + step)];
                tri(i00, i10, i01);
                tri(i01, i10, i11);
            }
        }
        for (int32_t a0 = 0; a0 < ANGLES; a0 += step) {
            const int32_t a1 = (a0 + step) % ANGLES;
            tri(lookup[capKey(false, CAP_CENTRE)], lookup[capKey(false, a0)], lookup[capKey(false, a1)]);
            tri(lookup[capKey(true, CAP_CENTRE)], lookup[capKey(true, a1)], lookup[capKey(true, a0)]);
        }
        assert(cursor == indexCount);

        if (moduleSinkVertices != nullptr) {
            return FinalizeGeometry(Core::Span<const Assets::FullVertex>(vertices.Data(), vertices.Size()), Core::Span<const uint32_t>(indices.Data(), indices.Size()));
        }

        meshopt_optimizeVertexCache(indices.Data(), indices.Data(), indexCount, prefix[lod]);
        meshopt_optimizeOverdraw(indices.Data(), indices.Data(), indexCount, &vertices[0].position.x, prefix[lod], sizeof(Assets::FullVertex), 1.05f);
        lods[lod].indexCount = static_cast<uint32_t>(indexCount);
        lods[lod].indices = std::move(indices);
    }

    BuildMeshletsForLods(scratch, Core::AllocTag::AssetModel, Core::Span<const FullVertex>(vertices.Data(), vertices.Size()), LOD_COUNT, lods);
    return WriteSinglePrimitive(Core::Span<FullVertex>(vertices.Data(), vertices.Size()), lods, LOD_COUNT);
}

bool ProceduralModelLoadSlot::GenerateModule(const Assets::ModuleParams& p)
{
    ZoneScopedN("GenerateModule");

    Core::Vector<Assets::FullVertex> vertices(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel);
    Core::Vector<uint32_t> indices(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel);
    Core::InlineVector<ModuleGroupRange, Assets::MAX_MODULE_SLOTS> groups;

    moduleSinkVertices = &vertices;
    moduleSinkIndices = &indices;
    bool bOk = true;
    for (int32_t slot = 0; slot < Assets::MAX_MODULE_SLOTS && bOk; slot++) {
        const auto indexStart = static_cast<uint32_t>(indices.Size());
        for (const Assets::ModulePart& part : p.parts) {
            if (part.materialSlot != slot || std::holds_alternative<std::monostate>(part.shape)) { continue; }
            const size_t base = vertices.Size();
            Assets::ProceduralParams shape = part.shape;
            if (!GenerateShapeVariant(shape)) {
                bOk = false;
                break;
            }
            const glm::mat3 rot = glm::mat3_cast(part.rotation);
            for (size_t i = base; i < vertices.Size(); ++i) {
                Assets::FullVertex& v = vertices[i];
                v.position = rot * v.position + part.offset;
                v.normal = rot * v.normal;
                const Vec3 t = rot * Vec3(v.tangent.x, v.tangent.y, v.tangent.z);
                v.tangent = {t.x, t.y, t.z, v.tangent.w};
            }
        }
        const auto count = static_cast<uint32_t>(indices.Size()) - indexStart;
        if (bOk && count > 0) {
            groups.PushBack({indexStart, count, slot});
        }
    }
    moduleSinkVertices = nullptr;
    moduleSinkIndices = nullptr;
    if (!bOk || groups.IsEmpty()) { return false; }

    return FinalizeGeometryGroups(Core::Span<const Assets::FullVertex>(vertices.Data(), vertices.Size()), Core::Span<const uint32_t>(indices.Data(), indices.Size()),
                                  Core::Span<const ModuleGroupRange>(groups.Data(), groups.Size()));
}

bool ProceduralModelLoadSlot::GenerateArch(const Assets::ArchParams& p)
{
    ZoneScopedN("GenerateArch");

    const int N = std::max(1, p.sides);
    const float outerR = p.width * 0.5f;
    const float innerR = std::max(0.01f, outerR - p.thickness);
    const float legH = std::max(0.0f, p.height - outerR);
    const float depth = p.depth;
    const auto pi = glm::pi<float>();

    // Build outer and inner arc contour points (in XY)
    // N=1 special case: rectangular top (3 segments) instead of degenerate zero-height arc.
    // The rectangle extends up by outerR to match the visual "depth" of the arch sides.
    const int arcSize = (N == 1) ? 4 : (N + 1);
    Core::HeapArray<Vec2> outerArc(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel, arcSize);
    Core::HeapArray<Vec2> innerArc(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel, arcSize);
    if (N == 1) {
        outerArc[0] = {outerR, legH}; outerArc[1] = {outerR, legH + outerR};
        outerArc[2] = {-outerR, legH + outerR}; outerArc[3] = {-outerR, legH};
        innerArc[0] = {innerR, legH}; innerArc[1] = {innerR, legH + innerR};
        innerArc[2] = {-innerR, legH + innerR}; innerArc[3] = {-innerR, legH};
    }
    else {
        for (int i = 0; i <= N; i++) {
            const float theta = pi * static_cast<float>(i) / static_cast<float>(N);
            outerArc[i] = {outerR * cosf(theta), legH + outerR * sinf(theta)};
            innerArc[i] = {innerR * cosf(theta), legH + innerR * sinf(theta)};
        }
    }

    // Outer contour: bottom-right, arc points, bottom-left
    // Inner contour: same structure
    const int cSize = arcSize + 2;
    Core::HeapArray<Vec2> outerC(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel, cSize);
    Core::HeapArray<Vec2> innerC(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel, cSize);
    outerC[0] = {outerR, 0};
    for (int i = 0; i < arcSize; i++) { outerC[i + 1] = outerArc[i]; }
    outerC[cSize - 1] = {-outerR, 0};
    innerC[0] = {innerR, 0};
    for (int i = 0; i < arcSize; i++) { innerC[i + 1] = innerArc[i]; }
    innerC[cSize - 1] = {-innerR, 0};

    const int M = cSize;

    // 4 sets of (M-1) quads + 2 bottom cap quads; each quad: 4 verts, 6 indices
    Core::Vector<Assets::FullVertex> vertices(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel, 16 * M - 8);
    Core::Vector<uint32_t> indices(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel, 24 * M - 12);

    // Helper: add a flat quad with given normal and basic UV
    auto addQuad = [&](Vec3 v0, Vec3 v1, Vec3 v2, Vec3 v3, Vec3 n) {
        auto base = static_cast<uint32_t>(vertices.Size());
        const Vec3 absN = glm::abs(n);
        const bool flipU = (absN.x >= absN.y && absN.x >= absN.z && n.x > 0.0f)
                           || (absN.y >= absN.x && absN.y >= absN.z && n.y > 0.0f)
                           || (absN.z >= absN.x && absN.z >= absN.y && n.z < 0.0f);
        auto push = [&](Vec3 pos) {
            Assets::FullVertex v{};
            v.position = pos;
            v.normal = n;
            v.uv = {flipU ? -pos.x : pos.x, pos.y};
            v.tangent = {1, 0, 0, 1};
            v.color = {1, 1, 1, 1};
            vertices.PushBack(v);
        };
        push(v0);
        push(v1);
        push(v2);
        push(v3);
        const uint32_t quad[] = {base, base + 1, base + 2, base, base + 2, base + 3};
        indices.Append(quad, quad + 6);
    };

    // Front face (z=0, normal (0,0,-1)): pair outer and inner contour segments
    for (int i = 0; i < M - 1; i++) {
        addQuad(
            {outerC[i].x, outerC[i].y, 0},
            {innerC[i].x, innerC[i].y, 0},
            {innerC[i + 1].x, innerC[i + 1].y, 0},
            {outerC[i + 1].x, outerC[i + 1].y, 0},
            {0, 0, -1});
    }

    // Back face (z=depth, normal (0,0,1)): reversed winding
    for (int i = 0; i < M - 1; i++) {
        addQuad(
            {outerC[i + 1].x, outerC[i + 1].y, depth},
            {innerC[i + 1].x, innerC[i + 1].y, depth},
            {innerC[i].x, innerC[i].y, depth},
            {outerC[i].x, outerC[i].y, depth},
            {0, 0, 1});
    }

    // Smooth-normal quad: per-vertex normals at each end (nA at A, nB at B)
    auto addSmoothWallQuad = [&](Vec2 A, Vec2 B, Vec3 nA, Vec3 nB, bool reversed) {
        auto base = static_cast<uint32_t>(vertices.Size());
        auto push = [&](Vec3 pos, Vec3 n) {
            Assets::FullVertex v{};
            v.position = pos;
            v.normal = n;
            v.uv = {pos.x, pos.y};
            v.tangent = {1, 0, 0, 1};
            v.color = {1, 1, 1, 1};
            vertices.PushBack(v);
        };
        if (!reversed) {
            push({A.x, A.y, 0}, nA);
            push({B.x, B.y, 0}, nB);
            push({B.x, B.y, depth}, nB);
            push({A.x, A.y, depth}, nA);
        }
        else {
            push({B.x, B.y, 0}, nB);
            push({A.x, A.y, 0}, nA);
            push({A.x, A.y, depth}, nA);
            push({B.x, B.y, depth}, nB);
        }
        const uint32_t quad[] = {base, base + 1, base + 2, base, base + 2, base + 3};
        indices.Append(quad, quad + 6);
    };

    // Outer side walls: arc segments use smooth radial normals from (0, legH);
    // legs and rectangular top use flat edge-perpendicular normals.
    const bool bFillingCorners = p.bFillCorners && (N >= 2);
    for (int i = 0; i < M - 1; i++) {
        const Vec2 A = outerC[i], B = outerC[i + 1];
        const bool isArc = (N >= 2) && (i > 0) && (i < M - 2);
        if (isArc) {
            if (bFillingCorners) { continue; }
            const Vec3 nA = glm::normalize(Vec3{A.x, A.y - legH, 0.0f});
            const Vec3 nB = glm::normalize(Vec3{B.x, B.y - legH, 0.0f});
            addSmoothWallQuad(A, B, nA, nB, false);
        }
        else {
            const Vec2 d = B - A;
            addQuad({A.x, A.y, 0}, {B.x, B.y, 0}, {B.x, B.y, depth}, {A.x, A.y, depth},
                    glm::normalize(Vec3{d.y, -d.x, 0.0f}));
        }
    }

    if (bFillingCorners) {
        const Vec3 cornerR{outerR, legH + outerR, 0.0f};
        const Vec3 cornerL{-outerR, legH + outerR, 0.0f};
        const Vec3 cornerRd = cornerR + Vec3{0, 0, depth};
        const Vec3 cornerLd = cornerL + Vec3{0, 0, depth};
        for (int i = 0; i < arcSize - 1; i++) {
            const Vec2 A = outerArc[i], B = outerArc[i + 1];
            const Vec3 A0{A.x, A.y, 0}, B0{B.x, B.y, 0};
            const Vec3 Ad{A.x, A.y, depth}, Bd{B.x, B.y, depth};
            if (A.x >= 0.0f && B.x >= 0.0f) {
                addQuad(A0, B0, cornerR, cornerR, {0, 0, -1});
                addQuad(cornerRd, Bd, Ad, Ad, {0, 0, 1});
            }
            else if (A.x <= 0.0f && B.x <= 0.0f) {
                addQuad(A0, B0, cornerL, cornerL, {0, 0, -1});
                addQuad(cornerLd, Bd, Ad, Ad, {0, 0, 1});
            }
            else {
                addQuad(B0, cornerL, cornerR, A0, {0, 0, -1});
                addQuad(Ad, cornerRd, cornerLd, Bd, {0, 0, 1});
            }
        }
        // New exterior walls replacing the now-interior arc wall.
        addQuad({outerR, legH, 0}, {cornerR.x, cornerR.y, 0}, {cornerR.x, cornerR.y, depth}, {outerR, legH, depth}, {1, 0, 0});
        addQuad({cornerR.x, cornerR.y, 0}, {cornerL.x, cornerL.y, 0}, {cornerL.x, cornerL.y, depth}, {cornerR.x, cornerR.y, depth}, {0, 1, 0});
        addQuad({cornerL.x, cornerL.y, 0}, {-outerR, legH, 0}, {-outerR, legH, depth}, {cornerL.x, cornerL.y, depth}, {-1, 0, 0});
    }

    // Inner side walls: same but inward normals, reversed winding
    for (int i = 0; i < M - 1; i++) {
        const Vec2 A = innerC[i], B = innerC[i + 1];
        const bool isArc = (N >= 2) && (i > 0) && (i < M - 2);
        if (isArc) {
            const Vec3 nA = glm::normalize(Vec3{-A.x, legH - A.y, 0.0f});
            const Vec3 nB = glm::normalize(Vec3{-B.x, legH - B.y, 0.0f});
            addSmoothWallQuad(A, B, nA, nB, true);
        }
        else {
            const Vec2 d = B - A;
            addQuad({B.x, B.y, 0}, {A.x, A.y, 0}, {A.x, A.y, depth}, {B.x, B.y, depth},
                    glm::normalize(Vec3{-d.y, d.x, 0.0f}));
        }
    }

    // Bottom caps (y=0): right and left rectangles connecting outer to inner
    // Right: from (innerR, 0) to (outerR, 0)
    addQuad({innerR, 0, 0}, {outerR, 0, 0}, {outerR, 0, depth}, {innerR, 0, depth}, {0, -1, 0});
    // Left: from (-outerR, 0) to (-innerR, 0)
    addQuad({-outerR, 0, 0}, {-innerR, 0, 0}, {-innerR, 0, depth}, {-outerR, 0, depth}, {0, -1, 0});

    return FinalizeGeometry(vertices, indices);
}

bool ProceduralModelLoadSlot::GenerateWedge(const Assets::WedgeParams& p)
{
    ZoneScopedN("GenerateWedge");

    const float sx = p.sizeX, sy = p.sizeY, sz = p.sizeZ;
    if (sx <= 0.0f || sy <= 0.0f || sz <= 0.0f) return false;
    const float b = glm::max(p.baseHeight, 0.0f);
    const bool bBase = b > 0.0f;
    const float top = b + sy;

    const float slopeLen = glm::sqrt(sy * sy + sz * sz);
    const Vec3 slopeN = Vec3(0.0f, sz, -sy) / slopeLen;

    ConvexPlane planes[MAX_CONVEX_PLANES];
    int32_t planeCount = 0;
    planes[planeCount++] = {{1, 0, 0}, sx, {0, 0, -1}, sz};
    planes[planeCount++] = {{-1, 0, 0}, 0.0f, {0, 0, 1}, 0.0f};
    planes[planeCount++] = {slopeN, slopeN.y * b, {-1, 0, 0}, sx};
    planes[planeCount++] = {{0, -1, 0}, 0.0f, {1, 0, 0}, 0.0f};
    planes[planeCount++] = {{0, 0, 1}, sz, {1, 0, 0}, 0.0f};
    // Without a base the two front X edges are the one edge where the slope meets the bottom; chamfering it pulls the front face in.
    const float nose = bBase ? 0.0f : glm::clamp(glm::max(p.chamferX[0], p.chamferX[1]), 0.0f, 0.5f * sz);
    planes[planeCount++] = {{0, 0, -1}, -nose, {-1, 0, 0}, sx};
    const bool bSlab = Assets::WedgeIsSlab(p);
    const bool bFloating = bSlab && p.slabThickness < b;
    const ConvexPlane underside{-slopeN, -slopeN.y * (b - p.slabThickness), {1, 0, 0}, 0.0f};
    if (bSlab) { planes[planeCount++] = underside; }

    const float* chamfers[3] = {p.chamferX, p.chamferY, p.chamferZ};
    const ConvexPlane faces[6] = {planes[0], planes[1], planes[2], planes[3], planes[4], planes[5]};
    const bool bPresent[6] = {true, true, true, !bFloating, true, bBase};
    AppendBoxEdgeChamfers(faces, planes, planeCount, bPresent, chamfers, {sx, top, sz}, p.chamferSegments);
    if (bSlab) {
        const ConvexPlane undersideFaces[6] = {faces[0], faces[1], faces[2], underside, faces[4], faces[5]};
        const bool bUndersidePresent[6] = {true, true, false, true, true, bFloating};
        const float noChamfer[4] = {};
        const float* undersideChamfers[3] = {p.chamferX, noChamfer, p.chamferZ};
        AppendBoxEdgeChamfers(undersideFaces, planes, planeCount, bUndersidePresent, undersideChamfers, {sx, top, sz}, p.chamferSegments);
    }

    const float eps = GEOMETRY_EPSILON * glm::max(1.0f, glm::max(sx, glm::max(top, sz)));
    Core::Vector<Vec3> corners(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel);
    Core::Vector<Assets::FullVertex> vertices(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel);
    Core::Vector<uint32_t> indices(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel);
    BuildConvexFaces(planes, planeCount, eps, corners, vertices, indices);

    return FinalizeGeometry(Core::Span<const Assets::FullVertex>(vertices.Data(), vertices.Size()), Core::Span<const uint32_t>(indices.Data(), indices.Size()));
}

bool ProceduralModelLoadSlot::GenerateCone(const Assets::ConeParams& p)
{
    ZoneScopedN("GenerateCone");

    const int N = std::max(3, p.slices);
    const float r = p.radius;
    const float h = p.height;

    const float rt = std::min(p.topRadius, r);
    if (rt > POSITION_EPSILON) {
        Core::Vector<Assets::FullVertex> vertices(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel);
        Core::Vector<uint32_t> indices(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel);
        auto vert = [](Vec3 pos, Vec3 normal, Vec2 uv, Vec3 tangent) {
            Assets::FullVertex v{};
            v.position = pos;
            v.normal = normal;
            v.uv = uv;
            v.tangent = {tangent.x, tangent.y, tangent.z, 1.0f};
            v.color = {1, 1, 1, 1};
            return v;
        };

        const auto sideBase = static_cast<uint32_t>(vertices.Size());
        for (int j = 0; j <= N; j++) {
            const float angle = static_cast<float>(j) / static_cast<float>(N) * 2.0f * glm::pi<float>();
            const Vec3 dir{cosf(angle), 0.0f, sinf(angle)};
            const Vec3 normal = glm::normalize(h * dir + Vec3{0.0f, r - rt, 0.0f});
            const Vec3 tangent{-dir.z, 0.0f, dir.x};
            const float u = static_cast<float>(j) / static_cast<float>(N);
            vertices.PushBack(vert(dir * r, normal, {u, 0.0f}, tangent));
            vertices.PushBack(vert(dir * rt + Vec3{0.0f, h, 0.0f}, normal, {u, 1.0f}, tangent));
        }
        for (uint32_t j = 0; j < static_cast<uint32_t>(N); j++) {
            const uint32_t b0 = sideBase + 2 * j, t0 = b0 + 1, b1 = b0 + 2, t1 = b0 + 3;
            indices.PushBack(b0);
            indices.PushBack(t0);
            indices.PushBack(b1);
            indices.PushBack(b1);
            indices.PushBack(t0);
            indices.PushBack(t1);
        }

        auto addCap = [&](float y, float radius, bool bTop) {
            const auto capBase = static_cast<uint32_t>(vertices.Size());
            const Vec3 normal{0.0f, bTop ? 1.0f : -1.0f, 0.0f};
            vertices.PushBack(vert({0.0f, y, 0.0f}, normal, {0.5f, 0.5f}, {1.0f, 0.0f, 0.0f}));
            for (int j = 0; j < N; j++) {
                const float angle = static_cast<float>(j) / static_cast<float>(N) * 2.0f * glm::pi<float>();
                vertices.PushBack(vert({cosf(angle) * radius, y, sinf(angle) * radius}, normal, {cosf(angle) * 0.5f + 0.5f, sinf(angle) * 0.5f + 0.5f}, {1.0f, 0.0f, 0.0f}));
            }
            for (int j = 0; j < N; j++) {
                const uint32_t a = capBase + 1 + j;
                const uint32_t b = capBase + 1 + (j + 1) % N;
                indices.PushBack(capBase);
                indices.PushBack(bTop ? b : a);
                indices.PushBack(bTop ? a : b);
            }
        };
        if (p.bTopCapped) { addCap(h, rt, true); }
        if (p.bCapped) { addCap(0.0f, r, false); }

        return FinalizeGeometry(vertices, indices);
    }

    // par_shapes cone: Z-up, Z=0 base (radius=1), Z=1 apex (radius=0), no cap.
    // Smooth lateral normal: n = normalize(h*cx, r, h*cz) where (cx,cz) is the XZ unit direction.
    par_shapes_mesh* m = par_shapes_create_cone(N, 1);
    if (!m) return false;

    const int baseVerts = m->npoints;
    const int baseIdxs = m->ntriangles * 3;
    const int capVerts = p.bCapped ? (N + 1) : 0;
    const int capIdxs = p.bCapped ? N * 3 : 0;

    Core::HeapArray<Assets::FullVertex> vertices(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel, baseVerts + capVerts);
    Core::HeapArray<uint32_t> indices(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel, baseIdxs + capIdxs);

    // Remap to Y-up: engine = (par.x*r, par.z*h, -par.y*r)
    for (int i = 0; i < baseVerts; ++i) {
        const float px = m->points[i * 3 + 0], py = m->points[i * 3 + 1], pz = m->points[i * 3 + 2];
        const Vec3 pos = {px * r, pz * h, -py * r};
        vertices[i].position = pos;
        const float xzRadius = sqrtf(pos.x * pos.x + pos.z * pos.z);
        if (xzRadius > DIVISION_EPSILON) {
            vertices[i].normal = glm::normalize(Vec3{h * pos.x / xzRadius, r, h * pos.z / xzRadius});
        }
        else {
            vertices[i].normal = {0.0f, 1.0f, 0.0f}; // apex
        }
        vertices[i].uv = {atan2f(-pos.z, pos.x) / (2.0f * glm::pi<float>()) + 0.5f, pos.y / h};
        vertices[i].tangent = {1, 0, 0, 1};
        vertices[i].color = {1, 1, 1, 1};
    }
    for (int i = 0; i < baseIdxs; ++i) {
        indices[i] = static_cast<uint32_t>(m->triangles[i]);
    }
    par_shapes_free_mesh(m);

    if (p.bCapped) {
        size_t vi = baseVerts;
        size_t ii = baseIdxs;

        // Bottom cap (-Y): {center, ring[j], ring[j+1]} → -Y ✓
        auto capBase = static_cast<uint32_t>(vi);
        Assets::FullVertex cv{};
        cv.position = {0, 0, 0};
        cv.normal = {0, -1, 0};
        cv.uv = {0.5f, 0.5f};
        cv.tangent = {1, 0, 0, 1};
        cv.color = {1, 1, 1, 1};
        vertices[vi++] = cv;
        for (int j = 0; j < N; j++) {
            const float angle = static_cast<float>(j) / static_cast<float>(N) * 2.0f * glm::pi<float>();
            Assets::FullVertex v{};
            v.position = {cosf(angle) * r, 0.0f, sinf(angle) * r};
            v.normal = {0, -1, 0};
            v.uv = {cosf(angle) * 0.5f + 0.5f, sinf(angle) * 0.5f + 0.5f};
            v.tangent = {1, 0, 0, 1};
            v.color = {1, 1, 1, 1};
            vertices[vi++] = v;
        }
        for (int j = 0; j < N; j++) {
            indices[ii++] = capBase;
            indices[ii++] = capBase + 1 + j;
            indices[ii++] = capBase + 1 + (j + 1) % N;
        }
    }

    return FinalizeGeometry(vertices, indices);
}

bool ProceduralModelLoadSlot::GenerateDoor(const Assets::DoorParams& p)
{
    ZoneScopedN("GenerateDoor");

    const float w = p.width;
    const float h = p.height;
    const float d = p.depth;
    const float hA = p.archHeight;
    const int sides = std::max(2, p.sides);

    if (w <= 0.0f || h <= 0.0f || d <= 0.0f || hA < 0.0f || hA >= h) return false;

    const float archStart = h - hA; // Y where the rectangular leg ends

    // Compute arc parameters (general circular arc spanning width w with height hA).
    // Circle: center = (w/2, archStart - c), radius = hA + c, where c = (w²/4 - hA²)/(2·hA).
    // hA=0 → flat top (special-cased). hA=w/2 → semicircle (c=0). hA>w/2 → Gothic arch (c<0).
    float arcC = 0.0f, arcR = 0.0f, thetaStart = 0.0f, thetaEnd = glm::pi<float>();
    Vec2 arcCen{w * 0.5f, archStart};
    if (hA > 0.0f) {
        arcC = (w * w * 0.25f - hA * hA) / (2.0f * hA);
        arcCen = {w * 0.5f, archStart - arcC};
        arcR = hA + arcC;
        thetaStart = atan2f(arcC, w * 0.5f); // angle from center to (w, archStart)
        thetaEnd = glm::pi<float>() - thetaStart; // angle to (0, archStart)
    }

    // Build 2D profile polygon, CCW in XY.
    // Profile always closes: last vertex → (0,0) via the left (hinge) edge.
    // poly size: 2 base + arc(sides+1) or 2 flat points
    const int polySize = (hA > 0.0f) ? (sides + 3) : 4;
    Core::HeapArray<Vec2> poly(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel, polySize);
    size_t pi_ = 0;

    poly[pi_++] = {0.0f, 0.0f}; // bottom-left (hinge)

    const float seamX = p.bHalf ? w * 0.5f - p.gap : w;
    poly[pi_++] = {seamX, 0.0f}; // bottom-right / bottom-seam

    if (hA > 0.0f) {
        // Arc: full leaf θ=thetaStart→thetaEnd; half leaf θ from x=seamX→thetaEnd
        // arcFrom = acos(-gap/arcR) keeps the seam edge vertical (gap=0 → π/2 as before)
        const float arcFrom = p.bHalf ? acosf(glm::clamp(-p.gap / arcR, -1.0f, 1.0f)) : thetaStart;
        for (int i = 0; i <= sides; i++) {
            const float t = static_cast<float>(i) / static_cast<float>(sides);
            const float theta = arcFrom + (thetaEnd - arcFrom) * t;
            poly[pi_++] = {arcCen.x + arcR * cosf(theta), arcCen.y + arcR * sinf(theta)};
        }
        // poly.back() = (0, archStart); closing edge returns to (0,0)
    }
    else {
        // Flat top
        poly[pi_++] = {seamX, h};
        poly[pi_++] = {0.0f, h};
    }

    // bFlip: mirror about x=0 (door extends to -X) and reverse poly[1..] to maintain CCW
    if (p.bFlip) {
        for (auto& pt : poly) { pt.x = -pt.x; }
        std::reverse(poly.begin() + 1, poly.end());
    }

    const int M = static_cast<int>(poly.Size());

    // vertices: front M + back M + perimeter M*4; indices: front (M-2)*3 + back (M-2)*3 + perimeter M*6
    Core::Vector<Assets::FullVertex> vertices(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel, M * 6);
    Core::Vector<uint32_t> indices(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel, (M - 2) * 6 + M * 6);

    // Front face (Z=0, normal (0,0,-1)): fan with reversed winding so cross product = -Z
    {
        auto base = static_cast<uint32_t>(vertices.Size());
        for (const auto& pt : poly) {
            Assets::FullVertex v{};
            v.position = {pt.x, pt.y, 0.0f};
            v.normal = {0, 0, -1};
            v.uv = {-pt.x, pt.y};
            v.tangent = {-1, 0, 0, 1};
            v.color = {1, 1, 1, 1};
            vertices.PushBack(v);
        }
        for (int i = 1; i + 1 < M; i++) {
            const uint32_t tri[] = {base, base + (uint32_t)(i + 1), base + (uint32_t)i};
            indices.Append(tri, tri + 3);
        }
    }

    // Back face (Z=d, normal (0,0,1)): forward winding so cross product = +Z
    {
        auto base = static_cast<uint32_t>(vertices.Size());
        for (const auto& pt : poly) {
            Assets::FullVertex v{};
            v.position = {pt.x, pt.y, d};
            v.normal = {0, 0, 1};
            v.uv = {pt.x, pt.y};
            v.tangent = {1, 0, 0, 1};
            v.color = {1, 1, 1, 1};
            vertices.PushBack(v);
        }
        for (int i = 1; i + 1 < M; i++) {
            const uint32_t tri[] = {base, base + (uint32_t)i, base + (uint32_t)(i + 1)};
            indices.Append(tri, tri + 3);
        }
    }

    // Arc center may be mirrored by bFlip
    const Vec2 effectiveArcCen = p.bFlip ? Vec2{-arcCen.x, arcCen.y} : arcCen;

    // Returns true if pt lies on the arc (within tolerance)
    auto isOnArc = [&](Vec2 pt) -> bool {
        if (hA <= 0.0f || arcR < GEOMETRY_EPSILON) return false;
        return fabsf(glm::length(pt - effectiveArcCen) - arcR) < POSITION_EPSILON;
    };

    // Perimeter walls: flat edges use edge-perpendicular normal; arc edges use smooth radial normals.
    for (int i = 0; i < M; i++) {
        const Vec2 A = poly[i];
        const Vec2 B = poly[(i + 1) % M];
        const float edgeLen = glm::length(B - A);
        if (edgeLen < GEOMETRY_EPSILON) { continue; }

        Vec3 nA, nB;
        if (isOnArc(A) && isOnArc(B)) {
            nA = glm::normalize(Vec3{A.x - effectiveArcCen.x, A.y - effectiveArcCen.y, 0.0f});
            nB = glm::normalize(Vec3{B.x - effectiveArcCen.x, B.y - effectiveArcCen.y, 0.0f});
        }
        else {
            nA = nB = glm::normalize(Vec3{B.y - A.y, A.x - B.x, 0.0f});
        }

        auto base = static_cast<uint32_t>(vertices.Size());
        auto push = [&](Vec3 pos, Vec3 n, Vec2 uv) {
            Assets::FullVertex v{};
            v.position = pos;
            v.normal = n;
            v.uv = uv;
            v.tangent = {1, 0, 0, 1};
            v.color = {1, 1, 1, 1};
            vertices.PushBack(v);
        };
        push({A.x, A.y, 0.0f}, nA, {0.0f, 0.0f});
        push({B.x, B.y, 0.0f}, nB, {edgeLen, 0.0f});
        push({B.x, B.y, d}, nB, {edgeLen, d});
        push({A.x, A.y, d}, nA, {0.0f, d});
        const uint32_t quad[] = {base, base + 1, base + 2, base, base + 2, base + 3};
        indices.Append(quad, quad + 6);
    }

    return FinalizeGeometry(vertices, indices);
}

bool ProceduralModelLoadSlot::GeneratePlane(const Assets::PlaneParams& p)
{
    ZoneScopedN("GeneratePlane");

    const int tx = std::max(1, p.tilesX);
    const int tz = std::max(1, p.tilesZ);
    const float sx = p.sizeX;
    const float sz = p.sizeZ;

    // par_shapes plane: XY plane, (0,0)→(1,1), normal +Z.
    // Remap to engine XZ plane (Y=0, normal +Y): engine = ((par.x-0.5)*sx, 0, (par.y-0.5)*sz)
    par_shapes_mesh* m = par_shapes_create_plane(tx, tz);
    if (!m) return false;

    par_shapes_compute_normals(m);

    Core::HeapArray<Assets::FullVertex> vertices(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel, m->npoints);
    for (int i = 0; i < m->npoints; ++i) {
        const float px = m->points[i * 3 + 0], py = m->points[i * 3 + 1];
        vertices[i].position = {(px - 0.5f) * sx, 0.0f, (py - 0.5f) * sz};
        vertices[i].normal = {0.0f, 1.0f, 0.0f};
        vertices[i].uv = {m->tcoords ? m->tcoords[i * 2 + 0] * sx : px * sx, m->tcoords ? m->tcoords[i * 2 + 1] * sz : py * sz};
        vertices[i].tangent = {1, 0, 0, 1};
        vertices[i].color = {1, 1, 1, 1};
    }
    // Flip each triangle: XY→XZ remap flips handedness, reversing winding.
    Core::HeapArray<uint32_t> indices(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel, m->ntriangles * 3);
    for (int i = 0; i < m->ntriangles; ++i) {
        indices[i * 3 + 0] = static_cast<uint32_t>(m->triangles[i * 3 + 0]);
        indices[i * 3 + 1] = static_cast<uint32_t>(m->triangles[i * 3 + 2]);
        indices[i * 3 + 2] = static_cast<uint32_t>(m->triangles[i * 3 + 1]);
    }
    par_shapes_free_mesh(m);

    return FinalizeGeometry(vertices, indices);
}

bool ProceduralModelLoadSlot::GenerateSphere(const Assets::SphereParams& p)
{
    ZoneScopedN("GenerateSphere");

    const int slices = std::max(3, p.slices);
    const int stacks = std::max(3, p.stacks);
    const float r = p.radius;
    const auto pi = glm::pi<float>();

    // par_shapes sphere: Z-up. Remap to Y-up: engine = (par.x*r, par.z*r, -par.y*r)
    par_shapes_mesh* m = par_shapes_create_parametric_sphere(slices, stacks);
    if (!m) return false;

    Core::HeapArray<Assets::FullVertex> vertices(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel, m->npoints);
    for (int i = 0; i < m->npoints; ++i) {
        const float px = m->points[i * 3 + 0], py = m->points[i * 3 + 1], pz = m->points[i * 3 + 2];
        const Vec3 pos = {px * r, pz * r, -py * r};
        vertices[i].position = pos;
        const float nx = m->normals[i * 3 + 0], ny = m->normals[i * 3 + 1], nz = m->normals[i * 3 + 2];
        vertices[i].normal = glm::normalize(Vec3{nx, nz, -ny});
        // Spherical UV: u = longitude 0→1, v = latitude 0(south)→1(north)
        vertices[i].uv = {0.5f - atan2f(-pos.z, pos.x) / (2.0f * pi), pos.y / r * 0.5f + 0.5f};
        vertices[i].tangent = {1, 0, 0, 1};
        vertices[i].color = {1, 1, 1, 1};
    }
    Core::HeapArray<uint32_t> indices(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel, m->ntriangles * 3);
    for (int i = 0; i < m->ntriangles * 3; ++i) {
        indices[i] = static_cast<uint32_t>(m->triangles[i]);
    }
    par_shapes_free_mesh(m);

    return FinalizeGeometry(vertices, indices);
}

bool ProceduralModelLoadSlot::GenerateSubdividedSphere(const Assets::SubdividedSphereParams& p)
{
    ZoneScopedN("GenerateSubdividedSphere");

    const int subd = glm::clamp(p.subdivisions, 0, 4);
    const float r = p.radius;
    const auto pi = glm::pi<float>();

    par_shapes_mesh* m = par_shapes_create_subdivided_sphere(subd);
    if (!m) return false;

    Core::HeapArray<Assets::FullVertex> vertices(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel, m->npoints);
    for (int i = 0; i < m->npoints; ++i) {
        const Vec3 pos = glm::normalize(Vec3{
                                  m->points[i * 3 + 0], m->points[i * 3 + 1], m->points[i * 3 + 2]
                              }) * r;
        vertices[i].position = pos;
        vertices[i].normal = glm::normalize(pos);
        vertices[i].uv = {0.5f - atan2f(pos.z, pos.x) / (2.0f * pi), asinf(glm::clamp(pos.y / r, -1.0f, 1.0f)) / pi + 0.5f};
        vertices[i].tangent = {1, 0, 0, 1};
        vertices[i].color = {1, 1, 1, 1};
    }
    Core::HeapArray<uint32_t> indices(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel, m->ntriangles * 3);
    for (int i = 0; i < m->ntriangles * 3; ++i) {
        indices[i] = static_cast<uint32_t>(m->triangles[i]);
    }
    par_shapes_free_mesh(m);

    return FinalizeGeometry(vertices, indices);
}

bool ProceduralModelLoadSlot::GenerateHemisphere(const Assets::HemisphereParams& p)
{
    ZoneScopedN("GenerateHemisphere");

    Core::Vector<Assets::FullVertex> vertices(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel);
    Core::Vector<uint32_t> indices(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel);
    if (!GenerateHemisphereGeometry(p, vertices, indices)) { return false; }
    return FinalizeGeometry(vertices, indices);
}

bool ProceduralModelLoadSlot::GeneratePipe(const Assets::PipeParams& p)
{
    ZoneScopedN("GeneratePipe");

    Core::Vector<Assets::FullVertex> vertices(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel);
    Core::Vector<uint32_t> indices(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel);
    if (!GeneratePipeGeometry(p, vertices, indices)) { return false; }
    return FinalizeGeometry(vertices, indices);
}

bool ProceduralModelLoadSlot::GenerateTetrahedron(const Assets::TetrahedronParams& p)
{
    ZoneScopedN("GenerateTetrahedron");

    par_shapes_mesh* m = par_shapes_create_tetrahedron();
    if (!m) return false;

    par_shapes_unweld(m, true);
    par_shapes_compute_normals(m);

    const float r = p.radius;
    Core::HeapArray<Assets::FullVertex> vertices(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel, static_cast<size_t>(m->npoints));
    for (int i = 0; i < m->npoints; ++i) {
        // Tetrahedron is already Y-up
        const Vec3 pos = Vec3{m->points[i * 3], m->points[i * 3 + 1], m->points[i * 3 + 2]} * r;
        const Vec3 n = glm::normalize(Vec3{m->normals[i * 3], m->normals[i * 3 + 1], m->normals[i * 3 + 2]});
        const Vec3 absN = glm::abs(n);
        float u, v;
        if (absN.y >= absN.x && absN.y >= absN.z) {
            u = (n.y > 0.0f) ? -pos.x : pos.x;
            v = pos.z;
        }
        else if (absN.x >= absN.z) {
            u = (n.x > 0.0f) ? -pos.z : pos.z;
            v = pos.y;
        }
        else {
            u = (n.z < 0.0f) ? -pos.x : pos.x;
            v = pos.y;
        }
        vertices[i].position = pos;
        vertices[i].normal = n;
        vertices[i].uv = {u, v};
        vertices[i].tangent = {1, 0, 0, 1};
        vertices[i].color = {1, 1, 1, 1};
    }
    Core::HeapArray<uint32_t> indices(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel, static_cast<size_t>(m->ntriangles) * 3);
    for (int i = 0; i < m->ntriangles * 3; ++i) { indices[i] = static_cast<uint32_t>(m->triangles[i]); }
    par_shapes_free_mesh(m);
    return FinalizeGeometry(vertices, indices);
}

bool ProceduralModelLoadSlot::GenerateOctahedron(const Assets::OctahedronParams& p)
{
    ZoneScopedN("GenerateOctahedron");

    par_shapes_mesh* m = par_shapes_create_octahedron();
    if (!m) return false;

    par_shapes_unweld(m, true);
    par_shapes_compute_normals(m);

    const float r = p.radius;
    Core::HeapArray<Assets::FullVertex> vertices(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel, static_cast<size_t>(m->npoints));
    for (int i = 0; i < m->npoints; ++i) {
        const float px = m->points[i * 3], py = m->points[i * 3 + 1], pz = m->points[i * 3 + 2];
        const Vec3 pos = Vec3{px, pz, -py} * r; // Z-up to Y-up
        const float nx = m->normals[i * 3], ny = m->normals[i * 3 + 1], nz = m->normals[i * 3 + 2];
        const Vec3 n = glm::normalize(Vec3{nx, nz, -ny});
        const Vec3 absN = glm::abs(n);
        float u, v;
        if (absN.y >= absN.x && absN.y >= absN.z) {
            u = (n.y > 0.0f) ? -pos.x : pos.x;
            v = pos.z;
        }
        else if (absN.x >= absN.z) {
            u = (n.x > 0.0f) ? -pos.z : pos.z;
            v = pos.y;
        }
        else {
            u = (n.z < 0.0f) ? -pos.x : pos.x;
            v = pos.y;
        }
        vertices[i].position = pos;
        vertices[i].normal = n;
        vertices[i].uv = {u, v};
        vertices[i].tangent = {1, 0, 0, 1};
        vertices[i].color = {1, 1, 1, 1};
    }
    Core::HeapArray<uint32_t> indices(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel, static_cast<size_t>(m->ntriangles) * 3);
    for (int i = 0; i < m->ntriangles * 3; ++i) { indices[i] = static_cast<uint32_t>(m->triangles[i]); }
    par_shapes_free_mesh(m);
    return FinalizeGeometry(vertices, indices);
}

bool ProceduralModelLoadSlot::GenerateIcosahedron(const Assets::IcosahedronParams& p)
{
    ZoneScopedN("GenerateIcosahedron");

    par_shapes_mesh* m = par_shapes_create_icosahedron();
    if (!m) return false;

    par_shapes_unweld(m, true);
    par_shapes_compute_normals(m);

    const float r = p.radius;
    Core::HeapArray<Assets::FullVertex> vertices(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel, static_cast<size_t>(m->npoints));
    for (int i = 0; i < m->npoints; ++i) {
        const float px = m->points[i * 3], py = m->points[i * 3 + 1], pz = m->points[i * 3 + 2];
        const Vec3 pos = Vec3{px, pz, -py} * r; // Z-up to Y-up
        const float nx = m->normals[i * 3], ny = m->normals[i * 3 + 1], nz = m->normals[i * 3 + 2];
        const Vec3 n = glm::normalize(Vec3{nx, nz, -ny});
        const Vec3 absN = glm::abs(n);
        float u, v;
        if (absN.y >= absN.x && absN.y >= absN.z) {
            u = (n.y > 0.0f) ? -pos.x : pos.x;
            v = pos.z;
        }
        else if (absN.x >= absN.z) {
            u = (n.x > 0.0f) ? -pos.z : pos.z;
            v = pos.y;
        }
        else {
            u = (n.z < 0.0f) ? -pos.x : pos.x;
            v = pos.y;
        }
        vertices[i].position = pos;
        vertices[i].normal = n;
        vertices[i].uv = {u, v};
        vertices[i].tangent = {1, 0, 0, 1};
        vertices[i].color = {1, 1, 1, 1};
    }
    Core::HeapArray<uint32_t> indices(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel, static_cast<size_t>(m->ntriangles) * 3);
    for (int i = 0; i < m->ntriangles * 3; ++i) { indices[i] = static_cast<uint32_t>(m->triangles[i]); }
    par_shapes_free_mesh(m);
    return FinalizeGeometry(vertices, indices);
}

bool ProceduralModelLoadSlot::GenerateDodecahedron(const Assets::DodecahedronParams& p)
{
    ZoneScopedN("GenerateDodecahedron");

    par_shapes_mesh* m = par_shapes_create_dodecahedron();
    if (!m) return false;

    par_shapes_unweld(m, true);
    par_shapes_compute_normals(m);

    const float r = p.radius;
    Core::HeapArray<Assets::FullVertex> vertices(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel, static_cast<size_t>(m->npoints));
    for (int i = 0; i < m->npoints; ++i) {
        const float px = m->points[i * 3], py = m->points[i * 3 + 1], pz = m->points[i * 3 + 2];
        const Vec3 pos = Vec3{px, pz, -py} * r; // Z-up to Y-up
        const float nx = m->normals[i * 3], ny = m->normals[i * 3 + 1], nz = m->normals[i * 3 + 2];
        const Vec3 n = glm::normalize(Vec3{nx, nz, -ny});
        const Vec3 absN = glm::abs(n);
        float u, v;
        if (absN.y >= absN.x && absN.y >= absN.z) {
            u = (n.y > 0.0f) ? -pos.x : pos.x;
            v = pos.z;
        }
        else if (absN.x >= absN.z) {
            u = (n.x > 0.0f) ? -pos.z : pos.z;
            v = pos.y;
        }
        else {
            u = (n.z < 0.0f) ? -pos.x : pos.x;
            v = pos.y;
        }
        vertices[i].position = pos;
        vertices[i].normal = n;
        vertices[i].uv = {u, v};
        vertices[i].tangent = {1, 0, 0, 1};
        vertices[i].color = {1, 1, 1, 1};
    }
    Core::HeapArray<uint32_t> indices(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel, static_cast<size_t>(m->ntriangles) * 3);
    for (int i = 0; i < m->ntriangles * 3; ++i) { indices[i] = static_cast<uint32_t>(m->triangles[i]); }
    par_shapes_free_mesh(m);
    return FinalizeGeometry(vertices, indices);
}

bool ProceduralModelLoadSlot::GenerateKleinBottle(const Assets::KleinBottleParams& p)
{
    ZoneScopedN("GenerateKleinBottle");

    Core::Vector<Assets::FullVertex> vertices(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel);
    Core::Vector<uint32_t> indices(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel);
    if (!GenerateKleinBottleGeometry(p, memoryManager->AssetsScratch(), vertices, indices)) { return false; }
    return FinalizeGeometry(Core::Span<const Assets::FullVertex>(vertices.Data(), vertices.Size()), Core::Span<const uint32_t>(indices.Data(), indices.Size()));
}

bool ProceduralModelLoadSlot::GenerateTrefoilKnot(const Assets::TrefoilKnotParams& p)
{
    ZoneScopedN("GenerateTrefoilKnot");

    Core::Vector<Assets::FullVertex> vertices(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel);
    Core::Vector<uint32_t> indices(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel);
    if (!GenerateTrefoilKnotGeometry(p, memoryManager->AssetsScratch(), vertices, indices)) { return false; }
    return FinalizeGeometry(Core::Span<const Assets::FullVertex>(vertices.Data(), vertices.Size()), Core::Span<const uint32_t>(indices.Data(), indices.Size()));
}

bool ProceduralModelLoadSlot::GenerateCurvedRamp(const Assets::CurvedRampParams& p)
{
    ZoneScopedN("GenerateCurvedRamp");

    Core::Vector<Assets::FullVertex> vertices(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel);
    Core::Vector<uint32_t> indices(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel);
    if (!GenerateCurvedRampGeometry(p, memoryManager->AssetsScratch(), vertices, indices)) { return false; }
    return FinalizeGeometry(Core::Span<const Assets::FullVertex>(vertices.Data(), vertices.Size()), Core::Span<const uint32_t>(indices.Data(), indices.Size()));
}

bool ProceduralModelLoadSlot::GenerateBowl(const Assets::BowlParams& p)
{
    ZoneScopedN("GenerateBowl");

    Core::Vector<Assets::FullVertex> vertices(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel);
    Core::Vector<uint32_t> indices(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel);
    if (!GenerateBowlGeometry(p, memoryManager->AssetsScratch(), vertices, indices)) { return false; }
    return FinalizeGeometry(Core::Span<const Assets::FullVertex>(vertices.Data(), vertices.Size()), Core::Span<const uint32_t>(indices.Data(), indices.Size()));
}

bool ProceduralModelLoadSlot::GenerateSpiralStaircase(const Assets::SpiralStaircaseParams& p)
{
    ZoneScopedN("GenerateSpiralStaircase");

    if (p.stepCount <= 0) { return false; }

    const int32_t steps = p.stepCount;
    const int32_t seg = std::max(1, p.arcSegments);
    const float ro = std::max(0.05f, p.outerRadius);
    const float ri = glm::clamp(p.centerColumnRadius, 0.001f, ro - 0.01f);
    const float stepH = std::max(0.001f, p.bSpecifyStepHeight ? p.stepHeight : p.totalHeight / static_cast<float>(steps));
    const float thick = glm::clamp(p.treadThickness, 0.001f, stepH);
    const float dStep = glm::radians(p.bSpecifyDegreesPerStep ? p.degreesPerStep : p.totalSweep / static_cast<float>(steps));

    Core::Vector<Assets::FullVertex> vertices(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel);
    Core::Vector<uint32_t> indices(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel);
    vertices.Reserve(static_cast<size_t>(steps) * (seg + 1) * 24 + 256);
    indices.Reserve(static_cast<size_t>(steps) * seg * 36 + 512);

    auto pushV = [&](Vec3 pos, Vec3 n, Vec2 uv, Vec4 t) -> uint32_t {
        Assets::FullVertex v{};
        v.position = pos;
        v.normal = n;
        v.uv = uv;
        v.tangent = t;
        v.color = {1.0f, 1.0f, 1.0f, 1.0f};
        const auto idx = static_cast<uint32_t>(vertices.Size());
        vertices.PushBack(v);
        return idx;
    };

    // Winding is chosen so the emitted triangle's geometric normal aligns with the supplied normal.
    auto addTri = [&](Vec3 p0, Vec3 p1, Vec3 p2, Vec3 n, Vec4 t, Vec2 u0, Vec2 u1, Vec2 u2) {
        const bool flip = glm::dot(glm::cross(p1 - p0, p2 - p0), n) < 0.0f;
        const uint32_t i0 = pushV(p0, n, u0, t);
        const uint32_t i1 = pushV(p1, n, u1, t);
        const uint32_t i2 = pushV(p2, n, u2, t);
        if (!flip) {
            indices.PushBack(i0); indices.PushBack(i1); indices.PushBack(i2);
        }
        else {
            indices.PushBack(i0); indices.PushBack(i2); indices.PushBack(i1);
        }
    };
    auto addQuad = [&](Vec3 p0, Vec3 p1, Vec3 p2, Vec3 p3, Vec3 n, Vec4 t, Vec2 u0, Vec2 u1, Vec2 u2, Vec2 u3) {
        addTri(p0, p1, p2, n, t, u0, u1, u2);
        addTri(p0, p2, p3, n, t, u0, u2, u3);
    };

    auto addQuadN = [&](Vec3 p0, Vec3 p1, Vec3 p2, Vec3 p3, Vec3 n0, Vec3 n1, Vec3 n2, Vec3 n3, Vec4 t, Vec2 u0, Vec2 u1, Vec2 u2, Vec2 u3) {
        const bool flip = glm::dot(glm::cross(p1 - p0, p2 - p0), n0 + n1 + n2 + n3) < 0.0f;
        const uint32_t i0 = pushV(p0, n0, u0, t);
        const uint32_t i1 = pushV(p1, n1, u1, t);
        const uint32_t i2 = pushV(p2, n2, u2, t);
        const uint32_t i3 = pushV(p3, n3, u3, t);
        if (!flip) {
            indices.PushBack(i0); indices.PushBack(i1); indices.PushBack(i2);
            indices.PushBack(i0); indices.PushBack(i2); indices.PushBack(i3);
        }
        else {
            indices.PushBack(i0); indices.PushBack(i2); indices.PushBack(i1);
            indices.PushBack(i0); indices.PushBack(i3); indices.PushBack(i2);
        }
    };

    auto ringDir = [](float a) { return Vec3{cosf(a), 0.0f, sinf(a)}; };

    // Stair mode emits flat treads (constant height per step); ramp mode replaces them with a continuous helicoid slab whose top tracks angle.
    const bool bRamp = p.bRamp;
    const float heightPerRad = stepH / std::max(dStep, DIVISION_EPSILON);
    auto topAtAngle = [&](float a) { return a * heightPerRad; };

    auto topNrm = [&](float a, float r) -> Vec3 {
        return bRamp ? glm::normalize(Vec3{heightPerRad * sinf(a), r, -heightPerRad * cosf(a)}) : Vec3{0, 1, 0};
    };

    for (int32_t i = 0; i < steps; ++i) {
        const float a0 = static_cast<float>(i) * dStep;
        const float a1 = a0 + dStep;
        const float ytStep = static_cast<float>(i + 1) * stepH;

        for (int32_t s = 0; s < seg; ++s) {
            const float as = a0 + (a1 - a0) * (static_cast<float>(s) / static_cast<float>(seg));
            const float an = a0 + (a1 - a0) * (static_cast<float>(s + 1) / static_cast<float>(seg));
            const Vec3 ds = ringDir(as), dn = ringDir(an);

            const float yts = bRamp ? topAtAngle(as) : ytStep;
            const float ytn = bRamp ? topAtAngle(an) : ytStep;
            const Vec3 topS{0.0f, yts, 0.0f}, topN{0.0f, ytn, 0.0f};
            const Vec3 botS{0.0f, yts - thick, 0.0f}, botN{0.0f, ytn - thick, 0.0f};

            const Vec3 nSi = topNrm(as, ri), nSo = topNrm(as, ro), nNo = topNrm(an, ro), nNi = topNrm(an, ri);

            addQuadN(ds * ri + topS, ds * ro + topS, dn * ro + topN, dn * ri + topN,
                     nSi, nSo, nNo, nNi, Vec4{ds.z, 0, -ds.x, 1},
                     Vec2{ri, as}, Vec2{ro, as}, Vec2{ro, an}, Vec2{ri, an});
            addQuadN(ds * ri + botS, ds * ro + botS, dn * ro + botN, dn * ri + botN,
                     -nSi, -nSo, -nNo, -nNi, Vec4{ds.z, 0, -ds.x, 1},
                     Vec2{ri, as}, Vec2{ro, as}, Vec2{ro, an}, Vec2{ri, an});
            // Walls: per-vertex radial normals in ramp mode so the helical band shades smoothly; stair mode keeps the original per-face normal.
            const Vec3 woS = bRamp ? ds : glm::normalize(ds + dn);
            const Vec3 woN = bRamp ? dn : glm::normalize(ds + dn);
            addQuadN(ds * ro + botS, dn * ro + botN, dn * ro + topN, ds * ro + topS,
                     woS, woN, woN, woS, Vec4{-ds.z, 0, ds.x, 1},
                     Vec2{as, yts - thick}, Vec2{an, ytn - thick}, Vec2{an, ytn}, Vec2{as, yts});
            addQuadN(ds * ri + botS, dn * ri + botN, dn * ri + topN, ds * ri + topS,
                     -woS, -woN, -woN, -woS, Vec4{-ds.z, 0, ds.x, 1},
                     Vec2{as, yts - thick}, Vec2{an, ytn - thick}, Vec2{an, ytn}, Vec2{as, yts});
        }

        // Radial faces are the per-step risers in stair mode; in ramp mode only the bottom lip (first step) and top lip (last step) remain.
        const Vec3 d0 = ringDir(a0), d1 = ringDir(a1);
        const float yt0 = bRamp ? topAtAngle(a0) : ytStep;
        const float yt1 = bRamp ? topAtAngle(a1) : ytStep;
        if (!bRamp || i == 0) {
            addQuad(d0 * ri + Vec3{0, yt0 - thick, 0}, d0 * ro + Vec3{0, yt0 - thick, 0}, d0 * ro + Vec3{0, yt0, 0}, d0 * ri + Vec3{0, yt0, 0},
                    Vec3{sinf(a0), 0, -cosf(a0)}, Vec4{d0.x, 0, d0.z, 1},
                    Vec2{ri, yt0 - thick}, Vec2{ro, yt0 - thick}, Vec2{ro, yt0}, Vec2{ri, yt0});
        }
        if (!bRamp || i == steps - 1) {
            addQuad(d1 * ri + Vec3{0, yt1 - thick, 0}, d1 * ro + Vec3{0, yt1 - thick, 0}, d1 * ro + Vec3{0, yt1, 0}, d1 * ri + Vec3{0, yt1, 0},
                    Vec3{-sinf(a1), 0, cosf(a1)}, Vec4{d1.x, 0, d1.z, 1},
                    Vec2{ri, yt1 - thick}, Vec2{ro, yt1 - thick}, Vec2{ro, yt1}, Vec2{ri, yt1});
        }
    }

    if (p.bShowCenterColumn) {
        const float pi = glm::pi<float>();
        const int32_t colSlices = std::max(16, seg * 4);
        const float colTop = static_cast<float>(steps) * stepH;
        const Vec3 capTop{0.0f, colTop, 0.0f}, capBot{0.0f, 0.0f, 0.0f};

        for (int32_t s = 0; s < colSlices; ++s) {
            const float as = static_cast<float>(s) / static_cast<float>(colSlices) * 2.0f * pi;
            const float an = static_cast<float>(s + 1) / static_cast<float>(colSlices) * 2.0f * pi;
            const Vec3 ds = ringDir(as), dn = ringDir(an);

            addQuadN(ds * ri + capBot, dn * ri + capBot, dn * ri + capTop, ds * ri + capTop,
                     ds, dn, dn, ds, Vec4{-ds.z, 0, ds.x, 1},
                     Vec2{as, 0}, Vec2{an, 0}, Vec2{an, colTop}, Vec2{as, colTop});
            addTri(capTop, ds * ri + capTop, dn * ri + capTop, Vec3{0, 1, 0}, Vec4{1, 0, 0, 1},
                   Vec2{0, 0}, Vec2{ds.x * ri, ds.z * ri}, Vec2{dn.x * ri, dn.z * ri});
            addTri(capBot, ds * ri + capBot, dn * ri + capBot, Vec3{0, -1, 0}, Vec4{1, 0, 0, 1},
                   Vec2{0, 0}, Vec2{ds.x * ri, ds.z * ri}, Vec2{dn.x * ri, dn.z * ri});
        }
    }

    return FinalizeGeometry(Core::Span<const Assets::FullVertex>(vertices.Data(), vertices.Size()), Core::Span<const uint32_t>(indices.Data(), indices.Size()));
}

struct SplineProfilePoint
{
    Vec2 pos;
    Vec2 normal;
};

static float ProfileCross2(Vec2 a, Vec2 b, Vec2 c)
{
    return (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
}

static bool ProfilePointInTri(Vec2 p, Vec2 a, Vec2 b, Vec2 c)
{
    const float d1 = ProfileCross2(p, a, b);
    const float d2 = ProfileCross2(p, b, c);
    const float d3 = ProfileCross2(p, c, a);
    const bool hasNeg = (d1 < 0.0f) || (d2 < 0.0f) || (d3 < 0.0f);
    const bool hasPos = (d1 > 0.0f) || (d2 > 0.0f) || (d3 > 0.0f);
    return !(hasNeg && hasPos);
}

// Consecutive (and wrap) duplicate-free CCW outline of the swept ring, used for cap triangulation.
static void ProfileOutline(const Core::Vector<SplineProfilePoint>& ring, Core::Vector<Vec2>& outline)
{
    const int n = static_cast<int>(ring.Size());
    for (int i = 0; i < n; i++) {
        const Vec2 cur = ring[i].pos;
        if (!outline.IsEmpty() && glm::distance(cur, outline.Back()) < GEOMETRY_EPSILON) { continue; }
        outline.PushBack(cur);
    }
    while (outline.Size() >= 2 && glm::distance(outline.Back(), outline[0]) < GEOMETRY_EPSILON) {
        outline.RemoveAt(outline.Size() - 1);
    }
}

// Ear-clip a simple CCW polygon into triangle indices (handles concave profiles like I-beam/U-channel).
static void TriangulateProfileCap(const Core::Vector<Vec2>& poly, Core::Vector<uint32_t>& outTris)
{
    const int n = static_cast<int>(poly.Size());
    if (n < 3 || n > 256) { return; }
    int remaining[256];
    int m = n;
    for (int i = 0; i < n; i++) { remaining[i] = i; }

    int guard = n * n + 1;
    while (m > 3 && guard-- > 0) {
        bool clipped = false;
        for (int i = 0; i < m; i++) {
            const int i0 = remaining[(i + m - 1) % m];
            const int i1 = remaining[i];
            const int i2 = remaining[(i + 1) % m];
            const Vec2 a = poly[i0], b = poly[i1], c = poly[i2];
            if (ProfileCross2(a, b, c) <= 0.0f) { continue; }
            bool ear = true;
            for (int k = 0; k < m; k++) {
                const int ik = remaining[k];
                if (ik == i0 || ik == i1 || ik == i2) { continue; }
                if (ProfilePointInTri(poly[ik], a, b, c)) { ear = false; break; }
            }
            if (!ear) { continue; }
            outTris.PushBack(static_cast<uint32_t>(i0));
            outTris.PushBack(static_cast<uint32_t>(i1));
            outTris.PushBack(static_cast<uint32_t>(i2));
            for (int k = i; k < m - 1; k++) { remaining[k] = remaining[k + 1]; }
            m--;
            clipped = true;
            break;
        }
        if (!clipped) { break; }
    }
    if (m == 3) {
        outTris.PushBack(static_cast<uint32_t>(remaining[0]));
        outTris.PushBack(static_cast<uint32_t>(remaining[1]));
        outTris.PushBack(static_cast<uint32_t>(remaining[2]));
    }
}

static void BuildSplineProfile(const Assets::SplineParams& p, Core::Vector<SplineProfilePoint>& ring)
{
    auto push = [&](Vec2 pos, Vec2 n) { ring.PushBack({pos, glm::normalize(n)}); };
    // Expand a CCW corner list into hard-edged ring points (one outward normal per edge).
    auto hardEdges = [&](const Vec2* corners, int n) {
        for (int i = 0; i < n; i++) {
            const Vec2 a = corners[i];
            const Vec2 b = corners[(i + 1) % n];
            Vec2 dir = b - a;
            const float len = glm::length(dir);
            if (len < DIVISION_EPSILON) { continue; }
            dir /= len;
            push(a, {dir.y, -dir.x});
            push(b, {dir.y, -dir.x});
        }
    };

    const float hw = p.profile.width * 0.5f;
    const float hh = p.profile.height * 0.5f;
    const float t = glm::clamp(p.profile.thickness, 0.001f, glm::min(hw, hh));

    switch (p.profile.type) {
        case Assets::SplineProfileType::Rectangle:
        {
            const Vec2 c[4] = {{-hw, -hh}, {hw, -hh}, {hw, hh}, {-hw, hh}};
            hardEdges(c, 4);
            break;
        }
        case Assets::SplineProfileType::RoundedRect:
        {
            const float cr = glm::clamp(p.profile.cornerRadius, 0.0f, std::min(hw, hh));
            const int cs = std::max(1, p.profile.cornerSegments);
            const float halfPi = glm::half_pi<float>();
            const float pi = glm::pi<float>();
            auto arc = [&](Vec2 ctr, float a0, float a1) {
                for (int k = 0; k <= cs; k++) {
                    const float a = glm::mix(a0, a1, static_cast<float>(k) / static_cast<float>(cs));
                    const Vec2 dir{cosf(a), sinf(a)};
                    push(ctr + cr * dir, dir);
                }
            };
            push({-hw + cr, -hh}, {0, -1}); push({hw - cr, -hh}, {0, -1});
            arc({hw - cr, -hh + cr}, -halfPi, 0.0f);
            push({hw, -hh + cr}, {1, 0}); push({hw, hh - cr}, {1, 0});
            arc({hw - cr, hh - cr}, 0.0f, halfPi);
            push({hw - cr, hh}, {0, 1}); push({-hw + cr, hh}, {0, 1});
            arc({-hw + cr, hh - cr}, halfPi, pi);
            push({-hw, hh - cr}, {-1, 0}); push({-hw, -hh + cr}, {-1, 0});
            arc({-hw + cr, -hh + cr}, pi, 1.5f * pi);
            break;
        }
        case Assets::SplineProfileType::IBeam:
        {
            const float web = t * 0.5f;
            const Vec2 c[12] = {
                {-hw, -hh}, {hw, -hh}, {hw, -hh + t}, {web, -hh + t},
                {web, hh - t}, {hw, hh - t}, {hw, hh}, {-hw, hh},
                {-hw, hh - t}, {-web, hh - t}, {-web, -hh + t}, {-hw, -hh + t}
            };
            hardEdges(c, 12);
            break;
        }
        case Assets::SplineProfileType::UChannel:
        {
            const Vec2 c[8] = {
                {-hw, -hh}, {hw, -hh}, {hw, hh}, {hw - t, hh},
                {hw - t, -hh + t}, {-hw + t, -hh + t}, {-hw + t, hh}, {-hw, hh}
            };
            hardEdges(c, 8);
            break;
        }
        case Assets::SplineProfileType::LAngle:
        {
            const Vec2 c[6] = {
                {-hw, -hh}, {hw, -hh}, {hw, -hh + t}, {-hw + t, -hh + t}, {-hw + t, hh}, {-hw, hh}
            };
            hardEdges(c, 6);
            break;
        }
        case Assets::SplineProfileType::RailHead:
        {
            const float web = t * 0.5f;
            const float headHW = hw * 0.5f;
            const float headT = glm::min(hh * 0.5f, t * 1.5f);
            const Vec2 c[12] = {
                {-hw, -hh}, {hw, -hh}, {hw, -hh + t}, {web, -hh + t},
                {web, hh - headT}, {headHW, hh - headT}, {headHW, hh}, {-headHW, hh},
                {-headHW, hh - headT}, {-web, hh - headT}, {-web, -hh + t}, {-hw, -hh + t}
            };
            hardEdges(c, 12);
            break;
        }
        case Assets::SplineProfileType::Handrail:
        {
            // Vertical stadium / rounded grip: straight sides + semicircular top and bottom.
            const int cs = std::max(2, p.profile.cornerSegments);
            const float r = glm::min(hw, hh);
            const float pi = glm::pi<float>();
            const float straight = glm::max(0.0f, hh - r);
            auto arc = [&](Vec2 ctr, float a0, float a1) {
                for (int k = 0; k <= cs; k++) {
                    const float a = glm::mix(a0, a1, static_cast<float>(k) / static_cast<float>(cs));
                    const Vec2 dir{cosf(a), sinf(a)};
                    push(ctr + r * dir, dir);
                }
            };
            push({r, -straight}, {1, 0}); push({r, straight}, {1, 0});
            arc({0, straight}, 0.0f, pi);
            push({-r, straight}, {-1, 0}); push({-r, -straight}, {-1, 0});
            arc({0, -straight}, pi, 2.0f * pi);
            break;
        }
        case Assets::SplineProfileType::Wall:
        {
            const float wallH = p.profile.height;
            const Assets::SplineWallChamferEdge edge = p.profile.wallChamferEdge;
            const float cr = glm::clamp(p.profile.cornerRadius, 0.0f, std::min(hw, edge == Assets::SplineWallChamferEdge::Both ? 0.5f * wallH : wallH));
            const float crL = p.profile.wallChamfer == Assets::SplineWallChamfer::Right ? 0.0f : cr;
            const float crR = p.profile.wallChamfer == Assets::SplineWallChamfer::Left ? 0.0f : cr;
            const bool bTop = edge != Assets::SplineWallChamferEdge::Bottom;
            const bool bBottom = edge != Assets::SplineWallChamferEdge::Top;
            const float tL = bTop ? crL : 0.0f;
            const float tR = bTop ? crR : 0.0f;
            const float bL = bBottom ? crL : 0.0f;
            const float bR = bBottom ? crR : 0.0f;
            const int cs = std::max(1, p.profile.cornerSegments);
            auto corner = [&](Vec2 ctr, float r, float a0, float a1) {
                if (r <= 0.0f) { return; }
                if (cs == 1) {
                    const Vec2 a = ctr + r * Vec2{cosf(a0), sinf(a0)};
                    const Vec2 b = ctr + r * Vec2{cosf(a1), sinf(a1)};
                    const Vec2 n{b.y - a.y, a.x - b.x};
                    push(a, n);
                    push(b, n);
                    return;
                }
                for (int k = 0; k <= cs; k++) {
                    const float a = glm::mix(a0, a1, static_cast<float>(k) / static_cast<float>(cs));
                    const Vec2 dir{cosf(a), sinf(a)};
                    push(ctr + r * dir, dir);
                }
            };
            const float halfPi = glm::half_pi<float>();
            push({-hw + bL, 0.0f}, {0, -1}); push({hw - bR, 0.0f}, {0, -1});
            corner({hw - bR, bR}, bR, -halfPi, 0.0f);
            push({hw, bR}, {1, 0}); push({hw, wallH - tR}, {1, 0});
            corner({hw - tR, wallH - tR}, tR, 0.0f, halfPi);
            push({hw - tR, wallH}, {0, 1}); push({-hw + tL, wallH}, {0, 1});
            corner({-hw + tL, wallH - tL}, tL, halfPi, glm::pi<float>());
            push({-hw, wallH - tL}, {-1, 0}); push({-hw, bL}, {-1, 0});
            corner({-hw + bL, bL}, bL, glm::pi<float>(), 1.5f * glm::pi<float>());
            break;
        }
        case Assets::SplineProfileType::Tube:
        default:
        {
            const int n = std::clamp(p.sides, 3, 64);
            const float r = p.radius;
            Vec2 corners[64];
            for (int j = 0; j < n; j++) {
                const float a = glm::two_pi<float>() * static_cast<float>(j) / static_cast<float>(n);
                corners[j] = r * Vec2{cosf(a), sinf(a)};
            }
            if (p.bFacetNormals) {
                hardEdges(corners, n);
            }
            else {
                for (int j = 0; j < n; j++) { push(corners[j], corners[j]); }
            }
            break;
        }
    }
}

static void BuildSplineShard(const Assets::SplineParams& p, Core::Span<const Core::SplineFrame> frames, Core::Span<const float> along, Core::Vector<Assets::FullVertex>& vertices,
                             Core::Vector<uint32_t>& indices)
{
    Assets::SplineShardStrip strips[Assets::MAX_SPLINE_SHARD_STRIPS];
    const float pathLength = along[along.Size() - 1];
    const int32_t stripCount = Assets::BuildSplineShardStrips(p, pathLength, strips);
    const int32_t n = p.sides;
    const float bore = p.radius;
    const float outer = p.radius + p.TubeWall();
    const float step = pathLength / static_cast<float>(glm::max<size_t>(frames.Size() - 1, 1));
    auto frameAt = [&](float v) { return Assets::SplineFrameAtDistance(frames, along, v); };
    auto point = [&](float u, float v, float radius) { return Assets::SplineShardPoint(frameAt(v), u, radius, n); };

    auto quad = [&](Vec3 q[4], Vec2 uv[4], Vec3 facing) {
        Vec3 normal = glm::cross(q[2] - q[0], q[3] - q[1]);
        if (glm::dot(normal, normal) < 1e-14f) { return; }
        if (glm::dot(normal, facing) < 0.0f) {
            std::swap(q[1], q[3]);
            std::swap(uv[1], uv[3]);
            normal = -normal;
        }
        normal = glm::normalize(normal);
        Vec3 t = q[1] - q[0];
        t = glm::dot(t, t) > 1e-12f ? glm::normalize(t) : glm::normalize(q[2] - q[1]);
        const auto base = static_cast<uint32_t>(vertices.Size());
        for (int k = 0; k < 4; k++) {
            Assets::FullVertex v{};
            v.position = q[k];
            v.normal = normal;
            v.uv = uv[k];
            v.tangent = {t.x, t.y, t.z, 1.0f};
            v.color = {1, 1, 1, 1};
            vertices.PushBack(v);
        }
        for (const uint32_t k : {0u, 1u, 2u, 0u, 2u, 3u}) { indices.PushBack(base + k); }
    };
    auto planar = [](const Vec3 q[4], Vec3 facing, Vec2 uv[4]) {
        const Vec3 n = glm::normalize(facing);
        const Vec3 t = glm::normalize(glm::abs(n.y) < 0.9f ? glm::cross(Vec3{0.0f, 1.0f, 0.0f}, n) : glm::cross(Vec3{1.0f, 0.0f, 0.0f}, n));
        for (int k = 0; k < 4; k++) { uv[k] = {glm::dot(q[k], t), glm::dot(q[k], glm::cross(n, t))}; }
    };

    for (int32_t i = 0; i < stripCount; i++) {
        const Assets::SplineShardStrip& strip = strips[i];
        if ((p.shardMask >> strip.shard & 1u) == 0u) { continue; }
        const float j = static_cast<float>(strip.column);
        const float u[3] = {j, j + 0.5f, j + 1.0f};
        auto surfaceUv = [&](float uu, float v) { return Vec2{(j + (uu - j) * 0.5f) / static_cast<float>(n), v / pathLength}; };

        for (int h = 0; h < 2; h++) {
            const float ua = u[h], ub = u[h + 1];
            const float s0 = strip.start[h], s1 = strip.start[h + 1], e0 = strip.end[h], e1 = strip.end[h + 1];
            const int steps = glm::max(1, static_cast<int>(glm::ceil(glm::max(e0 - s0, e1 - s1) / glm::max(step, 1e-3f))));
            for (int t = 0; t < steps; t++) {
                const float f0 = static_cast<float>(t) / static_cast<float>(steps), f1 = static_cast<float>(t + 1) / static_cast<float>(steps);
                const float va0 = glm::mix(s0, e0, f0), va1 = glm::mix(s0, e0, f1), vb0 = glm::mix(s1, e1, f0), vb1 = glm::mix(s1, e1, f1);
                const Vec3 axis = frameAt((va0 + va1 + vb0 + vb1) * 0.25f).pos;
                for (const float radius : {outer, bore}) {
                    Vec3 q[4] = {point(ua, va0, radius), point(ub, vb0, radius), point(ub, vb1, radius), point(ua, va1, radius)};
                    Vec2 uv[4] = {surfaceUv(ua, va0), surfaceUv(ub, vb0), surfaceUv(ub, vb1), surfaceUv(ua, va1)};
                    const Vec3 radial = (q[0] + q[1] + q[2] + q[3]) * 0.25f - axis;
                    quad(q, uv, radius == outer ? radial : -radial);
                }
                const float ue = h == 0 ? ua : ub;
                const float v0 = h == 0 ? va0 : vb0, v1 = h == 0 ? va1 : vb1;
                Vec3 side[4] = {point(ue, v0, outer), point(ue, v1, outer), point(ue, v1, bore), point(ue, v0, bore)};
                const float vm = (v0 + v1) * 0.5f;
                const Vec3 facing = point(ue, vm, outer) - point(u[1], vm, outer);
                Vec2 uv[4];
                planar(side, facing, uv);
                quad(side, uv, facing);
            }
            const Core::SplineFrame startFrame = frameAt((s0 + s1) * 0.5f);
            const Core::SplineFrame endFrame = frameAt((e0 + e1) * 0.5f);
            Vec3 cut[4] = {point(ua, s0, outer), point(ub, s1, outer), point(ub, s1, bore), point(ua, s0, bore)};
            Vec2 uv[4];
            planar(cut, -startFrame.tangent, uv);
            quad(cut, uv, -startFrame.tangent);
            Vec3 tear[4] = {point(ua, e0, outer), point(ub, e1, outer), point(ub, e1, bore), point(ua, e0, bore)};
            planar(tear, endFrame.tangent, uv);
            quad(tear, uv, endFrame.tangent);
        }
    }
}

bool ProceduralModelLoadSlot::GenerateSpline(const Assets::SplineParams& p)
{
    const int N = static_cast<int>(p.spline.points.Size());
    if (N < 2) return false;

    const bool bClosed = p.spline.bClosed;
    const int segs = std::max(1, p.segmentsPerSpan);
    const int totalSpans = bClosed ? N : N - 1;
    const int totalRings = bClosed ? totalSpans * segs : totalSpans * segs + 1;

    using Frame = Core::SplineFrame;
    Core::Vector<Frame> frames(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel);
    Core::SampleSplineFrames(p.spline, p.segmentsPerSpan, p.rollAngle, frames);

    Core::Vector<Assets::FullVertex> vertices(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel);
    Core::Vector<uint32_t> indices(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel);

    if (Assets::CanShardSpline(p) && frames.Size() > 1) {
        Core::Vector<float> distances(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel, frames.Size());
        float travelled = 0.0f;
        for (size_t i = 0; i < frames.Size(); i++) {
            if (i > 0) { travelled += glm::distance(frames[i].pos, frames[i - 1].pos); }
            distances.PushBack(travelled);
        }
        BuildSplineShard(p, Core::Span<const Core::SplineFrame>(frames.Data(), frames.Size()), Core::Span<const float>(distances.Data(), distances.Size()), vertices, indices);
        if (indices.IsEmpty()) { return false; }
        return FinalizeGeometry(Core::Span<const Assets::FullVertex>(vertices.Data(), vertices.Size()), Core::Span<const uint32_t>(indices.Data(), indices.Size()));
    }

    // Cross-section profile (closed loop of pos+normal in the frame plane), swept along the path.
    Core::Vector<SplineProfilePoint> ring(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel);
    BuildSplineProfile(p, ring);
    if (ring.Size() < 3) { return false; }

    // Cap polygon + triangulation (ear-clipped so concave profiles cap correctly). Built once, reused per rail/end.
    Core::Vector<Vec2> capOutline(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel);
    Core::Vector<uint32_t> capTris(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel);
    if (p.bCaps && !bClosed) {
        ProfileOutline(ring, capOutline);
        TriangulateProfileCap(capOutline, capTris);
    }

    const Assets::SplineProfileType profileType = p.profile.type;
    const bool bConvexProfile = profileType == Assets::SplineProfileType::Rectangle || profileType == Assets::SplineProfileType::RoundedRect || profileType == Assets::SplineProfileType::Wall;
    const bool bTornCaps = (p.fractureStart > 0.0f || p.fractureEnd > 0.0f) && p.bCaps && !bClosed && bConvexProfile && !p.railing.bEnabled && p.TubeWall() <= 0.0f;
    if (bTornCaps) {
        constexpr float TEAR_SPACING = 0.1f;
        Core::Vector<SplineProfilePoint> dense(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel);
        for (size_t j = 0; j < ring.Size(); j++) {
            const SplineProfilePoint a = ring[j];
            const SplineProfilePoint b = ring[(j + 1) % ring.Size()];
            dense.PushBack(a);
            if (glm::dot(a.normal, b.normal) < 0.999f) { continue; }
            const int inserts = static_cast<int>(glm::distance(a.pos, b.pos) / TEAR_SPACING);
            for (int k = 1; k <= inserts; k++) { dense.PushBack({glm::mix(a.pos, b.pos, static_cast<float>(k) / static_cast<float>(inserts + 1)), a.normal}); }
        }
        ring.Clear();
        for (const SplineProfilePoint& point : dense) { ring.PushBack(point); }
    }
    const int ringSize = static_cast<int>(ring.Size());
    Vec2 profileCentre{0.0f};
    float perimeter = 0.0f;
    for (int j = 0; j < ringSize; j++) {
        profileCentre += ring[j].pos / static_cast<float>(ringSize);
        perimeter += glm::distance(ring[j].pos, ring[(j + 1) % ringSize].pos);
    }
    const int32_t tearTeeth = bTornCaps ? glm::max(8, static_cast<int32_t>(perimeter / 0.15f)) : p.sides;

    Core::Vector<Vec2> laneOffsets(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel);
    if (p.railing.bEnabled) {
        for (int li = 0; li < static_cast<int>(p.railing.lanes.Size()); li++) { laneOffsets.PushBack(p.railing.lanes[li]); }
    }
    else {
        laneOffsets.PushBack(Vec2{0.0f, 0.0f});
    }

    const Vec3 worldUp{0.0f, 1.0f, 0.0f};
    // Horizontal frame from the twist-free tangent (fwd = horizontalized tangent, across = perpendicular), so railing rails/posts stay square to the path without picking up the parallel-transport roll.
    auto horizAxes = [&](const Frame& f, Vec3& across, Vec3& fwd) {
        fwd = f.tangent - worldUp * glm::dot(f.tangent, worldUp);
        if (glm::length(fwd) < DIRECTION_EPSILON) { fwd = f.rRight - worldUp * glm::dot(f.rRight, worldUp); }
        fwd = (glm::length(fwd) < DIRECTION_EPSILON) ? Vec3{0.0f, 0.0f, 1.0f} : glm::normalize(fwd);
        across = glm::normalize(glm::cross(worldUp, fwd));
    };

    // Railing lanes offset in world space (vertical = world up, lateral = tangent-derived across) so stacked rails stay parallel and untwisted; other modes stay frame-relative.
    auto laneCenter = [&](const Frame& f, Vec2 off) -> Vec3 {
        if (p.railing.bEnabled) {
            Vec3 across, fwd;
            horizAxes(f, across, fwd);
            return f.pos + (off.x + p.railing.lateralOffset) * across + off.y * worldUp;
        }
        return f.pos + off.x * f.rRight + off.y * f.rUp;
    };

    const bool bUpright = p.profile.type == Assets::SplineProfileType::Wall;
    auto horizontal = [&](Vec3 v) { return v - worldUp * glm::dot(v, worldUp); };

    // Linear corners are mitred: rings at a control point are projected onto the bisector plane, and sharp corners get one ring per side so each run keeps flat normals.
    struct MeshRing
    {
        Frame frame;
        Vec3 mitre;
        bool bJoinNext;
    };
    constexpr float MITRE_SPLIT_COS = 0.866f;
    const bool bLinear = p.spline.mode == Core::SplineMode::Linear;
    Core::Vector<MeshRing> meshRings(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel);
    bool bWrap = bClosed;
    {
        MeshRing closing{};
        bool bHasClosing = false;
        for (int i = 0; i < totalRings; i++) {
            MeshRing out{frames[i], Vec3(0.0f), true};
            const bool bCorner = bLinear && i % segs == 0 && (bClosed || (i > 0 && i < totalRings - 1));
            if (bCorner) {
                const Frame& prev = frames[(i + totalRings - 1) % totalRings];
                const Vec3 sum = bUpright ? horizontal(prev.tangent) + horizontal(frames[i].tangent) : prev.tangent + frames[i].tangent;
                if (glm::length(sum) > 1e-3f) {
                    out.mitre = glm::normalize(sum);
                    if (glm::dot(prev.tangent, frames[i].tangent) < MITRE_SPLIT_COS) {
                        const float roll = glm::radians(p.rollAngle + frames[i].roll);
                        MeshRing in{frames[i], out.mitre, false};
                        in.frame.tangent = prev.tangent;
                        in.frame.rRight = glm::cos(roll) * prev.right + glm::sin(roll) * prev.up;
                        in.frame.rUp = -glm::sin(roll) * prev.right + glm::cos(roll) * prev.up;
                        if (i == 0) {
                            closing = in;
                            bHasClosing = true;
                        }
                        else {
                            meshRings.PushBack(in);
                        }
                    }
                }
            }
            meshRings.PushBack(out);
        }
        if (bHasClosing) {
            meshRings.PushBack(closing);
            bWrap = false;
        }
    }
    const int meshRingCount = static_cast<int>(meshRings.Size());

    // A thick tube sweeps an outer shell at radius + wall and an inward-facing bore at radius.
    const float wall = p.TubeWall();
    const int shells = wall > 0.0f ? 2 : 1;
    const float outerScale = wall > 0.0f ? (p.radius + wall) / glm::max(p.radius, 0.001f) : 1.0f;

    const bool bTorn = (p.fractureStart > 0.0f || p.fractureEnd > 0.0f) && ((shells == 2 && !p.bCaps) || bTornCaps) && !bClosed && meshRingCount > 1;
    Core::Vector<float> along(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel, static_cast<size_t>(meshRingCount));
    float pathLength = 0.0f;
    if (bTorn) {
        for (int i = 0; i < meshRingCount; i++) {
            if (i > 0) { pathLength += glm::distance(meshRings[i].frame.pos, meshRings[i - 1].frame.pos); }
            along.PushBack(pathLength);
        }
    }
    const float tearStart = glm::min(p.fractureStart, pathLength * 0.4f);
    const float tearEnd = glm::min(p.fractureEnd, pathLength * 0.4f);
    const bool bDent = p.dentRadius > 0.0f && glm::dot(p.dentPush, p.dentPush) > 0.0f;
    Core::Vector<bool> dented(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel);

    for (int rail = 0; rail < static_cast<int>(laneOffsets.Size()); rail++) {
        const Vec2 laneOff = laneOffsets[rail];
        const Vec2 laneScale = p.railing.bEnabled ? p.railing.LaneScale(static_cast<size_t>(rail)) : Vec2{1.0f, 1.0f};
        uint32_t shellBase[2]{};
        const auto railVertexBase = static_cast<uint32_t>(vertices.Size());
        const auto railIndexBase = static_cast<uint32_t>(indices.Size());
        for (int shell = 0; shell < shells; shell++) {
            const bool bBore = shell == 1;
            const float shellScale = bBore ? 1.0f : outerScale;
            const auto baseVertex = static_cast<uint32_t>(vertices.Size());
            shellBase[shell] = baseVertex;

            for (int i = 0; i < meshRingCount; i++) {
                const Frame& f = meshRings[i].frame;
                const Vec3 mitre = meshRings[i].mitre;
                const float mitreFacing = glm::dot(f.tangent, mitre);
                const Vec3 laneOffset = laneCenter(f, laneOff) - f.pos;
                Vec3 secRight = f.rRight, secUp = f.rUp, normalUp = f.rUp;
                if (bUpright) {
                    Vec3 fwd;
                    horizAxes(f, secRight, fwd);
                    secUp = worldUp;
                    const Vec3 upPerp = worldUp - f.tangent * glm::dot(f.tangent, worldUp);
                    normalUp = upPerp / glm::max(glm::dot(upPerp, upPerp), DIVISION_EPSILON);
                }
                const float vCoord = (meshRingCount > 1) ? static_cast<float>(i) / static_cast<float>(meshRingCount - 1) : 0.0f;
                for (int j = 0; j < ringSize; j++) {
                    const SplineProfilePoint& pp = ring[j];
                    const Vec2 pos = pp.pos * laneScale * shellScale;
                    // Normals take the inverse scale so a stretched profile still shades as its own shape.
                    const Vec2 normal = pp.normal / laneScale * (bBore ? -1.0f : 1.0f);
                    Vec3 offset = laneOffset + pos.x * secRight + pos.y * secUp;
                    if (mitreFacing > 1e-3f) { offset -= f.tangent * (glm::dot(offset, mitre) / mitreFacing); }
                    Assets::FullVertex v{};
                    v.position = f.pos + offset;
                    if (bTorn) {
                        const float turn = glm::atan(pp.pos.y - profileCentre.y, pp.pos.x - profileCentre.x) / 6.28318531f;
                        const int32_t side = (static_cast<int32_t>(glm::round(turn * static_cast<float>(tearTeeth))) % tearTeeth + tearTeeth) % tearTeeth;
                        const float startCut = -tearStart * Assets::SplineParams::TearOffset(p.fractureSeed, side, tearTeeth);
                        const float endCut = tearEnd * Assets::SplineParams::TearOffset(p.fractureSeed + 1u, side, tearTeeth);
                        const float fromEnd = pathLength - along[i];
                        if (i == 0 || startCut > along[i]) { v.position += f.tangent * (startCut - along[i]); }
                        else if (i == meshRingCount - 1 || endCut > fromEnd) { v.position -= f.tangent * (endCut - fromEnd); }
                    }
                    if (bDent) {
                        const float x = glm::distance(v.position, p.dentCenter) / p.dentRadius;
                        const float w = x < 1.0f ? (1.0f - x * x) * (1.0f - x * x) : 0.0f;
                        v.position += p.dentPush * w;
                        dented.PushBack(w > 0.0f);
                    }
                    v.normal = glm::normalize(normal.x * secRight + normal.y * normalUp);
                    v.uv = {static_cast<float>(j) / static_cast<float>(ringSize), vCoord};
                    v.tangent = {secRight.x, secRight.y, secRight.z, 1.0f};
                    v.color = {1, 1, 1, 1};
                    vertices.PushBack(v);
                }
            }

            for (int i = 0; i < meshRingCount; i++) {
                if (!meshRings[i].bJoinNext) { continue; }
                if (i == meshRingCount - 1 && !bWrap) { continue; }
                const int nextRing = (i + 1) % meshRingCount;
                for (int j = 0; j < ringSize; j++) {
                    const int jn = (j + 1) % ringSize;
                    const uint32_t a0 = baseVertex + i * ringSize + j, a1 = baseVertex + i * ringSize + jn;
                    const uint32_t b0 = baseVertex + nextRing * ringSize + j, b1 = baseVertex + nextRing * ringSize + jn;
                    const uint32_t outward[6] = {a0, a1, b0, a1, b1, b0};
                    const uint32_t inward[6] = {a0, b0, a1, a1, b0, b1};
                    const uint32_t* quad = bBore ? inward : outward;
                    for (int k = 0; k < 6; k++) { indices.PushBack(quad[k]); }
                }
            }
        }

        if (bDent) {
            const uint32_t railVertexCount = static_cast<uint32_t>(vertices.Size()) - railVertexBase;
            const size_t dentBase = dented.Size() - railVertexCount;
            Core::Vector<Vec3> summed(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel, railVertexCount);
            for (uint32_t k = 0; k < railVertexCount; k++) { summed.PushBack(Vec3(0.0f)); }
            for (size_t t = railIndexBase; t + 2 < indices.Size(); t += 3) {
                const uint32_t a = indices[t], b = indices[t + 1], c = indices[t + 2];
                if (!dented[dentBase + a - railVertexBase] && !dented[dentBase + b - railVertexBase] && !dented[dentBase + c - railVertexBase]) { continue; }
                const Vec3 n = glm::cross(vertices[b].position - vertices[a].position, vertices[c].position - vertices[a].position);
                for (const uint32_t k : {a, b, c}) { summed[k - railVertexBase] += n; }
            }
            for (uint32_t k = 0; k < railVertexCount; k++) {
                if (dented[dentBase + k] && glm::dot(summed[k], summed[k]) > 1e-12f) { vertices[railVertexBase + k].normal = glm::normalize(summed[k]); }
            }
        }

        // Open ends of a thick tube: an annulus from the bore out to the outer shell, facing along the path.
        if (shells == 2 && !p.bCaps && !bClosed) {
            for (const int ringIdx : {0, meshRingCount - 1}) {
                const Vec3 n = meshRings[ringIdx].frame.tangent * (ringIdx == 0 ? -1.0f : 1.0f);
                const Vec3 t = meshRings[ringIdx].frame.rRight;
                for (int j = 0; j < ringSize; j++) {
                    const int jn = (j + 1) % ringSize;
                    Vec3 q[4] = {
                        vertices[shellBase[1] + ringIdx * ringSize + j].position, vertices[shellBase[1] + ringIdx * ringSize + jn].position,
                        vertices[shellBase[0] + ringIdx * ringSize + jn].position, vertices[shellBase[0] + ringIdx * ringSize + j].position,
                    };
                    if (glm::dot(glm::cross(q[1] - q[0], q[2] - q[0]), n) < 0.0f) { std::swap(q[1], q[3]); }
                    const auto rimBase = static_cast<uint32_t>(vertices.Size());
                    for (const Vec3& pos : q) {
                        Assets::FullVertex v{};
                        v.position = pos;
                        v.normal = n;
                        v.uv = {glm::dot(pos, t), glm::dot(pos, glm::cross(n, t))};
                        v.tangent = {t.x, t.y, t.z, 1.0f};
                        v.color = {1, 1, 1, 1};
                        vertices.PushBack(v);
                    }
                    for (const uint32_t k : {0u, 1u, 2u, 0u, 2u, 3u}) { indices.PushBack(rimBase + k); }
                }
            }
        }

        // Flat end caps. CCW outline triangles face +tangent, so the front cap reverses winding.
        if (p.bCaps && !bClosed && !capTris.IsEmpty()) {
            const int outlineSize = static_cast<int>(capOutline.Size());
            auto addCap = [&](int ringIdx, Vec3 capNormal, bool reverse) {
                const Frame& f = frames[ringIdx];
                const Vec3 center = laneCenter(f, laneOff);
                Vec3 capRight = f.rRight, capUp = f.rUp;
                if (bUpright) {
                    Vec3 fwd;
                    horizAxes(f, capRight, fwd);
                    capUp = worldUp;
                    capNormal = glm::dot(capNormal, fwd) < 0.0f ? -fwd : fwd;
                }
                const auto capBase = static_cast<uint32_t>(vertices.Size());
                for (int k = 0; k < outlineSize; k++) {
                    const Vec2 o = capOutline[k] * laneScale * outerScale;
                    Assets::FullVertex v{};
                    v.position = center + o.x * capRight + o.y * capUp;
                    v.normal = capNormal;
                    v.uv = {o.x, o.y};
                    v.tangent = {capRight.x, capRight.y, capRight.z, 1.0f};
                    v.color = {1, 1, 1, 1};
                    vertices.PushBack(v);
                }
                for (size_t ti = 0; ti + 3 <= capTris.Size(); ti += 3) {
                    const uint32_t a = capBase + capTris[ti];
                    const uint32_t b = capBase + capTris[ti + 1];
                    const uint32_t c = capBase + capTris[ti + 2];
                    if (reverse) {
                        indices.PushBack(a);
                        indices.PushBack(c);
                        indices.PushBack(b);
                    }
                    else {
                        indices.PushBack(a);
                        indices.PushBack(b);
                        indices.PushBack(c);
                    }
                }
            };
            if (!bTorn || tearStart <= 0.0f) { addCap(0, -frames[0].tangent, true); }
            if (!bTorn || tearEnd <= 0.0f) { addCap(totalRings - 1, frames[totalRings - 1].tangent, false); }
        }

        // a torn end closes with a crumpled fan: the torn rim, a jagged middle band and a jagged centre
        if (bTorn && bTornCaps) {
            for (const int ringIdx : {0, meshRingCount - 1}) {
                const bool bStart = ringIdx == 0;
                const float depth = bStart ? tearStart : tearEnd;
                if (depth <= 0.0f) { continue; }
                const Vec3 facing = meshRings[ringIdx].frame.tangent * (bStart ? -1.0f : 1.0f);
                const uint32_t rim = shellBase[0] + static_cast<uint32_t>(ringIdx * ringSize);
                Vec3 centre{0.0f};
                for (int j = 0; j < ringSize; j++) { centre += vertices[rim + j].position / static_cast<float>(ringSize); }
                const uint32_t seed = p.fractureSeed + (bStart ? 0u : 1u) + 17u;
                centre += facing * (depth * 0.35f * Assets::BoxParams::FractureNoise(seed, 0, 0, 1, 1));
                Core::Vector<Vec3> band(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel, static_cast<size_t>(ringSize));
                for (int j = 0; j < ringSize; j++) {
                    const int32_t tooth = j * tearTeeth / ringSize;
                    band.PushBack(glm::mix(centre, vertices[rim + j].position, 0.55f) + facing * (depth * 0.45f * Assets::BoxParams::FractureNoise(seed, tooth, 1, tearTeeth, 2)));
                }
                auto triangle = [&](Vec3 a, Vec3 b, Vec3 c) {
                    Vec3 normal = glm::cross(b - a, c - a);
                    if (glm::dot(normal, normal) < 1e-14f) { return; }
                    if (glm::dot(normal, facing) < 0.0f) {
                        std::swap(b, c);
                        normal = -normal;
                    }
                    normal = glm::normalize(normal);
                    const Vec3 t = glm::normalize(b - a);
                    const auto base = static_cast<uint32_t>(vertices.Size());
                    for (const Vec3& pos : {a, b, c}) {
                        Assets::FullVertex v{};
                        v.position = pos;
                        v.normal = normal;
                        v.uv = {glm::dot(pos, t), glm::dot(pos, glm::cross(normal, t))};
                        v.tangent = {t.x, t.y, t.z, 1.0f};
                        v.color = {1, 1, 1, 1};
                        vertices.PushBack(v);
                    }
                    for (const uint32_t k : {0u, 1u, 2u}) { indices.PushBack(base + k); }
                };
                for (int j = 0; j < ringSize; j++) {
                    const int jn = (j + 1) % ringSize;
                    const Vec3 a = vertices[rim + j].position;
                    const Vec3 b = vertices[rim + jn].position;
                    triangle(centre, band[j], band[jn]);
                    triangle(band[j], a, b);
                    triangle(band[j], b, band[jn]);
                }
            }
        }
    }

    // Cross planks bridge exactly two lanes (deck boards/sleepers); 3+ lanes have no unambiguous pairing.
    if (p.railing.bEnabled && p.railing.lanes.Size() == 2 && p.bCrossPlanks) {
        const float plankThickness = std::max(0.001f, p.crossPlankThickness);
        const float halfLength = std::max(0.001f, p.crossPlankLength) * 0.5f;
        const int plankInterval = std::max(1, p.crossPlankInterval);
        const Vec2 laneA = p.railing.lanes[0];
        const Vec2 laneB = p.railing.lanes[1];

        auto plankVert = [](Vec3 pos, Vec3 normal, Vec3 tan, float u, float v) {
            Assets::FullVertex vert{};
            vert.position = pos;
            vert.normal = normal;
            vert.uv = {u, v};
            vert.tangent = {tan.x, tan.y, tan.z, 1.0f};
            vert.color = {1, 1, 1, 1};
            return vert;
        };
        auto addPlankFace = [&](Vec3 a, Vec3 b, Vec3 c, Vec3 d, Vec3 n, Vec3 tan) {
            const bool flip = glm::dot(glm::cross(b - a, c - a), n) < 0.0f;
            const auto fb = static_cast<uint32_t>(vertices.Size());
            vertices.PushBack(plankVert(a, n, tan, 0, 0));
            vertices.PushBack(plankVert(b, n, tan, 1, 0));
            vertices.PushBack(plankVert(c, n, tan, 1, 1));
            vertices.PushBack(plankVert(d, n, tan, 0, 1));
            if (!flip) {
                indices.PushBack(fb); indices.PushBack(fb + 1); indices.PushBack(fb + 2);
                indices.PushBack(fb); indices.PushBack(fb + 2); indices.PushBack(fb + 3);
            }
            else {
                indices.PushBack(fb); indices.PushBack(fb + 2); indices.PushBack(fb + 1);
                indices.PushBack(fb); indices.PushBack(fb + 3); indices.PushBack(fb + 2);
            }
        };

        // Plank length is an explicit world-space span centered on the ring, independent of segmentsPerSpan tessellation.
        const int plankMaxRing = bClosed ? totalRings : totalRings - 1;
        for (int i = 0; i < plankMaxRing; i += plankInterval) {
            const Frame& f = frames[i];
            Vec3 across, fwd;
            horizAxes(f, across, fwd);

            const Vec3 centerA = laneCenter(f, laneA) + p.crossPlankHeight * worldUp;
            const Vec3 centerB = laneCenter(f, laneB) + p.crossPlankHeight * worldUp;

            const Vec3 topA0 = centerA - halfLength * fwd, topA1 = centerA + halfLength * fwd;
            const Vec3 topB0 = centerB - halfLength * fwd, topB1 = centerB + halfLength * fwd;
            const Vec3 botA0 = topA0 - plankThickness * worldUp, botA1 = topA1 - plankThickness * worldUp;
            const Vec3 botB0 = topB0 - plankThickness * worldUp, botB1 = topB1 - plankThickness * worldUp;

            addPlankFace(topA0, topB0, topB1, topA1, worldUp, across);
            addPlankFace(botA0, botB0, botB1, botA1, -worldUp, across);
            addPlankFace(botA0, botB0, topB0, topA0, -fwd, across);
            addPlankFace(botA1, botB1, topB1, topA1, fwd, across);
            addPlankFace(botA0, botA1, topA1, topA0, -across, fwd);
            addPlankFace(botB0, botB1, topB1, topB0, across, fwd);
        }
    }

    // Vertical posts (balusters) at ring intervals, centered on the path, extruded postBottom->postTop along world up (plumb, independent of path slope/roll).
    if (p.railing.bEnabled && p.railing.bPosts) {
        const float pb = p.railing.postBottom;
        const float pt = p.railing.postTop;
        // Clamp the post cross-section to the rail width so a post never pokes out from under the rail (authoritative; the editor mirrors this).
        const float railWidth = ((p.profile.type == Assets::SplineProfileType::Tube) ? 2.0f * p.radius : std::max(p.profile.width, p.profile.height)) * p.railing.MinLaneScale();
        const float hw = std::max(0.001f, std::min(p.railing.postSize.x, railWidth)) * 0.5f;
        const float hd = std::max(0.001f, std::min(p.railing.postSize.y, railWidth)) * 0.5f;

        auto postVert = [](Vec3 pos, Vec3 normal, Vec3 tan, float u, float v) {
            Assets::FullVertex vert{};
            vert.position = pos;
            vert.normal = normal;
            vert.uv = {u, v};
            vert.tangent = {tan.x, tan.y, tan.z, 1.0f};
            vert.color = {1, 1, 1, 1};
            return vert;
        };
        auto addFace = [&](Vec3 a, Vec3 b, Vec3 c, Vec3 d, Vec3 n, Vec3 tan) {
            const bool flip = glm::dot(glm::cross(b - a, c - a), n) < 0.0f;
            const auto fb = static_cast<uint32_t>(vertices.Size());
            vertices.PushBack(postVert(a, n, tan, 0, 0));
            vertices.PushBack(postVert(b, n, tan, 1, 0));
            vertices.PushBack(postVert(c, n, tan, 1, 1));
            vertices.PushBack(postVert(d, n, tan, 0, 1));
            if (!flip) {
                indices.PushBack(fb); indices.PushBack(fb + 1); indices.PushBack(fb + 2);
                indices.PushBack(fb); indices.PushBack(fb + 2); indices.PushBack(fb + 3);
            }
            else {
                indices.PushBack(fb); indices.PushBack(fb + 2); indices.PushBack(fb + 1);
                indices.PushBack(fb); indices.PushBack(fb + 3); indices.PushBack(fb + 2);
            }
        };

        const bool bRound = p.railing.postShape != Assets::SplinePostShape::Box;
        const float postRadius = hw;
        const int postSides = std::clamp(p.railing.postSides, 3, 64);

        // Revolved around world up; profile entries are (radius, height) with (radial, up) normals, joined to the previous entry when bJoin.
        struct PostProfilePoint
        {
            float radius;
            float height;
            Vec2 normal;
            bool bJoin;
        };
        Core::InlineVector<PostProfilePoint, 48> postProfile{};
        if (bRound) {
            const float lo = std::min(pb, pt);
            const float hi = std::max(pb, pt);
            if (p.railing.postShape == Assets::SplinePostShape::Cylinder) {
                postProfile.PushBack({0.0f, lo, {0.0f, -1.0f}, false});
                postProfile.PushBack({postRadius, lo, {0.0f, -1.0f}, true});
                postProfile.PushBack({postRadius, lo, {1.0f, 0.0f}, false});
                postProfile.PushBack({postRadius, hi, {1.0f, 0.0f}, true});
                postProfile.PushBack({postRadius, hi, {0.0f, 1.0f}, false});
                postProfile.PushBack({0.0f, hi, {0.0f, 1.0f}, true});
            }
            else {
                const float r = std::min(postRadius, (hi - lo) * 0.5f);
                const float bottomCenter = lo + r;
                const float topCenter = hi - r;
                const int hemiSteps = std::max(2, postSides / 4);
                // Poles get exactly zero radius so their collapsed triangles are exactly degenerate.
                for (int k = 0; k <= hemiSteps; k++) {
                    const float phi = -0.5f * glm::pi<float>() + 0.5f * glm::pi<float>() * static_cast<float>(k) / static_cast<float>(hemiSteps);
                    postProfile.PushBack({k == 0 ? 0.0f : r * std::cos(phi), bottomCenter + r * std::sin(phi), {std::cos(phi), std::sin(phi)}, k > 0});
                }
                for (int k = 0; k <= hemiSteps; k++) {
                    const float phi = 0.5f * glm::pi<float>() * static_cast<float>(k) / static_cast<float>(hemiSteps);
                    postProfile.PushBack({k == hemiSteps ? 0.0f : r * std::cos(phi), topCenter + r * std::sin(phi), {std::cos(phi), std::sin(phi)}, true});
                }
            }
        }

        auto addRoundPost = [&](Vec3 base, Vec3 u, Vec3 w) {
            const uint32_t ringVerts = static_cast<uint32_t>(postSides + 1);
            const auto first = static_cast<uint32_t>(vertices.Size());
            const float vScale = postProfile.Size() > 1 ? 1.0f / static_cast<float>(postProfile.Size() - 1) : 0.0f;
            for (size_t k = 0; k < postProfile.Size(); k++) {
                const PostProfilePoint& pp = postProfile[k];
                for (int j = 0; j <= postSides; j++) {
                    const float theta = 2.0f * glm::pi<float>() * static_cast<float>(j) / static_cast<float>(postSides);
                    const Vec3 radial = std::cos(theta) * u + std::sin(theta) * w;
                    const Vec3 around = -std::sin(theta) * u + std::cos(theta) * w;
                    Assets::FullVertex v{};
                    v.position = base + pp.height * worldUp + pp.radius * radial;
                    v.normal = glm::normalize(pp.normal.x * radial + pp.normal.y * worldUp);
                    v.uv = {static_cast<float>(j) / static_cast<float>(postSides), static_cast<float>(k) * vScale};
                    v.tangent = {around.x, around.y, around.z, 1.0f};
                    v.color = {1, 1, 1, 1};
                    vertices.PushBack(v);
                }
            }
            auto emitTri = [&](uint32_t a, uint32_t b, uint32_t c) {
                const Vec3 e1 = vertices[b].position - vertices[a].position;
                const Vec3 e2 = vertices[c].position - vertices[a].position;
                const Vec3 n = glm::cross(e1, e2);
                // Relative, so thin pole triangles on small or finely sliced posts survive; only collapsed ones are dropped.
                if (glm::dot(n, n) <= 1e-12f * glm::dot(e1, e1) * glm::dot(e2, e2)) { return; }
                const bool bFlip = glm::dot(n, vertices[a].normal + vertices[b].normal + vertices[c].normal) < 0.0f;
                indices.PushBack(a);
                indices.PushBack(bFlip ? c : b);
                indices.PushBack(bFlip ? b : c);
            };
            for (size_t k = 1; k < postProfile.Size(); k++) {
                if (!postProfile[k].bJoin) { continue; }
                const uint32_t lower = first + static_cast<uint32_t>(k - 1) * ringVerts;
                const uint32_t upper = first + static_cast<uint32_t>(k) * ringVerts;
                for (uint32_t j = 0; j < static_cast<uint32_t>(postSides); j++) {
                    emitTri(lower + j, lower + j + 1, upper + j + 1);
                    emitTri(lower + j, upper + j + 1, upper + j);
                }
            }
        };

        const Core::Span<const Frame> frameSpan(frames.Data(), frames.Size());
        const float postSpacing = p.railing.PostSpacing();
        const float lastRing = static_cast<float>(totalRings - 1);
        const float postEnd = bClosed ? static_cast<float>(totalRings) - POSITION_EPSILON : lastRing + POSITION_EPSILON;
        for (int k = 0; static_cast<float>(k) * postSpacing < postEnd; k++) {
            const float t = static_cast<float>(k) * postSpacing;
            const Frame f = Core::LerpSplineFrame(frameSpan, t, bClosed);
            // Plumb baluster: extrude along world up; cross-section axes come from the tangent so the prism stays vertical and square to the path (no parallel-transport twist).
            Vec3 u, w;
            horizAxes(f, u, w);
            Vec3 postBase = f.pos + (p.railing.lateralOffset + p.railing.postLateral) * u;
            // Tuck end posts inward by half their depth so they sit flush with the open rail's end caps instead of straddling them.
            const float tuck = bRound ? postRadius : hd;
            if (!bClosed && totalRings > 1) {
                if (k == 0) { postBase += tuck * glm::normalize(frames[1].pos - frames[0].pos); }
                else if (std::abs(t - lastRing) < POSITION_EPSILON) { postBase += tuck * glm::normalize(frames[totalRings - 2].pos - frames[totalRings - 1].pos); }
            }
            if (bRound) {
                addRoundPost(postBase, u, w);
                continue;
            }
            const Vec3 cBot = postBase + pb * worldUp;
            const Vec3 cTop = postBase + pt * worldUp;
            const Vec3 b00 = cBot - hw * u - hd * w, b10 = cBot + hw * u - hd * w, b11 = cBot + hw * u + hd * w, b01 = cBot - hw * u + hd * w;
            const Vec3 t00 = cTop - hw * u - hd * w, t10 = cTop + hw * u - hd * w, t11 = cTop + hw * u + hd * w, t01 = cTop - hw * u + hd * w;

            addFace(t00, t10, t11, t01, worldUp, u);
            addFace(b00, b10, b11, b01, -worldUp, u);
            addFace(b00, b10, t10, t00, -w, u);
            addFace(b01, b11, t11, t01, w, u);
            addFace(b00, b01, t01, t00, -u, w);
            addFace(b10, b11, t11, t10, u, w);
        }
    }

    return FinalizeGeometry(vertices, indices);
}

bool ProceduralModelLoadSlot::AllocateGPUResources() const
{
    struct BufferAlloc
    {
        std::mutex* mutex;
        OffsetAllocator::Allocator* allocator;
        OffsetAllocator::Allocation* allocation;
    };

    Core::InlineVector<BufferAlloc, 6> allocated;

    auto rollback = [&]() {
        for (auto& prev : allocated) {
            std::lock_guard lock(*prev.mutex);
            prev.allocator->free(*prev.allocation);
        }
    };

    auto tryAlloc = [&](std::mutex& m, OffsetAllocator::Allocator& a, OffsetAllocator::Allocation& out, size_t size, const char* name) -> bool {
        std::lock_guard lock(m);
        out = a.allocate(size);
        if (out.metadata == OffsetAllocator::Allocation::NO_SPACE) {
            SPDLOG_ERROR("[ProceduralModelLoadSlot] Not enough space in {}", name);
            return false;
        }
        allocated.PushBack({&m, &a, &out});
        return true;
    };

    if (!tryAlloc(resourceManager->vertexBufferAllocatorMutex, resourceManager->vertexBufferAllocator,
                  outputModel->modelData.vertexPositionAllocation, rawData.vertices.Size() * sizeof(VertexPosition),
                  "mega vertex position buffer")) {
        rollback();
        return false;
    }

    if (!tryAlloc(resourceManager->meshletVertexBufferAllocatorMutex, resourceManager->meshletVertexBufferAllocator,
                  outputModel->modelData.meshletVertexAllocation, rawData.meshletVertices.Size() * sizeof(uint32_t),
                  "mega meshlet vertex buffer")) {
        rollback();
        return false;
    }

    if (!tryAlloc(resourceManager->meshletTriangleBufferAllocatorMutex, resourceManager->meshletTriangleBufferAllocator,
                  outputModel->modelData.meshletTriangleAllocation, rawData.meshletTriangles.Size() / 3 * sizeof(uint32_t),
                  "mega meshlet triangle buffer")) {
        rollback();
        return false;
    }

    if (!tryAlloc(resourceManager->meshletBufferAllocatorMutex, resourceManager->meshletBufferAllocator,
                  outputModel->modelData.meshletAllocation, rawData.meshlets.Size() * sizeof(Meshlet),
                  "mega meshlet buffer")) {
        rollback();
        return false;
    }

    if (!tryAlloc(resourceManager->primitiveBufferAllocatorMutex, resourceManager->primitiveBufferAllocator,
                  outputModel->modelData.primitiveAllocation, rawData.primitives.Size() * sizeof(Primitive),
                  "mega primitive buffer")) {
        rollback();
        return false;
    }

    if (!tryAlloc(resourceManager->indexBufferAllocatorMutex, resourceManager->indexBufferAllocator,
                  outputModel->modelData.indexAllocation, (rawData.indices.Size() + rawData.lodIndices.Size()) * sizeof(uint32_t),
                  "mega index buffer")) {
        rollback();
        return false;
    }

    return true;
}

void ProceduralModelLoadSlot::PrepareUploadData()
{
    uint32_t vertexOffset = outputModel->modelData.vertexPositionAllocation.offset / sizeof(VertexPosition);
    uint32_t meshletVerticesOffset = outputModel->modelData.meshletVertexAllocation.offset / sizeof(uint32_t);
    uint32_t meshletTriangleOffset = outputModel->modelData.meshletTriangleAllocation.offset / sizeof(uint32_t);

    for (Meshlet& meshlet : rawData.meshlets) {
        meshlet.vertexOffset += vertexOffset;
        meshlet.meshletVertexOffset += meshletVerticesOffset;
        meshlet.meshletTriangleOffset = meshlet.meshletTriangleOffset / 3 + meshletTriangleOffset;
    }

    uint32_t meshletOffset = outputModel->modelData.meshletAllocation.offset / sizeof(Meshlet);
    for (auto& primitive : rawData.primitives) {
        primitive.meshletOffset += meshletOffset;
    }

    for (auto& mesh : rawData.allMeshes) {
        for (auto& primitiveIndex : mesh.primitiveProperties) {
            const uint32_t localPi = primitiveIndex.index;
            const size_t indexEnd = localPi + 1 < rawData.primitives.Size() ? rawData.primitives[localPi + 1].indexOffset : rawData.indices.Size();
            primitiveIndex.triangleCount = static_cast<uint32_t>((indexEnd - rawData.primitives[localPi].indexOffset) / 3);
            primitiveIndex.meshletCount = static_cast<uint32_t>(rawData.primitives[localPi].meshletCount.x);
            primitiveIndex.boundingBoxMin = rawData.primitives[localPi].boundingBoxMin;
            primitiveIndex.boundingBoxMax = rawData.primitives[localPi].boundingBoxMax;
            primitiveIndex.boundingSphere = rawData.primitives[localPi].boundingSphere;
        }
    }

    // Rebase indices and indexOffset to global for ray-query triangle fetch
    uint32_t indexOffset = outputModel->modelData.indexAllocation.offset / sizeof(uint32_t);
    for (auto& primitive : rawData.primitives) {
        primitive.indexOffset += indexOffset;
    }
    for (uint32_t& index : rawData.indices) {
        index += vertexOffset;
    }
    if (!outputModel->modelData.bLocalLodIndices) {
        for (uint32_t& index : rawData.lodIndices) {
            index += vertexOffset;
        }
    }
    for (Assets::PrimitiveLodIndices& lods : outputModel->modelData.lodIndices) {
        for (uint32_t& offset : lods.indexOffset) {
            offset += indexOffset;
        }
    }

    uint32_t primitiveOffsetCount = outputModel->modelData.primitiveAllocation.offset / sizeof(Primitive);
    for (auto& mesh : rawData.allMeshes) {
        for (auto& primitiveIndex : mesh.primitiveProperties) {
            primitiveIndex.index += primitiveOffsetCount;
        }
    } {
        Core::HeapArray<Assets::MeshInformation>& dst = outputModel->modelData.meshes;
        assert(!dst.IsAllocated() && "modelData.meshes was found to be allocated (memory leak)");
        dst = Core::HeapArray<Assets::MeshInformation>(&memoryManager->Assets(), Core::AllocTag::AssetModel, rawData.allMeshes.Size());
        for (size_t i = 0; i < rawData.allMeshes.Size(); ++i) {
            dst[i] = rawData.allMeshes[i];
        }
    }

    // No nodes for procedural
    /*{
        Core::HeapArray<Assets::Node>& dst = outputModel->modelData.nodes;
        assert(!dst.IsAllocated() && "modelData.nodes was found to be allocated (memory leak)");
        dst = Core::HeapArray<Assets::Node>(&memoryManager->Assets(), Core::AllocTag::AssetModel, rawData.nodes.Size());
        for (size_t i = 0; i < rawData.nodes.Size(); ++i) {
            dst[i] = rawData.nodes[i];
        }
    }*/

    // No materials for procedural
    /*{
        Core::HeapArray<Assets::Material>& dst = outputModel->modelData.materials;
        assert(!dst.IsAllocated() && "modelData.materials was found to be allocated (memory leak)");
        dst = Core::HeapArray<Assets::Material>(&memoryManager->Assets(), Core::AllocTag::AssetModel, rawData.materials.Size());
        for (size_t i = 0; i < rawData.materials.Size(); ++i) {
            dst[i] = rawData.materials[i];
        }
    }*/
}

void ProceduralModelLoadSlot::UploadGeometry(VkCommandBuffer cmd, const Core::InlineFunction<void(bool)>& submitAndWait)
{
    ZoneScopedN("UploadGeometry");

    Core::LinearAllocator& stagingAllocator = uploadStaging->GetStagingAllocator();
    Render::AllocatedBuffer& stagingBuffer = uploadStaging->GetStagingBuffer();

    auto uploadBuffer = [&](const void* sourceData, size_t count,
                            size_t srcStride, size_t srcOffset, size_t dstElementSize,
                            VkBuffer targetBuffer, VkDeviceSize targetOffset) {
        size_t uploaded = 0; // in elements

        while (uploaded < count) {
            size_t elemsRemaining = count - uploaded;
            size_t bytesRemaining = elemsRemaining * dstElementSize;
            size_t allocation = stagingAllocator.Allocate(bytesRemaining);

            if (allocation == SIZE_MAX) {
                size_t freeSpace = stagingAllocator.GetRemaining();
                size_t elemsCanFit = freeSpace / dstElementSize;
                if (elemsCanFit == 0) {
                    submitAndWait(true);
                    stagingAllocator.Reset();
                    continue;
                }
                elemsRemaining = std::min(elemsRemaining, elemsCanFit);
                bytesRemaining = elemsRemaining * dstElementSize;
                allocation = stagingAllocator.Allocate(bytesRemaining);
                assert(allocation != SIZE_MAX);
            }

            char* dstPtr = static_cast<char*>(stagingBuffer.allocationInfo.pMappedData) + allocation;

            if (srcStride == dstElementSize && srcOffset == 0) {
                const char* srcPtr = static_cast<const char*>(sourceData) + uploaded * dstElementSize;
                memcpy(dstPtr, srcPtr, bytesRemaining);
            } else if (dstElementSize == 8) {
                // Constant-size copies compile to plain moves; the vertex de-interleave hits this (positions) and the 16B branch (attributes)
                const char* srcPtr = static_cast<const char*>(sourceData) + uploaded * srcStride + srcOffset;
                for (size_t i = 0; i < elemsRemaining; ++i) {
                    memcpy(dstPtr + i * 8, srcPtr + i * srcStride, 8);
                }
            } else if (dstElementSize == 16) {
                const char* srcPtr = static_cast<const char*>(sourceData) + uploaded * srcStride + srcOffset;
                for (size_t i = 0; i < elemsRemaining; ++i) {
                    memcpy(dstPtr + i * 16, srcPtr + i * srcStride, 16);
                }
            } else {
                for (size_t i = 0; i < elemsRemaining; ++i) {
                    const char* srcPtr = static_cast<const char*>(sourceData) + (uploaded + i) * srcStride + srcOffset;
                    memcpy(dstPtr + i * dstElementSize, srcPtr, dstElementSize);
                }
            }

            VkBufferCopy copyRegion{};
            copyRegion.srcOffset = allocation;
            copyRegion.dstOffset = targetOffset + uploaded * dstElementSize;
            copyRegion.size = bytesRemaining;
            vkCmdCopyBuffer(cmd, stagingBuffer.handle, targetBuffer, 1, &copyRegion);

            uploaded += elemsRemaining;
        }
    };

    const VkDeviceSize positionBufOffset = outputModel->modelData.vertexPositionAllocation.offset;
    const VkDeviceSize attributeBufOffset = (positionBufOffset / sizeof(VertexPosition)) * sizeof(VertexAttribute);

    uploadBuffer(rawData.vertices.Data(), rawData.vertices.Size(),
                 sizeof(Assets::Vertex), 0, sizeof(VertexPosition),
                 resourceManager->megaVertexPositionBuffer.handle, positionBufOffset);

    uploadBuffer(rawData.vertices.Data(), rawData.vertices.Size(),
                 sizeof(Assets::Vertex), offsetof(Assets::Vertex, normalOct), sizeof(VertexAttribute),
                 resourceManager->megaVertexAttributeBuffer.handle, attributeBufOffset);

    uploadBuffer(rawData.meshletVertices.Data(), rawData.meshletVertices.Size(),
                 sizeof(uint32_t), 0, sizeof(uint32_t),
                 resourceManager->megaMeshletVerticesBuffer.handle, outputModel->modelData.meshletVertexAllocation.offset);

    // Pack triangles
    Core::HeapArray<uint32_t> packedTriangles(&memoryManager->AssetsScratch(), Core::AllocTag::AssetModel, rawData.meshletTriangles.Size() / 3);
    for (size_t i = 0; i < rawData.meshletTriangles.Size(); i += 3) {
        uint32_t packed = rawData.meshletTriangles[i + 0] |
                          (rawData.meshletTriangles[i + 1] << 8) |
                          (rawData.meshletTriangles[i + 2] << 16);
        packedTriangles[i / 3] = packed;
    }

    uploadBuffer(packedTriangles.Data(), packedTriangles.Size(),
                 sizeof(uint32_t), 0, sizeof(uint32_t),
                 resourceManager->megaMeshletTrianglesBuffer.handle, outputModel->modelData.meshletTriangleAllocation.offset);

    uploadBuffer(rawData.meshlets.Data(), rawData.meshlets.Size(),
                 sizeof(Meshlet), 0, sizeof(Meshlet),
                 resourceManager->megaMeshletBuffer.handle, outputModel->modelData.meshletAllocation.offset);

    uploadBuffer(rawData.primitives.Data(), rawData.primitives.Size(),
                 sizeof(Primitive), 0, sizeof(Primitive),
                 resourceManager->primitiveBuffer.handle, outputModel->modelData.primitiveAllocation.offset);

    uploadBuffer(rawData.indices.Data(), rawData.indices.Size(),
                 sizeof(uint32_t), 0, sizeof(uint32_t),
                 resourceManager->megaIndexBuffer.handle, outputModel->modelData.indexAllocation.offset);

    if (rawData.lodIndices.Size() > 0) {
        uploadBuffer(rawData.lodIndices.Data(), rawData.lodIndices.Size(),
                     sizeof(uint32_t), 0, sizeof(uint32_t),
                     resourceManager->megaIndexBuffer.handle, outputModel->modelData.indexAllocation.offset + rawData.indices.Size() * sizeof(uint32_t));
    }
}

bool ProceduralModelLoadSlot::BuildBLAS(VkCommandBuffer cmd, const Core::InlineFunction<void(bool)>& submitAndWait)
{
    ZoneScopedN("BuildBLAS");

    const uint32_t primitiveCount = static_cast<uint32_t>(rawData.primitives.Size());

    const VkDeviceAddress vertexBase = resourceManager->megaVertexPositionBuffer.address;
    const VkDeviceAddress indexBase = resourceManager->megaIndexBuffer.address;
    const uint32_t vertexOffsetCount = outputModel->modelData.vertexPositionAllocation.offset / sizeof(VertexPosition);
    const uint32_t indexOffsetCount = outputModel->modelData.indexAllocation.offset / sizeof(uint32_t);

    Core::LinearAllocator& stagingAllocator = uploadStaging->GetStagingAllocator();
    Render::AllocatedBuffer& stagingBuffer = uploadStaging->GetStagingBuffer();
    stagingAllocator.Reset();

    const size_t transformBytes = primitiveCount * sizeof(VkTransformMatrixKHR);
    assert(transformBytes <= stagingAllocator.GetCapacity() && "Staging buffer too small for BLAS transform data");
    stagingAllocator.Allocate(transformBytes);

    auto* transforms = reinterpret_cast<VkTransformMatrixKHR*>(static_cast<char*>(stagingBuffer.allocationInfo.pMappedData));
    for (uint32_t i = 0; i < primitiveCount; ++i) {
        const Primitive& prim = rawData.primitives[i];
        const Vec3 extents = prim.boundingBoxMax - prim.boundingBoxMin;
        const Vec3 mn = prim.boundingBoxMin;

        transforms[i].matrix[0][0] = extents.x;
        transforms[i].matrix[0][1] = 0.f;
        transforms[i].matrix[0][2] = 0.f;
        transforms[i].matrix[0][3] = mn.x;
        transforms[i].matrix[1][0] = 0.f;
        transforms[i].matrix[1][1] = extents.y;
        transforms[i].matrix[1][2] = 0.f;
        transforms[i].matrix[1][3] = mn.y;
        transforms[i].matrix[2][0] = 0.f;
        transforms[i].matrix[2][1] = 0.f;
        transforms[i].matrix[2][2] = extents.z;
        transforms[i].matrix[2][3] = mn.z;
    }

    const uint32_t scratchAlignment = Render::VulkanContext::deviceInfo.accelerationStructureProps.minAccelerationStructureScratchOffsetAlignment;
    const int32_t meshCount = static_cast<int32_t>(outputModel->modelData.meshes.Size());
    const uint32_t primitiveOffsetCount = outputModel->modelData.primitiveAllocation.offset / sizeof(Primitive);

    uint32_t buildCount = 0;
    for (int32_t j = 0; j < meshCount; ++j) {
        buildCount += static_cast<uint32_t>(outputModel->modelData.meshes[j].primitiveProperties.Size());
    }

    if (buildCount == 0) {
        submitAndWait(false);
        return true;
    }

    Core::TlsfAllocator* scratchAlloc = &memoryManager->AssetsScratch();
    blasTransients.geoms = Core::HeapArray<VkAccelerationStructureGeometryKHR>(scratchAlloc, Core::AllocTag::AssetModel, buildCount);
    blasTransients.primCounts = Core::HeapArray<uint32_t>(scratchAlloc, Core::AllocTag::AssetModel, buildCount);
    blasTransients.scratchSizes = Core::HeapArray<VkDeviceSize>(scratchAlloc, Core::AllocTag::AssetModel, buildCount);
    blasTransients.buildInfos = Core::HeapArray<VkAccelerationStructureBuildGeometryInfoKHR>(scratchAlloc, Core::AllocTag::AssetModel, buildCount);
    blasTransients.ranges = Core::HeapArray<VkAccelerationStructureBuildRangeInfoKHR>(scratchAlloc, Core::AllocTag::AssetModel, buildCount);
    blasTransients.rangePtrs = Core::HeapArray<const VkAccelerationStructureBuildRangeInfoKHR*>(scratchAlloc, Core::AllocTag::AssetModel, buildCount);

    Core::HeapArray<VkDeviceSize> asSizes(scratchAlloc, Core::AllocTag::AssetModel, buildCount);
    //
    {
        ZoneScopedN("BLAS Size Query");
        uint32_t buildIndex = 0;
        for (int32_t j = 0; j < meshCount; ++j) {
            Assets::MeshInformation& mesh = outputModel->modelData.meshes[j];
            const int32_t meshPrimitiveCount = static_cast<int32_t>(mesh.primitiveProperties.Size());

            for (int32_t i = 0; i < meshPrimitiveCount; ++i) {
                const Assets::PrimitiveProperty& props = mesh.primitiveProperties[i];
                const uint32_t realPrimitiveIndex = props.index - primitiveOffsetCount;
                const Primitive& prim = rawData.primitives[realPrimitiveIndex];

                const uint32_t indexStart = prim.indexOffset;
                const uint32_t indexEnd = (realPrimitiveIndex + 1 < primitiveCount) ? rawData.primitives[realPrimitiveIndex + 1].indexOffset : indexOffsetCount + static_cast<uint32_t>(rawData.indices.Size());

                VkAccelerationStructureGeometryKHR& geom = blasTransients.geoms[buildIndex];
                geom = {.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR};
                geom.geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
                geom.flags = VK_GEOMETRY_OPAQUE_BIT_KHR;
                auto& tri = geom.geometry.triangles;
                tri.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR;
                tri.vertexFormat = VK_FORMAT_R16G16B16A16_UNORM;
                tri.vertexData.deviceAddress = vertexBase;
                tri.vertexStride = sizeof(VertexPosition);
                tri.maxVertex = vertexOffsetCount + static_cast<uint32_t>(rawData.vertices.Size()) - 1;
                tri.indexType = VK_INDEX_TYPE_UINT32;
                tri.indexData.deviceAddress = indexBase + indexStart * sizeof(uint32_t);
                tri.transformData.deviceAddress = stagingBuffer.address + realPrimitiveIndex * sizeof(VkTransformMatrixKHR);

                blasTransients.primCounts[buildIndex] = (indexEnd - indexStart) / 3;

                VkAccelerationStructureBuildGeometryInfoKHR& buildInfo = blasTransients.buildInfos[buildIndex];
                buildInfo = {.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR};
                buildInfo.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
                buildInfo.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
                buildInfo.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
                buildInfo.geometryCount = 1;
                buildInfo.pGeometries = &geom;

                VkAccelerationStructureBuildSizesInfoKHR sizeInfo{.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR};
                vkGetAccelerationStructureBuildSizesKHR(context->device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &buildInfo, &blasTransients.primCounts[buildIndex], &sizeInfo);

                const VkDeviceSize scratchSize = (sizeInfo.buildScratchSize + scratchAlignment - 1ull) & ~(scratchAlignment - 1ull);
                blasTransients.scratchSizes[buildIndex] = scratchSize;
                asSizes[buildIndex] = sizeInfo.accelerationStructureSize;

                blasTransients.ranges[buildIndex] = {.primitiveCount = blasTransients.primCounts[buildIndex]};
                blasTransients.rangePtrs[buildIndex] = &blasTransients.ranges[buildIndex];
                ++buildIndex;
            }
        }
    }

    if (blasScratch.handle == VK_NULL_HANDLE) {
        VkBufferCreateInfo scratchBufInfo{.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        scratchBufInfo.size = BLAS_SCRATCH_SLOT_SIZE;
        scratchBufInfo.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
        VmaAllocationCreateInfo scratchAllocInfo{};
        scratchAllocInfo.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
        blasScratch = Render::AllocatedBuffer::CreateAllocatedBufferAligned(context, scratchBufInfo, scratchAllocInfo, scratchAlignment);
    }

    const VkDeviceSize poolSize = blasScratch.size;
    uint32_t batchStart = 0;
    VkDeviceSize scratchOffset = 0;
    auto flushBatch = [&](uint32_t batchEnd, bool bReset) {
        if (batchEnd > batchStart) {
            vkCmdBuildAccelerationStructuresKHR(cmd, batchEnd - batchStart, &blasTransients.buildInfos[batchStart], &blasTransients.rangePtrs[batchStart]);
        }
        submitAndWait(bReset);
        batchStart = batchEnd;
        scratchOffset = 0;
    };

    uint32_t buildIndex = 0;
    for (int32_t j = 0; j < meshCount; ++j) {
        Assets::MeshInformation& mesh = outputModel->modelData.meshes[j];
        const int32_t meshPrimitiveCount = static_cast<int32_t>(mesh.primitiveProperties.Size());

        for (int32_t i = 0; i < meshPrimitiveCount; ++i) {
            Assets::PrimitiveProperty& props = mesh.primitiveProperties[i];

            const VkDeviceSize scratchSize = blasTransients.scratchSizes[buildIndex];
            const bool bOversized = scratchSize > poolSize;
            if (bOversized || scratchOffset + scratchSize > poolSize) {
                flushBatch(buildIndex, true);
            }

            const VkDeviceSize alignedASSize = (asSizes[buildIndex] + 255ull) & ~255ull;
            {
                std::lock_guard lock(resourceManager->blasBufferAllocatorMutex);
                props.blasAllocation = resourceManager->blasBufferAllocator.allocate(alignedASSize);
            }
            if (props.blasAllocation.metadata == OffsetAllocator::Allocation::NO_SPACE) {
                SPDLOG_ERROR("[ProceduralModelLoadSlot] No space in mega BLAS buffer for primitive {} of mesh {} of {}", i, j, outputModel->name.c_str());
                return false;
            }

            VkAccelerationStructureCreateInfoKHR createInfo{.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR};
            createInfo.buffer = resourceManager->megaBLASBuffer.handle;
            createInfo.offset = props.blasAllocation.offset;
            createInfo.size = asSizes[buildIndex];
            createInfo.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
            VkAccelerationStructureKHR blas{};
            VK_CHECK(vkCreateAccelerationStructureKHR(context->device, &createInfo, context->HostAllocCallbacks(), &blas));
            props.blasHandle = reinterpret_cast<uint64_t>(blas);

            VkAccelerationStructureDeviceAddressInfoKHR addrInfo{.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR};
            addrInfo.accelerationStructure = blas;
            props.blasDeviceAddress = vkGetAccelerationStructureDeviceAddressKHR(context->device, &addrInfo);

            blasTransients.buildInfos[buildIndex].dstAccelerationStructure = blas;

            if (bOversized) {
                SPDLOG_TRACE("[ProceduralModelLoadSlot] {} mesh {} primitive {} needs {} bytes of BLAS scratch ({} triangles), slot buffer is {}. Building it alone on a temporary buffer.",
                            outputModel->name.c_str(), j, i, scratchSize, blasTransients.primCounts[buildIndex], poolSize);

                VkBufferCreateInfo oversizedBufInfo{.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
                oversizedBufInfo.size = scratchSize;
                oversizedBufInfo.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
                VmaAllocationCreateInfo oversizedAllocInfo{};
                oversizedAllocInfo.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
                Render::AllocatedBuffer oversizedScratch = Render::AllocatedBuffer::CreateAllocatedBufferAligned(context, oversizedBufInfo, oversizedAllocInfo, scratchAlignment);

                blasTransients.buildInfos[buildIndex].scratchData.deviceAddress = oversizedScratch.address;
                flushBatch(buildIndex + 1, true);
            }
            else {
                blasTransients.buildInfos[buildIndex].scratchData.deviceAddress = blasScratch.address + scratchOffset;
                scratchOffset += scratchSize;
            }
            ++buildIndex;
        }
    }

    flushBatch(buildCount, false);
    return true;
}
} // Assets
