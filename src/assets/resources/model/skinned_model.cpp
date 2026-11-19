//
// Created by William on 2026-11-19.
//

#include "assets/resources/model/skinned_model.h"

#include "render/resource_manager.h"

namespace Assets
{
void SkinData::Reset(Render::ResourceManager* resourceManager)
{
    {
        std::lock_guard lock(resourceManager->skinBufferAllocatorMutex);
        resourceManager->skinBufferAllocator.free(skinAllocation);
    }
    skinAllocation = {};
    influences = 4;
    primitiveRanges.Reset();
    joints.Reset();
    clips.Reset();
    channels.Reset();
    keyTimes.Reset();
    keyValues.Reset();
}
}
