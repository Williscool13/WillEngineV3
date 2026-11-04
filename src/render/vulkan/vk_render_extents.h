//
// Created by William on 2025-12-11.
//

#ifndef WILL_ENGINE_VK_RENDER_EXTENTS_H
#define WILL_ENGINE_VK_RENDER_EXTENTS_H

#include <glm/glm.hpp>

#include "core/containers/array.h"
#include "core/types/extent.h"

namespace Render
{
/**
 * The scene's sizes. presentExtent follows the viewport panel every frame and is only the final blit destination;
 * outputExtent sizes every viewport-scaled resource and catches up to it once the panel stops changing, the blit stretching between them meanwhile.
 */
struct RenderExtents
{
    RenderExtents(uint32_t width, uint32_t height, float scale)
        : swapchainExtent{width, height}
        , presentExtent{width, height}
        , presentOffset{0, 0}
        , outputExtent{width, height}
        , renderScale(scale)
        , scaledExtent{
              static_cast<uint32_t>(std::lround(static_cast<float>(width) * scale)),
              static_cast<uint32_t>(std::lround(static_cast<float>(height) * scale))
          }
    {}

    void ApplySwapchainResize(uint32_t width, uint32_t height)
    {
        swapchainExtent.width = width;
        swapchainExtent.height = height;
    }

    void SetPresentRect(uint32_t offsetX, uint32_t offsetY, uint32_t width, uint32_t height)
    {
        presentOffset[0] = offsetX;
        presentOffset[1] = offsetY;
        presentExtent.width = width;
        presentExtent.height = height;
    }

    void ApplyOutputResize(uint32_t width, uint32_t height)
    {
        outputExtent.width = width;
        outputExtent.height = height;
        RecomputeScaled();
    }

    void UpdateScale(float newScale)
    {
        renderScale = newScale;
        RecomputeScaled();
    }

    // Swapchain size
    [[nodiscard]] Core::Extent2D GetSwapchainExtent() const { return swapchainExtent; }

    // Viewport panel size (blit destination)
    [[nodiscard]] Core::Extent2D GetPresentExtent() const { return presentExtent; }
    [[nodiscard]] Core::Array<uint32_t, 2> GetPresentOffset() const { return presentOffset; }

    [[nodiscard]] Core::Extent2D GetOutputExtent() const { return outputExtent; }

    // Actual render target size
    [[nodiscard]] Core::Extent2D GetScaledExtent() const { return scaledExtent; }

    [[nodiscard]] float GetAspectRatio() const
    {
        return static_cast<float>(outputExtent.width) / static_cast<float>(outputExtent.height);
    }

    [[nodiscard]] glm::vec2 GetTexelSize() const
    {
        return {1.0f / static_cast<float>(scaledExtent.width),
                1.0f / static_cast<float>(scaledExtent.height)};
    }

private:
    void RecomputeScaled()
    {
        scaledExtent.width = static_cast<uint32_t>(std::lround(static_cast<float>(outputExtent.width) * renderScale));
        scaledExtent.height = static_cast<uint32_t>(std::lround(static_cast<float>(outputExtent.height) * renderScale));
    }

    Core::Extent2D swapchainExtent;
    Core::Extent2D presentExtent;
    Core::Array<uint32_t, 2> presentOffset;
    Core::Extent2D outputExtent;
    float renderScale;
    Core::Extent2D scaledExtent;
};
} // Render

#endif //WILL_ENGINE_VK_RENDER_EXTENTS_H
