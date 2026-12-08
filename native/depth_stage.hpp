// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 CoAsia Nexell Co., Ltd.
#pragma once
// depth_stage.hpp - the ISP's left/right pictures to a depth map, the way
// cndcam_validation_tool does it: the module's calibration (a file, or the
// left module's EEPROM), libcndcam's Rectifier, and a depth engine from
// createCalcDepth() (nsdnet with a TensorRT engine, or sgbm). Full
// resolution, no downscale -- the metrics are defined at that size.

#include <opencv2/core.hpp>

#include <memory>
#include <string>
#include <vector>

namespace st {

// One line of cndcam_viewer's engine table (cndcam_config.yaml
// depth_engines.nsdnet.engines): the engine for a baseline and a rectified size.
struct EngineEntry {
    double baseline_mm = 0;
    int width = 0, height = 0;
    std::string file;
};

struct DepthOptions {
    std::string backend = "nsdnet";   // nsdnet | sgbm
    // .engine, nsdnet only. "auto": from `engines` when it has lines (as
    // cndcam_viewer: the group nearest the calibration's baseline, within 15 mm,
    // and the line for the rectified size exactly), else by baseline and size
    // from models_dir.
    std::string engine = "auto";
    std::vector<EngineEntry> engines;
    std::string models_dir;           // where "auto" looks without a table
    std::string calib = "eeprom";     // calibration YAML, or "eeprom"
    std::string engines_from;         // the file the table came from, for messages
};

} // namespace st
#include "cndcam/stereo_pipeline.hpp"
namespace st {

class DepthStage {
public:
    DepthStage();
    ~DepthStage();
    // For pictures of `width` x `height` read out in `sensor_mode`.
    bool open(const DepthOptions& o, int sensor_mode, int width, int height, std::string& err);
    bool isOpen() const;
    // BGR8 left/right in; depth (CV_16U, units of depthScale() metres, 0 = none)
    // and the rectified left picture out.
    bool run(const cv::Mat& left, const cv::Mat& right, cv::Mat& depth, cv::Mat* rect_left = nullptr);

    // The same in two halves on separate threads, as cndcam_viewer does
    // (StereoPipeline::rectifyStage / depthStage). rectify() takes the ISP's
    // device BGR8 pair and is done with it when it returns; its handle is good
    // for one more rectify() (the rectifier keeps two output slots).
    bool rectify(const void* dev_left, const void* dev_right, int width, int height, size_t pitch,
                 cndcam::RectifiedFrame& out);
    bool depth(const cndcam::RectifiedFrame& in, cv::Mat& depth, cv::Mat* rect_left = nullptr);
    double depthScale() const;
    int width() const;    // Of the depth map.
    int height() const;
    double fx() const;
    double baseline() const;
    const std::string& engineFile() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace st
