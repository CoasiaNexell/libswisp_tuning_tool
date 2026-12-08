// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 CoAsia Nexell Co., Ltd.
#pragma once
// live_worker.hpp - the cameras on a thread of their own. The GUI thread only
// reads the latest pictures and numbers (snapshot) and hands work over as
// closures that run between frames on this thread.

#include "../live_pipe.hpp"
#include "gpu_view.hpp"

#include <opencv2/core.hpp>

#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

namespace gui {

struct LiveStats {
    double fps = 0;
    int exposure_us[2] = {0, 0};
    int gain[2] = {0, 0};
    int ae_state = 0;
    double ae_err = 0;
    bool ae_limit = false;
    double cct = 0;
    double depth_ms = 0;
    double depth_fps = 0;     // depth results per second (its own thread)
    // Depth ROI, this frame (depth on only).
    double fill_pct = -1;
    double median_m = -1;
    double mean_m = -1;
    double spatial_mm = -1;   // std of the ROI's valid depths (a tilted board adds to it)
    int raw_frame = -1;       // RAW playback: the frame on screen
};

// The pictures go to the screen through GpuView (device -> GL); only the
// small depth planes come through the snapshot.
struct LiveSnapshot {
    uint64_t seq = 0;
    cv::Mat depth16;          // CV_16U, full size (hover readout, ROI)
    // For the screen only: BGRA, reduced by a whole factor to at most
    // kDepthShown wide (the GL thread copying two full 1920x1440 BGR planes took
    // it 20+ ms a depth result under GPU load). Their source size is depth16's.
    cv::Mat depth_color;
    cv::Mat rect_left;        // rectified left (what the depth ROI is on)
    double depth_scale = 0;
    LiveStats stats;
};

class LiveWorker {
public:
    using Task = std::function<void(st::LivePipe&)>;
    using LogFn = std::function<void(const std::string&)>;

    ~LiveWorker() { stop(); }
    void start(const st::LiveOptions& o, LogFn log);
    // Called (from the worker's threads) when a new picture or depth result is
    // staged: the GUI sleeps until then, as cndcam_viewer's notifyFrame().
    void setNotify(std::function<void()> f) { notify_ = std::move(f); }
    void stop();
    bool running() const { return running_; }
    bool ready() const { return ready_; }
    bool busy() const { return busy_; }        // a task (capture) in progress
    // Settings generation: queued after a settings change (reopen, setConfig,
    // compare), so frames processed from then on carry `g` (takeFull).
    void markGen(uint64_t g) { post([this, g](st::LivePipe&) { gen_ = g; }); }

    // RAW playback (LiveOptions::raw_dir) instead of the cameras.
    bool raw() const { return raw_; }
    int rawFrames() const { return raw_frames_; }
    void setRawFrame(int i) { post([i](st::LivePipe& p) { p.setRawFrame(i); }); }

    // Runs on the worker thread between frames.
    void post(Task t);

    // Session B for the compare view (opened without sensors, like the RAW
    // simulation). "" closes it. -1 = none, else the path in force.
    void setCompare(bool on, const std::string& overrides);
    bool compareOn() const { return compare_on_; }

    void setDepthView(bool on) { depth_view_ = on; }
    // What the right-hand top picture is: 0 none, 1 the right eye (A), 2 the
    // left eye through session B.
    void setSecond(int which) { second_ = which; }
    // Magnifier: a full-resolution square around (x, y) of the top pictures.
    void setMagnifier(bool on, int x, int y) { mag_on_ = on; mag_x_ = x; mag_y_ = y; }
    static constexpr int kCrop = 320;
    static constexpr int kDepthShown = 1024;
    // Widest the top pictures are drawn, in screen pixels: they are staged no
    // larger (a whole-factor reduction), so the GL thread copies only what shows.
    void setShowWidth(int w) { show_w_ = w; }

