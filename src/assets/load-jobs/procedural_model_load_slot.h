//
// Created by William on 2026-03-14.
//

#ifndef WILL_ENGINE_PROCEDURAL_MODEL_LOAD_SLOT_H
#define WILL_ENGINE_PROCEDURAL_MODEL_LOAD_SLOT_H
#include <semaphore>
#include <TaskScheduler.h>

#include "assets/asset_load_types.h"
#include "assets/meshlet_lods.h"

#include "core/containers/inline_function.h"
#include "render/vulkan/vk_resources.h"
#include "core/containers/span.h"
#include "core/containers/vector.h"
#include "core/memory/tlsf_allocator.h"
#include "render/shaders/model_interop.h"

namespace Core
{
class MemoryManager;
}

namespace enki
{
class TaskScheduler;
}

namespace Render
{
struct ResourceManager;
struct VulkanContext;
}

namespace Assets
{
class ProceduralModelLoadSlot
{
public:
    ProceduralModelLoadSlot();

    ~ProceduralModelLoadSlot();

    void Initialize(enki::TaskScheduler* _scheduler, Render::VulkanContext* _context, Render::ResourceManager* _resourceManager,
                    Core::MemoryManager* _memoryManager,
                    Core::InlineFunction<void(VkCommandBuffer cmd, VkFence fence, std::binary_semaphore* completionSignal, VkSemaphore signalSemaphore)> _requestTransferDispatchCallback,
                    Core::InlineFunction<void(VkCommandBuffer cmd, VkFence fence, std::binary_semaphore* completionSignal, VkSemaphore waitSemaphore)> _requestGraphicsDispatchCallback,
                    Core::InlineFunction<void(bool success, ProceduralModelSlotHandle slotHandle)> _notifyCallback);

    void Launch(ProceduralModelSlotHandle _slotHandle, UploadStaging* _uploadStaging, Assets::StaticModel* _outputModel);

    void Clear();

    bool GenerateGeometry();

    bool AllocateGPUResources() const;

    void PrepareUploadData();

    void UploadGeometry(VkCommandBuffer cmd, const Core::InlineFunction<void(bool)>& submitAndWait);

    /**
     * @return false if the mega BLAS buffer ran out of space.
     */
    bool BuildBLAS(VkCommandBuffer cmd, const Core::InlineFunction<void(bool)>& submitAndWait);

    ProceduralModelSlotHandle slotHandle{};

    Assets::StaticModel* outputModel{nullptr};
    UploadStaging* uploadStaging{nullptr};

private:
    struct GenerateModelTask : enki::ITaskSet
    {
        ProceduralModelLoadSlot* loadSlot{nullptr};

        explicit GenerateModelTask() : ITaskSet(1)
        {
            m_Priority = enki::TASK_PRIORITY_LOW;
        }

        void ExecuteRange(enki::TaskSetPartition range, uint32_t threadNum) override;
    };

    GenerateModelTask task{};
    enki::TaskScheduler* scheduler{nullptr};
    Render::VulkanContext* context{nullptr};
    Render::ResourceManager* resourceManager{nullptr};
    Core::MemoryManager* memoryManager{nullptr};
    SubmitContext transferSubmit{};
    SubmitContext graphicsSubmit{};
    VkSemaphore uploadCompleteSemaphore{VK_NULL_HANDLE};
    Render::AllocatedBuffer blasScratch{};

    UnpackedStaticModel rawData{};
    BLASTransients blasTransients{};

    Core::InlineFunction<void(VkCommandBuffer cmd, VkFence fence, std::binary_semaphore* doneSemaphore, VkSemaphore signalSemaphore)> _requestTransferDispatchCallback;
    Core::InlineFunction<void(VkCommandBuffer cmd, VkFence fence, std::binary_semaphore* doneSemaphore, VkSemaphore waitSemaphore)> _requestGraphicsDispatchCallback;
    Core::InlineFunction<void(bool success, ProceduralModelSlotHandle slotHandle)> _notifyCallback;

