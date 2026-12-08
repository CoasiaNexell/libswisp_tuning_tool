// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 CoAsia Nexell Co., Ltd.
#pragma once
// common.hpp - pieces the CLI (main.cpp) and the GUI (gui/) share.

#include "nexell/swisp/session.hpp"
#include "nexell/swisp/version.hpp"

// 0.10 moved the ten filter / shading / toe keys from the profiles' tuning into
// IspConfig (an ABI break); the ISP panel sets them through setConfig().
static_assert(NEXELL_SWISP_VERSION_MAJOR == 0 && NEXELL_SWISP_VERSION_MINOR == 10,
              "libswisp_tuning_tool is written for Nexell SW ISP 0.10");

#include <opencv2/core.hpp>

#include <chrono>
#include <memory>
#include <string>

namespace st {

using Clock = std::chrono::steady_clock;

inline double msSince(Clock::time_point t) {
    return std::chrono::duration<double, std::milli>(Clock::now() - t).count();
}

struct ModeSize { int w, h; };
// S5K3LU sensor modes (s5k3lu_tests order).
ModeSize modeSize(int mode);

// A session over one stereo RAW pair, GRBG 10-bit, opened over `overrides`
// only -- never the machine's /var/lib file, so a sweep and the live view do
// not depend on what someone left there. `sensors` null = no 3A loops (the
// RAW simulation path).
std::unique_ptr<nexell::swisp::IspSession> openSession(int w, int h, int mode, const std::string& overrides,
                                                       nexell::swisp::SensorControl* sensors, std::string& err);

inline cv::Mat hostMat(const nexell::swisp::Buffer& b) {
    return cv::Mat(b.height, b.width, CV_8UC3, b.host, b.pitch);
}

// Depth (CV_16U counts) -> BGR as cndcam_viewer draws it: JET, near blue, far red, 0 black.
// Range as cndcam_viewer colours it once a camera is open (libcndcam apps/common/view_helpers.hpp
// depthDisplayRange): by the calibration's baseline, 20 mm short range, 60 mm long range.
// The constants are the 60 mm range (every module here is CNS100), used until depth knows its baseline.
constexpr double kDepthLoM = 0.19, kDepthHiM = 2.83;
inline void depthRangeFor(double baseline_m, double& lo_m, double& hi_m) {
    const bool short_range = baseline_m > 0 && baseline_m < 0.04;
    lo_m = short_range ? 0.07 : 0.19;
    hi_m = short_range ? 0.94 : 2.83;
}
cv::Mat colorizeDepth(const cv::Mat& d16, double scale, double lo_m, double hi_m);

std::string jsonEsc(const std::string& s);

} // namespace st
