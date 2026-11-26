//
// Created by William on 2026-11-25.
//

#ifndef WILL_ENGINE_VK_FRAME_DONE_QUERY_H
#define WILL_ENGINE_VK_FRAME_DONE_QUERY_H

#include <cstdint>

#include <volk.h>

#include "core/containers/array.h"
#include "render/frame_stamp_ring.h"
#include "render/render_config.h"
#include "render/interface/render_interface.h"

namespace Render
{
struct VulkanContext;

/** One GPU timestamp at the end of each frame's last command buffer, converted to steady_clock us with calibrated timestamps. Render thread only. */
class FrameDoneQuery
{
public:
    void Init(const VulkanContext* context);

    void Destroy();

    /** After the slot's fence wait; publishes the frame that last used it. */
    void Collect(uint32_t frameIndex);

    /** Last command recorded into the frame's final command buffer. */
    void Write(VkCommandBuffer cmd, uint32_t frameIndex, uint64_t renderFrame);

    /** Render frame and when the GPU finished it. */
    const FrameStampRing& Done() const { return done; }

private:
    void Calibrate(int64_t nowUs);

    const VulkanContext* context{};
    VkQueryPool pool{};
    double timestampPeriodNs{1.0};
    Core::Array<uint64_t, Render::FRAME_BUFFER_COUNT> slotRenderFrame{};
    Core::Array<bool, Render::FRAME_BUFFER_COUNT> bSlotWritten{};
    uint64_t anchorTicks{0};
    int64_t anchorUs{0};
    int64_t lastCalibrationUs{0};
    FrameStampRing done{};
};
} // Render

#endif //WILL_ENGINE_VK_FRAME_DONE_QUERY_H