    VkDeviceSize _blasScratchSize{};

    bool FinalizeGeometry(Core::Span<const Assets::FullVertex> vertices, Core::Span<const uint32_t> indices);

    bool WriteSinglePrimitive(Core::Span<Assets::FullVertex> vertices, const MeshletLods& lods, uint32_t levelCount);

    struct ModuleGroupRange
    {
        uint32_t indexStart{0};
        uint32_t indexCount{0};
        int32_t slot{0};
    };

    bool FinalizeGeometryGroups(Core::Span<const Assets::FullVertex> vertices, Core::Span<const uint32_t> indices, Core::Span<const ModuleGroupRange> groups);

    bool GenerateShapeVariant(Assets::ProceduralParams& params);

    // While set, FinalizeGeometry appends into these instead of building the model (module part accumulation)
    Core::Vector<Assets::FullVertex>* moduleSinkVertices{nullptr};
    Core::Vector<uint32_t>* moduleSinkIndices{nullptr};

    bool GenerateStaircase(const Assets::StaircaseParams& p);

    bool GenerateStaircaseDetailed(const Assets::StaircaseParams& p);

    bool GenerateBox(const Assets::BoxParams& p);
    bool GenerateFracturedBox(const Assets::BoxParams& p);

    bool GenerateCylinder(const Assets::CylinderParams& p);

    bool GenerateCapsule(const Assets::CapsuleParams& p);

    bool GenerateTorus(const Assets::TorusParams& p);

    bool GenerateArch(const Assets::ArchParams& p);

    bool GenerateWedge(const Assets::WedgeParams& p);

    bool GenerateCone(const Assets::ConeParams& p);

    bool GenerateDoor(const Assets::DoorParams& p);

    bool GeneratePlane(const Assets::PlaneParams& p);

    bool GenerateSphere(const Assets::SphereParams& p);

    bool GenerateSubdividedSphere(const Assets::SubdividedSphereParams& p);

    bool GenerateHemisphere(const Assets::HemisphereParams& p);

    bool GeneratePipe(const Assets::PipeParams& p);

    bool GenerateTetrahedron(const Assets::TetrahedronParams& p);

    bool GenerateOctahedron(const Assets::OctahedronParams& p);

    bool GenerateIcosahedron(const Assets::IcosahedronParams& p);

    bool GenerateDodecahedron(const Assets::DodecahedronParams& p);

    bool GenerateKleinBottle(const Assets::KleinBottleParams& p);

    bool GenerateTrefoilKnot(const Assets::TrefoilKnotParams& p);

    bool GenerateCurvedRamp(const Assets::CurvedRampParams& p);

    bool GenerateBowl(const Assets::BowlParams& p);

    bool GenerateSpiralStaircase(const Assets::SpiralStaircaseParams& p);

    bool GenerateRing(const Assets::RingParams& p);

    bool GenerateWall(const Assets::WallParams& p);

    bool GenerateLattice(const Assets::LatticeParams& p);

    bool GenerateCorrugatedPanel(const Assets::CorrugatedPanelParams& p);

    bool GenerateTerrace(const Assets::TerraceParams& p);

    bool GenerateTerraceRamp(const Assets::TerraceParams& p);

    bool GeneratePyramid(const Assets::PyramidParams& p);

    bool GenerateSlantedBeam(const Assets::SlantedBeamParams& p);
    bool GeneratePilaster(const Assets::PilasterParams& p);
    bool GenerateCofferedSlab(const Assets::CofferedSlabParams& p);
    bool GenerateTube(const Assets::TubeParams& p);
    bool GenerateRepeated(Assets::ProceduralParams& params, const Assets::ProceduralRepeat& repeat);

    bool GenerateModule(const Assets::ModuleParams& p);

    bool GenerateSpline(const Assets::SplineParams& p);

    bool GenerateText3D(const Assets::Text3DParams& p);
};
} // Assets

#endif //WILL_ENGINE_PROCEDURAL_MODEL_LOAD_SLOT_H