    // One full-resolution host copy of the next pair (the resolution-chart
    // ROI preview runs the wedge search on it). takeFull() hands it over once.
    void requestFull() { want_full_ = true; }
    // `ab` true: the pair is A's left and B's left (compare view showing A | B),
    // not A's left and right.
    // `gen`: the settings generation (markGen) the pair was processed under.
    bool takeFull(cv::Mat& left, cv::Mat& right, bool* ab = nullptr, uint64_t* gen = nullptr) {
        std::lock_guard<std::mutex> g(m_);
        if (!full_ready_) return false;
        left = full_[0];
        right = full_[1];
        if (ab) *ab = full_ab_;
        if (gen) *gen = full_gen_;
        full_ready_ = false;
        return true;
    }

    // GL thread: the staged pictures.
    GpuView& top(int i) { return top_[i]; }
    GpuView& crop(int i) { return crop_[i]; }
    void setRoi(const cv::Rect& r) { std::lock_guard<std::mutex> g(m_); roi_ = r; }
    cv::Rect roi() const { std::lock_guard<std::mutex> g(m_); return roi_; }
    void setDepthRange(double lo, double hi) { lo_m_ = lo; hi_m_ = hi; }
    // Set by the worker from the calibration's baseline when depth opens (as cndcam_viewer);
    // range_seq() changes each time so the GUI can pull the new values into its slider.
    double depthLo() const { return lo_m_; }
    double depthHi() const { return hi_m_; }
    int rangeSeq() const { return range_seq_; }

    // Copies out when there is something newer than `have_seq`.
    bool snapshot(LiveSnapshot& out, uint64_t have_seq);

    int width() const { return width_; }
    int height() const { return height_; }
    bool depthOn() const { return depth_on_; }
    int depthWidth() const { return depth_w_; }
    int depthHeight() const { return depth_h_; }
    std::string overrides() const { std::lock_guard<std::mutex> g(m_); return overrides_; }

private:
    void loop(st::LiveOptions o);

    LogFn log_;
    std::function<void()> notify_;
    std::thread th_;
    std::atomic<bool> quit_{false}, running_{false}, ready_{false}, busy_{false};
    std::atomic<bool> depth_view_{true}, compare_on_{false};
    std::atomic<double> lo_m_{st::kDepthLoM}, hi_m_{st::kDepthHiM};
    std::atomic<int> range_seq_{0};
    std::atomic<int> width_{0}, height_{0}, depth_w_{0}, depth_h_{0};
    std::atomic<bool> depth_on_{false};
    std::atomic<bool> raw_{false};
    std::atomic<int> raw_frames_{0};
    std::atomic<int> second_{1}, mag_x_{0}, mag_y_{0};
    std::atomic<bool> mag_on_{false};
    std::atomic<int> show_w_{2048};
    GpuView top_[2], crop_[2];
    std::atomic<bool> want_full_{false};
    cv::Mat full_[2];      // under m_
    bool full_ready_ = false;
    bool full_ab_ = false;
    uint64_t full_gen_ = 0;
    std::atomic<uint64_t> gen_{0};

    mutable std::mutex m_;
    std::deque<Task> tasks_;
    cv::Rect roi_;
    LiveSnapshot snap_;
    // The depth thread's latest result (under m_), merged into every snapshot.
    struct DepthResult {
        cv::Mat depth16, depth_color, rect_left;
        double depth_scale = 0.001, depth_ms = 0, depth_fps = 0;
        double fill_pct = -1, median_m = -1, mean_m = -1, spatial_mm = -1;
    } depth_res_;
    void depthLoop(st::LivePipe& pipe);
    // Capture -> depth hand-off, as cndcam_viewer (cns_session.cpp): two slots,
    // and a frame whose slot is still taken is not sent to depth.
    struct Stage {
        cndcam::RectifiedFrame rect;
        bool full = false;
    } stages_[2];
    int stage_write_ = 0, stage_read_ = 0;
    bool depth_run_ = false;
    std::mutex sm_;
    std::condition_variable scv_;
    std::string overrides_;
    std::string compare_path_;
    bool compare_dirty_ = false;
};

} // namespace gui
