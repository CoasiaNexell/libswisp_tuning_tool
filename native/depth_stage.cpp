// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 CoAsia Nexell Co., Ltd.
#include "depth_stage.hpp"

#include "cndcam/calc_depth_factory.hpp"
#include "cndcam/calib_store.hpp"
#include "cndcam/rectify.hpp"
#include "cndcam/rectify_params.hpp"
#include "cndcam/stereo_params.hpp"
#include "cndcam/stereo_pipeline.hpp"

#include <opencv2/imgproc.hpp>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <iostream>

namespace st {

struct DepthStage::Impl {
    cndcam::StereoCalibration cal;
    cndcam::StereoRectifyParams rp;
    cndcam::StereoParams sp;
    // Rectifier + engine as cndcam_viewer runs them: rectify on the device,
    // depth on another thread.
    std::unique_ptr<cndcam::StereoPipeline> pipe;
    double depth_scale = 0.001;
    std::string engine_file;
};

namespace {
// The engine cndcam_viewer picks (apps/presets/cndcam_config.yaml, depth_engines):
// by the calibration's baseline and the rectified size. 1920x1440 takes the
// 960x540 engine there (letterboxed), as of 2026-12-02.
std::string autoEngine(const std::string& dir, double baseline_m, int w, int h) {
    const int bl = baseline_m > 0 && baseline_m < 0.040 ? 20 : 60;
    std::string size;
    if (w >= 2000) size = "960x720_large";
    else if (w >= 1920) size = "960x540_large";
    else size = "640x480_small";
    (void)h;
    return dir + "/nsdnet_baseline" + std::to_string(bl) + "_" + size + "_base2_fp16_v1.0.engine";
}
} // namespace

DepthStage::DepthStage() : impl_(std::make_unique<Impl>()) {}
DepthStage::~DepthStage() { if (impl_->pipe) impl_->pipe->close(); }

bool DepthStage::isOpen() const { return impl_->pipe && impl_->pipe->isOpen(); }
double DepthStage::depthScale() const { return impl_->depth_scale; }
int DepthStage::width() const { return impl_->sp.width; }
int DepthStage::height() const { return impl_->sp.height; }
double DepthStage::fx() const { return impl_->sp.left_intrinsics.fx; }
double DepthStage::baseline() const { return impl_->sp.baseline_m; }
const std::string& DepthStage::engineFile() const { return impl_->engine_file; }

bool DepthStage::open(const DepthOptions& o, int sensor_mode, int width, int height,
                      std::string& err) {
    Impl& m = *impl_;
    std::string why;
    if (o.calib.empty() || o.calib == "eeprom") {
        cndcam::GmslEepromStore store;
        std::string text;
        if (!store.open(cndcam::CameraSide::Left, why) || !store.readDocument(text, m.cal, why)) {
            err = "no calibration in the left module's EEPROM: " + why + " (give --calib <file>)";
            return false;
        }
    } else if (!cndcam::loadStereoCalibrationYaml(o.calib, m.cal, &why)) {
        err = "calibration " + o.calib + ": " + why;
        return false;
    }
    // The pictures are the sensor's window, unscaled: match it as read size,
    // then (when two modes share that size) also as output size.
    cndcam::CalibrationModeQuery q;
    q.sensor_mode = sensor_mode;
    q.read_w = width;
    q.read_h = height;
    int idx = cndcam::findCalibrationMode(m.cal, q);
    if (idx == cndcam::kAmbiguousCalibrationMode) {
        q.out_w = width;
        q.out_h = height;
        idx = cndcam::findCalibrationMode(m.cal, q);
    }
    if (idx < 0 && sensor_mode >= 0) {   // files that predate the sensor_mode field
        q.sensor_mode = -1;
        idx = cndcam::findCalibrationMode(m.cal, q);
    }
    if (idx < 0 || !cndcam::expandCalibrationMode(m.cal, static_cast<size_t>(idx), m.rp)) {
        err = "calibration has no mode for " + std::to_string(width) + "x" + std::to_string(height) +
              " (mode " + std::to_string(sensor_mode) + "): " + cndcam::describeCalibrationModes(m.cal);
        return false;
    }
    m.sp.width = m.rp.outputWidth();
    m.sp.height = m.rp.outputHeight();
    m.sp.baseline_m = m.rp.baseline_m;
    m.sp.downscale = 1.0;
    m.sp.left_intrinsics.fx = m.rp.P1[0] > 0 ? m.rp.P1[0] : m.rp.left.fx;
    m.sp.left_intrinsics.fy = m.rp.P1[5] > 0 ? m.rp.P1[5] : m.rp.left.fy;
    m.sp.left_intrinsics.cx = m.rp.P1[2] > 0 ? m.rp.P1[2] : m.rp.left.cx;
    m.sp.left_intrinsics.cy = m.rp.P1[6] > 0 ? m.rp.P1[6] : m.rp.left.cy;
    m.engine_file = o.engine;
    if (o.backend == "nsdnet" && (o.engine.empty() || o.engine == "auto") && !o.engines.empty()) {
        // cndcam_viewer's rule (apps/session/cns_session.cpp): the nearest baseline group
        // within 15 mm, then the line for this rectified size exactly; nothing in its place.
        const double mm = m.sp.baseline_m * 1000.0;
        double best_d = 15.0, group = -1;
        for (const auto& e : o.engines)
            if (std::fabs(e.baseline_mm - mm) <= best_d) { best_d = std::fabs(e.baseline_mm - mm); group = e.baseline_mm; }
        const EngineEntry* hit = nullptr;
        for (const auto& e : o.engines)
            if (e.baseline_mm == group && e.width == m.sp.width && e.height == m.sp.height) hit = &e;
        char b[64];
        std::snprintf(b, sizeof b, "%dx%d at a %.1f mm baseline", m.sp.width, m.sp.height, mm);
        if (!hit) {
            err = std::string("no NSDNet engine for ") + b + " in " + o.engines_from +
                  (group < 0 ? " (no group within 15 mm)" : "") + "; add one there";
            return false;
        }
        if (FILE* f = std::fopen(hit->file.c_str(), "rb")) std::fclose(f);
        else {
            err = "the engine " + o.engines_from + " names for " + b + " is not there: " + hit->file;
            return false;
        }
        m.engine_file = hit->file;
    } else if (o.backend == "nsdnet" && (o.engine.empty() || o.engine == "auto")) {
        const std::string dir = o.models_dir.empty() ? std::string(std::getenv("HOME") ? std::getenv("HOME") : "") +
                                                            "/libcndcam/resource/models"
                                                      : o.models_dir;
        m.engine_file = autoEngine(dir, m.sp.baseline_m, m.sp.width, m.sp.height);
        if (FILE* f = std::fopen(m.engine_file.c_str(), "rb")) std::fclose(f);
        else {
            err = "no engine for baseline " + std::to_string(m.sp.baseline_m) + " m, " + std::to_string(m.sp.width) +
                  "x" + std::to_string(m.sp.height) + ": " + m.engine_file;
            return false;
        }
    }
    m.sp.model_path = m.engine_file;
    if (o.backend == "nsdnet") {
        // As cndcam_viewer (apps/session/cns_session.cpp) and tutorial_stereo: RGB input
        // normalized as (pixel/255 - mean) / std with ImageNet values (user decision, 2026-12-02).
        const double mean[] = {0.485, 0.456, 0.406}, sd[] = {0.229, 0.224, 0.225};
        m.sp.model_mean_std_en = true;
        m.sp.model_input_rgb = true;
        for (int c = 0; c < 3; ++c) { m.sp.model_mean[c] = mean[c]; m.sp.model_std[c] = sd[c]; }
    }
    auto engine = cndcam::createCalcDepth(o.backend);
    if (!engine) {
        err = "no depth backend '" + o.backend + "'";
        return false;
    }
    m.pipe = std::make_unique<cndcam::StereoPipeline>();
    const cndcam::Status s = m.pipe->openWithStatus(m.rp, m.sp, std::move(engine));
    if (!s.ok()) {
        err = "depth '" + o.backend + "' did not open: " + s.toString();
        m.pipe.reset();
        return false;
    }
    std::cerr << "[depth] " << o.backend << " " << m.sp.width << "x" << m.sp.height
              << " fx=" << m.sp.left_intrinsics.fx << " B=" << m.sp.baseline_m << " m (calib mode "
              << idx << ") engine " << m.engine_file << "\n";
    return true;
}

namespace {
bool finish(const cndcam::Frame& f, double& scale, cv::Mat& depth, cv::Mat* rect_left) {
    cv::Mat d;
    if (!cndcam::StereoPipeline::copyDepthToHost(f, d) || d.empty()) return false;
    scale = f.intrinsics.depth_scale > 0 ? f.intrinsics.depth_scale : 0.001;
    if (d.type() == CV_32F) {
        d.convertTo(depth, CV_16U, 1.0 / 0.001);
        scale = 0.001;
    } else {
        depth = d;
    }
    if (rect_left && !cndcam::StereoPipeline::copyColorToHost(f, *rect_left)) rect_left->release();
    return true;
}
} // namespace

bool DepthStage::rectify(const void* dev_left, const void* dev_right, int width, int height, size_t pitch,
                         cndcam::RectifiedFrame& out) {
    if (!isOpen()) return false;
    cndcam::StereoFrame sf;
    for (auto* b : {&sf.cuda_left, &sf.cuda_right}) {
        b->width = width;
        b->height = height;
        b->stride = static_cast<int>(pitch);
        b->format = cndcam::PixelFormat::BGR8;
    }
    sf.cuda_left.data = dev_left;
    sf.cuda_right.data = dev_right;
    return impl_->pipe->rectifyStage(sf, out);
}

bool DepthStage::depth(const cndcam::RectifiedFrame& in, cv::Mat& depth, cv::Mat* rect_left) {
    if (!isOpen() || in.empty()) return false;
    cndcam::Frame f;
    if (!impl_->pipe->depthStage(in, f)) return false;
    return finish(f, impl_->depth_scale, depth, rect_left);
}

bool DepthStage::run(const cv::Mat& left, const cv::Mat& right, cv::Mat& depth, cv::Mat* rect_left) {
    if (!isOpen()) return false;
    auto wrap = [](const cv::Mat& a) {
        cndcam::ImageBuffer b;
        b.data = a.data;
        b.width = a.cols;
        b.height = a.rows;
        b.stride = static_cast<int>(a.step);
        b.format = cndcam::PixelFormat::BGR8;
        return b;
    };
    cndcam::RectifiedFrame r;
    if (!impl_->pipe->rectifyStage(wrap(left), wrap(right), r)) return false;
    cndcam::Frame f;
    if (!impl_->pipe->depthStage(r, f)) return false;
    return finish(f, impl_->depth_scale, depth, rect_left);
}

} // namespace st
