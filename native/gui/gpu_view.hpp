// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 CoAsia Nexell Co., Ltd.
#pragma once
// gpu_view.hpp - the ISP's device pictures onto GL textures.
//
//   worker thread  stage()      device BGR -> reduced by a whole factor when
//                               wider than a screen (a 4000x3000 pair at full
//                               size costs the frame rate; it is only ever drawn
//                               scaled down), written by the GPU straight into
//                               pinned host memory
//                  stageCrop()  a full-resolution square around a point, for
//                               the magnifier
//   GL thread      upload()     the newest staged copy -> texture. No CUDA call:
//                               the GL thread never waits for the GPU, so a busy
//                               GPU lowers the picture rate but does not stall
//                               the window (the earlier CUDA-GL interop upload
//                               waited 14-39 ms a frame under load).
//
// Three slots, so neither side waits: the worker fills one while GL reads
// another, and the newest finished one is never overwritten mid-read.

#include <cstddef>
#include <memory>

namespace gui {

struct StagedInfo {
    int w = 0, h = 0;           // Of the staged picture.
    int src_w = 0, src_h = 0;   // Of the picture it was taken from.
    int x0 = 0, y0 = 0;         // Crop origin in the source (stageCrop()).
};

class GpuView {
public:
    GpuView();
    ~GpuView();
    GpuView(const GpuView&) = delete;
    GpuView& operator=(const GpuView&) = delete;

    // Worker thread. `dev_bgr` is a device BGR8 plane. Finished (synchronised)
    // before returning: the source is only valid until the next process().
    // Reduced by the largest whole factor that leaves it at least `show_w`
    // wide (and at most 2048). Staged as BGRA.
    bool stage(const void* dev_bgr, int w, int h, size_t pitch, int show_w);
    bool stageCrop(const void* dev_bgr, int w, int h, size_t pitch, int cx, int cy, int size);

    // GL thread. Uploads the newest staged picture into `gl_tex` (allocating
    // it to size); false when nothing new has been staged since the last call.
    bool upload(unsigned int gl_tex, StagedInfo& info);
    // Forget what was staged (live stopped).
    void clear();

    // GL thread, before the context goes (or when the texture is replaced).
    void releaseGl();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace gui
