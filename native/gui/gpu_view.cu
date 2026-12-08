// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 CoAsia Nexell Co., Ltd.
#include "gpu_view.hpp"

#include <GL/gl.h>
#include <cuda_runtime.h>

#include <algorithm>
#include <cstdint>
#include <mutex>

namespace gui {
namespace {

// One output pixel = the mean of a factor x factor block (factor 1: a copy),
// written as BGRA: GL takes 4-byte BGRA without converting it on the CPU.
__global__ void downscaleBgr(const uint8_t* src, size_t src_pitch, uint8_t* dst, size_t dst_pitch, int w, int h,
                             int factor) {
    const int x = blockIdx.x * blockDim.x + threadIdx.x;
    const int y = blockIdx.y * blockDim.y + threadIdx.y;
    if (x >= w || y >= h) return;
    unsigned b = 0, g = 0, r = 0;
    for (int dy = 0; dy < factor; ++dy) {
        const uint8_t* row = src + size_t(y * factor + dy) * src_pitch + size_t(x * factor) * 3;
        for (int dx = 0; dx < factor; ++dx) {
            b += row[dx * 3];
            g += row[dx * 3 + 1];
            r += row[dx * 3 + 2];
        }
    }
    const unsigned n = unsigned(factor * factor);
    uchar4* o = reinterpret_cast<uchar4*>(dst + size_t(y) * dst_pitch) + x;
    *o = make_uchar4(uint8_t((b + n / 2) / n), uint8_t((g + n / 2) / n), uint8_t((r + n / 2) / n), 255);
}

struct Slot {
    uint8_t* host = nullptr;   // pinned, mapped: the kernel writes it, GL reads it
    uint8_t* dev = nullptr;    // the same memory as the device sees it
    size_t bytes = 0;
    size_t pitch = 0;
    StagedInfo info;
};

} // namespace

struct GpuView::Impl {
    static constexpr int kSlots = 3;
    Slot slot[kSlots];
    int write = 0, ready = -1, in_use = -1;
    bool fresh = false;
    std::mutex m;
    cudaStream_t stream = nullptr;   // The worker's; never the default stream
    int tex_w = 0, tex_h = 0;

    bool reserve(Slot& s, size_t bytes) {
        if (bytes <= s.bytes) return true;
        if (s.host) cudaFreeHost(s.host);
        s = Slot{};
        void* p = nullptr;
        if (cudaHostAlloc(&p, bytes, cudaHostAllocMapped) != cudaSuccess) {
            cudaGetLastError();
            return false;
        }
        void* d = nullptr;
        if (cudaHostGetDevicePointer(&d, p, 0) != cudaSuccess) {
            cudaGetLastError();
            cudaFreeHost(p);
            return false;
        }
        s.host = static_cast<uint8_t*>(p);
        s.dev = static_cast<uint8_t*>(d);
        s.bytes = bytes;
        return true;
    }
    Slot* begin() {
        std::lock_guard<std::mutex> g(m);
        return &slot[write];
    }
    void publish() {
        std::lock_guard<std::mutex> g(m);
        ready = write;
        fresh = true;
        for (int i = 1; i <= kSlots; ++i) {
            const int c = (ready + i) % kSlots;
            if (c != ready && c != in_use) { write = c; break; }
        }
    }
};

GpuView::GpuView() : impl_(new Impl) { cudaStreamCreateWithFlags(&impl_->stream, cudaStreamNonBlocking); }

GpuView::~GpuView() {
    for (auto& s : impl_->slot)
        if (s.host) cudaFreeHost(s.host);
    if (impl_->stream) cudaStreamDestroy(impl_->stream);
}

void GpuView::releaseGl() { impl_->tex_w = impl_->tex_h = 0; }

void GpuView::clear() {
    std::lock_guard<std::mutex> g(impl_->m);
    impl_->ready = -1;
    impl_->fresh = false;
}

bool GpuView::stage(const void* dev_bgr, int w, int h, size_t pitch, int max_w) {
    if (!dev_bgr || w <= 0 || h <= 0) return false;
    // The largest whole factor that keeps the picture at least `max_w` wide
    // (never blurrier than the screen draws it), and never over 2048 wide.
    int factor = std::max(1, w / std::max(1, max_w));
    while (w / factor > 2048) ++factor;
    const int ow = w / factor, oh = h / factor;
    Slot& s = *impl_->begin();
    const size_t op = size_t(ow) * 4;
    if (!impl_->reserve(s, op * oh)) return false;
    const dim3 blk(32, 8), grd((ow + 31) / 32, (oh + 7) / 8);
    downscaleBgr<<<grd, blk, 0, impl_->stream>>>(static_cast<const uint8_t*>(dev_bgr), pitch, s.dev, op, ow, oh,
                                                 factor);
    if (cudaGetLastError() != cudaSuccess || cudaStreamSynchronize(impl_->stream) != cudaSuccess) return false;
    s.pitch = op;
    s.info = StagedInfo{ow, oh, w, h, 0, 0};
    impl_->publish();
    return true;
}

bool GpuView::stageCrop(const void* dev_bgr, int w, int h, size_t pitch, int cx, int cy, int size) {
    if (!dev_bgr || w <= 0 || h <= 0) return false;
    size = std::min({size, w, h});
    const int x0 = std::clamp(cx - size / 2, 0, w - size), y0 = std::clamp(cy - size / 2, 0, h - size);
    Slot& s = *impl_->begin();
    const size_t op = size_t(size) * 4;
    if (!impl_->reserve(s, op * size)) return false;
    const uint8_t* src = static_cast<const uint8_t*>(dev_bgr) + size_t(y0) * pitch + size_t(x0) * 3;
    const dim3 blk(32, 8), grd((size + 31) / 32, (size + 7) / 8);
    downscaleBgr<<<grd, blk, 0, impl_->stream>>>(src, pitch, s.dev, op, size, size, 1);
    if (cudaGetLastError() != cudaSuccess || cudaStreamSynchronize(impl_->stream) != cudaSuccess) return false;
    s.pitch = op;
    s.info = StagedInfo{size, size, w, h, x0, y0};
    impl_->publish();
    return true;
}

// No CUDA call here: the picture is already in host-visible memory, finished
// by the worker. Waiting on the GPU from this thread stalled the whole window
// for 14-39 ms a frame whenever the ISP or depth (or another process) kept the
// GPU busy (MEASURED 2026-12-02), instead of only lowering the frame rate.
bool GpuView::upload(unsigned int gl_tex, StagedInfo& info) {
    Impl& I = *impl_;
    int idx;
    {
        std::lock_guard<std::mutex> g(I.m);
        if (!I.fresh || I.ready < 0) return false;
        idx = I.ready;
        I.in_use = idx;
        I.fresh = false;
    }
    const Slot& s = I.slot[idx];
    info = s.info;
    const int w = s.info.w, h = s.info.h;
    glBindTexture(GL_TEXTURE_2D, gl_tex);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    if (I.tex_w != w || I.tex_h != h) {
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_BGRA, GL_UNSIGNED_BYTE, s.host);
        I.tex_w = w;
        I.tex_h = h;
    } else {
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, h, GL_BGRA, GL_UNSIGNED_BYTE, s.host);
    }
    {
        std::lock_guard<std::mutex> g(I.m);   // GL has copied the client memory by now
        I.in_use = -1;
    }
    return true;
}

} // namespace gui
