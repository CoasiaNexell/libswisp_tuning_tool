// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 CoAsia Nexell Co., Ltd.
// swisp_live_bench - per-stage timing of the live path (the GUI's LivePipe loop), no window.
//   swisp_live_bench --mode 0 --fps 28 [--frames 120] [--depth --engine auto|f.engine --models DIR]
// Phases: host output off (what the GUI does with depth off), on, and on + depth.run
// on the host pictures (what the GUI does with depth on).
#include "common.hpp"
#include "live_pipe.hpp"
#include "gui/gpu_view.hpp"
#include "nexell/swisp/cuda.hpp"

#include <cstdio>
#include <cstring>
#include <string>

namespace sw = nexell::swisp;

int main(int argc, char** argv) {
    st::LiveOptions o;
    o.mode = 0;
    o.fps = 28;
    int frames = 120;
    bool depth = false;
    o.depth_opt.models_dir = "/usr/local/lib/cndcam/models";
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        auto next = [&] { return i + 1 < argc ? std::string(argv[++i]) : std::string(); };
        if (a == "--mode") o.mode = std::stoi(next());
        else if (a == "--fps") o.fps = std::stoi(next());
        else if (a == "--frames") frames = std::stoi(next());
        else if (a == "--depth") depth = true;
        else if (a == "--engine") o.depth_opt.engine = next();
        else if (a == "--models") o.depth_opt.models_dir = next();
    }
    o.depth = depth;
    st::LivePipe pipe;
    std::string err;
    if (!pipe.open(o, err)) { std::fprintf(stderr, "open: %s\n", err.c_str()); return 1; }
    if (depth && !pipe.depthOn()) std::fprintf(stderr, "depth: %s\n", pipe.depthError().c_str());
    std::printf("mode %d %dx%d fps %d depth %s\n", o.mode, pipe.width(), pipe.height(), o.fps,
                pipe.depthOn() ? pipe.depth().engineFile().c_str() : "off");

    gui::GpuView view[2];
    auto phase = [&](const char* name, bool host, bool run_depth, bool stage = false) {
        pipe.isp()->setHostOutput(host);
        double step_sum = 0, depth_sum = 0, stage_sum = 0;
        int n = 0;
        // settle
        for (int i = 0; i < 15; ++i) { sw::Frame f; pipe.step(f, err); }
        const auto t0 = st::Clock::now();
        for (int i = 0; i < frames; ++i) {
            sw::Frame out;
            const auto a = st::Clock::now();
            if (!pipe.step(out, err)) { std::fprintf(stderr, "step: %s\n", err.c_str()); continue; }
            step_sum += st::msSince(a);
            if (stage) {   // what live_worker does per frame for the screen
                const auto c = st::Clock::now();
                for (int e = 0; e < 2; ++e)
                    view[e].stage(nexell::swisp::cuda::pointer(out.image[e]), out.image[e].width, out.image[e].height,
                                  out.image[e].pitch, 2048);
                stage_sum += st::msSince(c);
            }
            if (run_depth && !out.host_image[0].empty()) {
                const auto b = st::Clock::now();
                cv::Mat d16, rectl;
                pipe.depth().run(st::hostMat(out.host_image[0]), st::hostMat(out.host_image[1]), d16, &rectl);
                depth_sum += st::msSince(b);
            }
            ++n;
        }
        const double total = st::msSince(t0);
        std::printf("%-30s %5.1f fps   step %5.1f ms   stage %4.1f ms   depth %5.1f ms\n", name, n * 1000.0 / total,
                    n ? step_sum / n : 0, n ? stage_sum / n : 0, n ? depth_sum / n : 0);
    };
    phase("host off (GUI, no depth)", false, false);
    phase("host off + screen stage (GUI)", false, false, true);
    phase("host on", true, false);
    if (pipe.depthOn()) phase("host on + depth + stage (GUI)", true, true, true);
    pipe.close();
    return 0;
}
