// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 CoAsia Nexell Co., Ltd.
#pragma once
// live_pipe.hpp - the cameras through the SW ISP with its 3A loops on, plus the
// optional depth stage and the RAW scene capture. The CLI's `live`/`capture`
// and the GUI's worker thread both drive one of these.

#include "common.hpp"
#include "depth_stage.hpp"
#include "v4l2_stereo.hpp"

#include "nexell/swisp/session.hpp"

#include <array>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace st {

struct LiveOptions {
    std::string left = "/dev/video101";    // as cndcam_viewer: s5k3lu 9-0012 is the left eye
    std::string right = "/dev/video100";
    int mode = 3;
    int fps = 30;
    std::string overrides;   // "" = shipped defaults
    // RAW playback instead of the cameras: a captured scene folder (meta.json +
    // L_/R_ 16-bit PNG). Mode and size come from its meta.json, the sensor
    // state of each frame too, and no 3A runs -- the sweep's RAW simulation.
    std::string raw_dir;
    int raw_frame = 0;       // -1 = cycle through all frames
    bool depth = false;
    DepthOptions depth_opt;
};

// Exposure and gain held by hand instead of the AE loop (C plan re-capture,
// 2026-11-26): the loop is switched off and the values are written to both
// sensors directly. White balance keeps running.
struct ManualExposure {
    bool on = false;
    int exposure_us = 0;
    int gain = 0;            // driver units, 100 = 1x
};

// What a capture records beside the frames (meta.json).
struct CaptureInfo {
    double lux_meter = -1;   // the light meter on the chart, < 0 = not given
    std::string plan;        // the capture plan file the values came from
    // The module serial (EEPROM) the caller read when the camera was powered on --
    // never read here: a read is 1.5-2 s of I2C next to the stream (MEASURED 2026-11-27).
    std::string module;
};

// The module serial in the camera's calibration EEPROM header (0x18), "BLANK"
// for an erased part, "" when no node (driver not loaded). eye 0 = left (0x11).
std::string eepromSerial(int eye);

class LivePipe {
public:
    ~LivePipe() { close(); }
    // Cameras + session. A depth stage that does not open is not fatal: the
    // reason is in depthError() and depthOn() stays false.
    bool open(const LiveOptions& o, std::string& err);
    void close();
    bool isOpen() const { return isp_ != nullptr; }

    // Reopen the session over another overrides file ("" = shipped defaults).
    bool reopen(const std::string& overrides, std::string& err);
    // readIspConfig() over the config in force, then setConfig().
    bool applyConfig(const std::string& path, std::string& adjusted, std::string& err);

    // One stereo pair through the session. `extra` (optional, opened without
    // sensors) gets the same RAW and sensor state -- the RAW simulation's view
    // of another setting, for side-by-side comparison.
    bool step(nexell::swisp::Frame& out, std::string& err, nexell::swisp::IspSession* extra = nullptr,
              nexell::swisp::Frame* extra_out = nullptr, int timeout_ms = 2000);

    // Lock AE/AWB, let it take, save n RAW pairs (16-bit PNG, VI layout) +
    // meta.json + preview_L/R.jpg into dir, unlock.
    bool capture(const std::string& dir, int n, const std::string& kind,
                 const std::function<void(int, int)>& progress, std::string& err,
                 const CaptureInfo& info = CaptureInfo());

    // Hold exposure/gain (m.on) or hand them back to the AE loop. Waits a few
    // frames and reads the controls back: false (err says why) when a sensor
    // did not take the value. Kept across reopen().
    bool setManual(const ManualExposure& m, std::string& err);
    const ManualExposure& manual() const { return manual_; }

    nexell::swisp::IspSession* isp() { return isp_.get(); }
    DepthStage& depth() { return depth_; }
    bool depthOn() const { return depth_on_; }
    const std::string& depthError() const { return depth_err_; }
    const std::string& overrides() const { return overrides_; }
    int mode() const { return opt_.mode; }
    int width() const { return raw_on_ ? raw_w_ : cap_.width(); }
    int height() const { return raw_on_ ? raw_h_ : cap_.height(); }

    // RAW playback
    bool rawOn() const { return raw_on_; }
    int rawFrames() const { return static_cast<int>(raw_frames_.size()); }
    int rawFrame() const { return raw_i_; }               // the frame last processed
    void setRawFrame(int i) { raw_sel_ = i; }             // -1 = cycle

private:
    nexell::swisp::RawFrame frameOf(const Pair& p);
    bool openRawDir(const std::string& dir, std::string& err);
    bool stepRaw(nexell::swisp::Frame& out, std::string& err, nexell::swisp::IspSession* extra,
                 nexell::swisp::Frame* extra_out);

    struct RawRec {
        std::string file[2];
        nexell::swisp::SensorState s[2];
    };
    bool raw_on_ = false;
    int raw_w_ = 0, raw_h_ = 0;
    std::string raw_dir_;
    std::vector<RawRec> raw_frames_;
    std::map<int, std::array<cv::Mat, 2>> raw_cache_;
    int raw_sel_ = 0, raw_i_ = 0, raw_next_ = 0;
    Clock::time_point raw_t_ = Clock::now();

    LiveOptions opt_;
    StereoCapture cap_;
    std::unique_ptr<V4l2Sensors> sensors_;
    std::unique_ptr<nexell::swisp::IspSession> isp_;
    DepthStage depth_;
    bool depth_on_ = false;
    std::string depth_err_;
    std::string overrides_;
    bool dmabuf_ok_ = true;
    ManualExposure manual_;
    bool applyManual(std::string& err);
    bool rawLevels(double lv[2], std::string& err);

};

} // namespace st
