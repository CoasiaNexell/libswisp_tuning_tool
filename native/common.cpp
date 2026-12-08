// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 CoAsia Nexell Co., Ltd.
#include "common.hpp"

#include <opencv2/imgproc.hpp>

#include <algorithm>

namespace sw = nexell::swisp;

namespace st {

ModeSize modeSize(int mode) {
    static const ModeSize t[] = {{4000, 3000}, {2000, 1500}, {1920, 1440}, {1920, 1080},
                                 {1280, 960},  {1280, 720},  {640, 480}};
    return mode >= 0 && mode < 7 ? t[mode] : ModeSize{0, 0};
}

std::unique_ptr<sw::IspSession> openSession(int w, int h, int mode, const std::string& overrides,
                                            sw::SensorControl* sensors, std::string& err) {
    sw::RawParams p;
    p.eyes = sw::Eyes::Stereo;
    p.width = w;
    p.height = h;
    p.pattern = sw::BayerPattern::Grbg;   // BA10
    p.bits = 10;
    p.sensor_mode = mode;
    p.sensors = sensors;
    p.profile.overrides = overrides;
    sw::Status st;
    p.isp = sw::IspSession::defaultConfig(p.profile, &st);
    if (!st.ok()) { err = "profile: " + st.message(); return nullptr; }
    auto s = sw::IspSession::openRaw(p, st);
    if (!s) { err = "openRaw: " + st.message(); return nullptr; }
    s->setHostOutput(true);
    return s;
}

// As cndcam_viewer draws it: JET over [lo_m, hi_m], near blue, far red,
// no depth black.
cv::Mat colorizeDepth(const cv::Mat& d16, double scale, double lo_m, double hi_m) {
    const double s = scale > 0 ? scale : 0.001;
    const double lo = lo_m / s, span = std::max(1.0, (hi_m - lo_m) / s);
    cv::Mat d8, c;
    d16.convertTo(d8, CV_8U, 255.0 / span, -lo * 255.0 / span);
    cv::applyColorMap(d8, c, cv::COLORMAP_JET);
    c.setTo(cv::Scalar(0, 0, 0), d16 == 0);
    return c;
}

std::string jsonEsc(const std::string& s) {
    std::string o;
    for (char c : s) {
        if (c == '"' || c == '\\') o += '\\';
        if (c == '\n') { o += "\\n"; continue; }
        o += c;
    }
    return o;
}

} // namespace st
