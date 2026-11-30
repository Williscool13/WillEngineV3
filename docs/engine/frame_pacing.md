# Frame Pacing

Each game tick starts exactly as long before its target vblank as the frame's work will take: game tick + render thread + GPU. The frame then finishes just in time and shows on an even cadence, with as little queueing as possible.

Frame markers, in order, and the stage `w.pacing.stats` reports from each one to the next:

| Marker | When | Stage to next |
|---|---|---|
| Tick start | The game tick begins | game |
| Handoff | Game tick done, frame given to the render thread | renderPickup |
| Render pickup | Render thread takes the frame | renderFence |
| Render fence done | The frame's previous use of its slot finished | renderCpu |
| Submit | Command buffers submitted | gpuQueue |
| GPU begin | GPU starts the frame | gpu |
| GPU rendered | Frame work done | swapchainWait |
| GPU done | Present copy into the swapchain image done | present |
| Shown | The vblank it displays at, computed from GPU done and the grid | |

Core types: `FramePacing` (`frame_pacing.h`), `VsyncFramePlanner` (`vsync_frame_planner.h`), `VblankThread` (`vblank_thread.h`), `VsyncGridFeed` / `VsyncGrid` (`vsync_grid.h`).

## Vsync grid

- Vblank times come from D3DKMT waits on the window's monitor rather than present timestamps: on AMD, present completion is not display time, and on mixed-refresh setups it steps to another monitor's clock. Chromium hit the same problem and waits on the window's own display vblank: [vsync_thread_win.cc](https://chromium.googlesource.com/chromium/src/+/5bd901b7c943b25df361770dc31a3f2addfff22b/ui/gl/vsync_thread_win.cc), [timestamp drift on a secondary monitor](https://chromium.googlesource.com/chromium/src/+/873b91f1c41220589c05e39a9424ffc99eab785a).
- The monitor is the one SDL commits the window to (`SDL_EVENT_WINDOW_DISPLAY_CHANGED`, sent at 80% overlap).
- Present-complete times are the fallback when the vblank wait can't open.
- If a monitor is asleep, waits will fail and retry forever. Ticks drop to 15 fps until the source recovers.

## Tick timing

A paced tick wakes at its target vblank minus the lead, so its delta is always a whole number of vsync periods and game time advances as evenly as the display.

- Lead: how long before the vblank a tick starts. Raised on a miss, lowered slowly while there is spare slack; queue waits don't count as misses.
- Interval: a tick every N vsyncs. Raised on repeated misses, lowered by probing N-1; a failed probe reverts on its first miss and backs off.
- A late frame pushes the next target past the vblanks it took; a wake that covers several intervals runs the skipped ones as catch-up ticks.
- Unpaced ticks (Off, VRR, no grid) sleep to the frame limit and measure their delta.

## Frames in flight

- 2 by default. 3 when game + render CPU + GPU outlasts two tick spacings, which only happens on CPU-heavy frames.

## VSync modes

| Mode | Present | Ticks |
|---|---|---|
| Off | IMMEDIATE | Unpaced |
| Full | FIFO | Every vsync |
| Auto | FIFO | Every N vsyncs; a frame limit below refresh sets the minimum N |
| VRR | FIFO | Unpaced, capped at 97% of refresh (FreeSync / G-Sync displays) |

## Measuring

`w.pacing.stats`, the `get_frame_cadence` MCP tool, the Performance window, and PresentMon.

## Sharp edges

- Display times are computed from GPU done and the grid, not read from present wait.
- A window straddling monitors paces to its committed display; the part on the other monitor judders.
- VRR mode without VRR engaged is worse than Auto.
