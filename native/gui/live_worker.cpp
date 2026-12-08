// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 CoAsia Nexell Co., Ltd.
#include "live_worker.hpp"

#include <opencv2/imgproc.hpp>

#include <algorithm>
#include <cmath>
#include <vector>

#include "nexell/swisp/cuda.hpp"

namespace sw = nexell::swisp;

namespace gui {

namespace {
// Widest picture staged for the screen (cndcam_viewer's bound); narrower when
// the window draws it narrower (setShowWidth).
constexpr int kMaxShown = 2048, kMinShown = 320;
}

void LiveWorker::start(const st::LiveOptions& o, LogFn log) {
    stop();
    log_ = std::move(log);
    quit_ = false;
    ready_ = false;
    running_ = true;
    raw_ = !o.raw_dir.empty();
    raw_frames_ = 0;
    {
        std::lock_guard<std::mutex> g(m_);
        tasks_.clear();
        snap_ = LiveSnapshot();
        overrides_ = o.overrides;
    }
    th_ = std::thread([this, o] { loop(o); });
}

void LiveWorker::stop() {
    quit_ = true;
    if (th_.joinable()) th_.join();
    running_ = false;
    ready_ = false;
    compare_on_ = false;
}

void LiveWorker::post(Task t) {
    std::lock_guard<std::mutex> g(m_);
    tasks_.push_back(std::move(t));
}

void LiveWorker::setCompare(bool on, const std::string& overrides) {
    std::lock_guard<std::mutex> g(m_);
    compare_path_ = on ? overrides : std::string();
    compare_on_ = on;
    compare_dirty_ = true;
}

bool LiveWorker::snapshot(LiveSnapshot& out, uint64_t have_seq) {
    std::lock_guard<std::mutex> g(m_);
    if (snap_.seq == have_seq) return false;
    out = snap_;   // cv::Mat shares; the worker allocates new ones per frame
    return true;
}

void LiveWorker::loop(st::LiveOptions o) {
    st::LivePipe pipe;
    std::string err;
    if (!pipe.open(o, err)) {
        log_("[live] open failed: " + err);
        running_ = false;
        return;
    }
    width_ = pipe.width();
    height_ = pipe.height();
    raw_frames_ = pipe.rawFrames();
    depth_on_ = pipe.depthOn();
    if (o.depth && !pipe.depthOn()) log_("[live] depth open failed: " + pipe.depthError());
    if (pipe.depthOn()) {
        depth_w_ = pipe.depth().width();
        depth_h_ = pipe.depth().height();
        double lo_m, hi_m;
        st::depthRangeFor(pipe.depth().baseline(), lo_m, hi_m);
        lo_m_ = lo_m;
        hi_m_ = hi_m;
        ++range_seq_;
        std::lock_guard<std::mutex> g(m_);
        if (roi_.area() == 0 || roi_.x + roi_.width > depth_w_ || roi_.y + roi_.height > depth_h_)
            roi_ = cv::Rect(depth_w_ / 4, depth_h_ / 4, depth_w_ / 2, depth_h_ / 2);
    }
    log_(std::string(pipe.rawOn() ? "[live] RAW playback " + o.raw_dir + " (" + std::to_string(pipe.rawFrames()) +
                                        " frames, no 3A)  " : "[live] started ") + std::to_string(pipe.width()) + "x" + std::to_string(pipe.height()) + " mode " +
         std::to_string(pipe.mode()) + (pipe.depthOn() ? " + depth " + std::to_string(depth_w_) + "x" +
                                                       std::to_string(depth_h_) + " (" +
                                                       (pipe.depth().engineFile().empty() ? o.depth_opt.backend
                                                        : pipe.depth().engineFile().substr(pipe.depth().engineFile().rfind('/') + 1)) + ")"
                                                 : std::string()) +
         (o.overrides.empty() ? "  (shipped defaults)" : "  overrides " + o.overrides));
    ready_ = true;
    std::thread depth_th;
    if (pipe.depthOn()) {
        {
            std::lock_guard<std::mutex> g(sm_);
            for (auto& st : stages_) st = Stage{};
            stage_write_ = stage_read_ = 0;
            depth_run_ = true;
        }
        {
            std::lock_guard<std::mutex> g(m_);
            depth_res_ = DepthResult{};
        }
        depth_th = std::thread([this, &pipe] { depthLoop(pipe); });
    }

    std::unique_ptr<sw::IspSession> cmp;
    auto t_fps = st::Clock::now();
    int n_fps = 0;
    double fps = 0;
    uint64_t seq = 0;
    int fails = 0;
    while (!quit_) {
        Task task;
        bool cmp_dirty = false;
        std::string cmp_path;
        {
            std::lock_guard<std::mutex> g(m_);
            if (!tasks_.empty()) { task = std::move(tasks_.front()); tasks_.pop_front(); }
            // Not while a task runs this turn: the task path `continue`s, and a
            // change taken here was lost (A <-> B left B on its old setting).
            else if (compare_dirty_) { cmp_dirty = true; cmp_path = compare_path_; compare_dirty_ = false; }
        }
        if (task) {
            busy_ = true;
            task(pipe);
            busy_ = false;
            std::lock_guard<std::mutex> g(m_);
            overrides_ = pipe.overrides();
            continue;
        }
        if (cmp_dirty) {
            cmp.reset();
            if (compare_on_) {
                cmp = st::openSession(pipe.width(), pipe.height(), pipe.mode(), cmp_path, nullptr, err);
                if (cmp) cmp->setHostOutput(false);
                if (!cmp) {
                    log_("[live] compare session failed: " + err);
                    compare_on_ = false;
                } else {
                    log_("[live] compare B: " + (cmp_path.empty() ? std::string("shipped defaults") : cmp_path));
                }
            }
        }

        // No host copies: depth takes the device pair (as cndcam_viewer). At
        // 4000x3000 two full host copies a frame cost the ISP its memory bandwidth.
        const bool grab_full = want_full_.exchange(false);
        pipe.isp()->setHostOutput(grab_full);
        // A | B on screen: the full copy is B's left beside A's left.
        const bool full_ab = grab_full && cmp && second_ == 2;
        if (cmp) cmp->setHostOutput(full_ab);
        sw::Frame out, out_b;
        err.clear();
        if (!pipe.step(out, err, cmp.get(), cmp ? &out_b : nullptr)) {
            if (++fails % 5 == 1) log_("[live] " + err);
            continue;
        }
        if (!err.empty()) log_("[live] " + err);
        fails = 0;
        ++n_fps;
        if (st::msSince(t_fps) > 500) {
            fps = n_fps * 1000.0 / st::msSince(t_fps);
            n_fps = 0;
            t_fps = st::Clock::now();
        }

        // To the screen, device to device, before the next process() reuses
        // the output ring.
        namespace swc = nexell::swisp::cuda;
        const sw::Buffer& A = out.image[0];
        const int sec = second_;
        const sw::Buffer* B2 = sec == 1 ? &out.image[1] : sec == 2 && cmp ? &out_b.image[0] : nullptr;
        const int shown = std::clamp(int(show_w_), kMinShown, kMaxShown);
        top_[0].stage(swc::pointer(A), A.width, A.height, A.pitch, shown);
        if (B2) top_[1].stage(swc::pointer(*B2), B2->width, B2->height, B2->pitch, shown);
        if (mag_on_) {
            crop_[0].stageCrop(swc::pointer(A), A.width, A.height, A.pitch, mag_x_, mag_y_, kCrop);
            if (B2) crop_[1].stageCrop(swc::pointer(*B2), B2->width, B2->height, B2->pitch, mag_x_, mag_y_, kCrop);
        }

        if (grab_full && !out.host_image[0].empty() && (!full_ab || !out_b.host_image[0].empty())) {
            cv::Mat l = st::hostMat(out.host_image[0]).clone();
            cv::Mat r = st::hostMat(full_ab ? out_b.host_image[0] : out.host_image[1]).clone();
            std::lock_guard<std::mutex> g(m_);
            full_[0] = l;
            full_[1] = r;
            full_ab_ = full_ab;
            full_gen_ = gen_;
            full_ready_ = true;
        } else if (grab_full) {
            want_full_ = true;   // try the next frame
        }

        LiveSnapshot s;
        LiveStats& k = s.stats;
        k.fps = fps;
        for (int e = 0; e < 2; ++e) {
            k.exposure_us[e] = out.sensor[e].exposure_us;
            k.gain[e] = out.sensor[e].gain;
        }
        k.ae_state = out.ae.state;
        k.ae_err = out.ae.error_stops;
        k.ae_limit = out.ae.at_limit;
        k.cct = out.awb.cct;
        k.raw_frame = pipe.rawOn() ? pipe.rawFrame() : -1;

        // Rectify here, on the device, while the ISP output is still this
        // frame's; depth runs on its own thread. A frame is skipped for depth
        // when both slots are taken (depth is the slower one).
        if (depth_th.joinable() && depth_view_) {
            int slot = -1;
            {
                std::lock_guard<std::mutex> g(sm_);
                if (!stages_[stage_write_].full) slot = stage_write_;
            }
            const sw::Buffer& L = out.image[0];
            const sw::Buffer& R = out.image[1];
            if (slot >= 0 && pipe.depth().rectify(swc::pointer(L), swc::pointer(R), L.width, L.height, L.pitch,
                                                  stages_[slot].rect)) {
                {
                    std::lock_guard<std::mutex> g(sm_);
                    stages_[slot].full = true;
                    stage_write_ ^= 1;
                }
                scv_.notify_one();
            }
        }
        s.seq = ++seq;
        if (notify_) notify_();
        std::lock_guard<std::mutex> g(m_);
        const DepthResult& d = depth_res_;
        s.depth16 = d.depth16;
        s.depth_color = d.depth_color;
        s.rect_left = d.rect_left;
        s.depth_scale = d.depth_scale;
        k.depth_ms = d.depth_ms;
        k.depth_fps = d.depth_fps;
        k.fill_pct = d.fill_pct;
        k.median_m = d.median_m;
        k.mean_m = d.mean_m;
        k.spatial_mm = d.spatial_mm;
        snap_ = std::move(s);
    }
    if (depth_th.joinable()) {
        {
            std::lock_guard<std::mutex> g(sm_);
            depth_run_ = false;
        }
        scv_.notify_all();
        depth_th.join();
        for (auto& st : stages_) st = Stage{};
    }
    cmp.reset();
    pipe.close();
    for (auto& v : top_) v.clear();
    for (auto& v : crop_) v.clear();
    log_("[live] stopped");
    running_ = false;
    ready_ = false;
}

void LiveWorker::depthLoop(st::LivePipe& pipe) {
    auto t_win = st::Clock::now();
    int n_win = 0;
    double depth_fps = 0;
    for (;;) {
        int slot;
        {
            std::unique_lock<std::mutex> g(sm_);
            scv_.wait(g, [this] { return !depth_run_ || stages_[stage_read_].full; });
            if (!depth_run_) break;
            slot = stage_read_;
        }
        const auto t0 = st::Clock::now();
        cv::Mat d16, rectl;
        const bool ok = pipe.depth().depth(stages_[slot].rect, d16, &rectl);   // copies to host
        const double ms = st::msSince(t0);
        {
            std::lock_guard<std::mutex> g(sm_);
            stages_[slot].rect = cndcam::RectifiedFrame{};   // gives the rectifier its slot back
            stages_[slot].full = false;
            stage_read_ ^= 1;
        }
        if (!ok) continue;
        ++n_win;
        if (st::msSince(t_win) > 1000) {
            depth_fps = n_win * 1000.0 / st::msSince(t_win);
            n_win = 0;
            t_win = st::Clock::now();
        }
        DepthResult r;
        r.depth16 = d16;
        r.depth_scale = pipe.depth().depthScale();
        r.depth_ms = ms;
        r.depth_fps = depth_fps;
        {   // display copies, here rather than on the GL thread
            const int f = std::max(1, (d16.cols + kDepthShown - 1) / kDepthShown);
            const cv::Size sz(d16.cols / f, d16.rows / f);
            cv::Mat small16;
            if (f > 1) cv::resize(d16, small16, sz, 0, 0, cv::INTER_NEAREST);
            else small16 = d16;
            cv::cvtColor(st::colorizeDepth(small16, r.depth_scale, lo_m_, hi_m_), r.depth_color, cv::COLOR_BGR2BGRA);
            if (!rectl.empty()) {
                cv::Mat small;
                if (f > 1) cv::resize(rectl, small, sz, 0, 0, cv::INTER_AREA);
                else small = rectl;
                cv::cvtColor(small, r.rect_left, cv::COLOR_BGR2BGRA);
            }
        }
        const cv::Rect roi_r = roi() & cv::Rect(0, 0, d16.cols, d16.rows);
        if (roi_r.area() > 0) {
            const cv::Mat c = d16(roi_r);
            std::vector<float> v;
            v.reserve(static_cast<size_t>(roi_r.area()));
            for (int y = 0; y < c.rows; ++y) {
                const uint16_t* row = c.ptr<uint16_t>(y);
                for (int x = 0; x < c.cols; ++x)
                    if (row[x]) v.push_back(static_cast<float>(row[x] * r.depth_scale));
            }
            r.fill_pct = 100.0 * v.size() / roi_r.area();
            if (!v.empty()) {
                double sum = 0, sq = 0;
                for (float z : v) { sum += z; sq += double(z) * z; }
                r.mean_m = sum / v.size();
                r.spatial_mm = 1000.0 * std::sqrt(std::max(0.0, sq / v.size() - r.mean_m * r.mean_m));
                std::nth_element(v.begin(), v.begin() + v.size() / 2, v.end());
                r.median_m = v[v.size() / 2];
            }
        }
        std::lock_guard<std::mutex> g(m_);
        depth_res_ = std::move(r);
    }
}

} // namespace gui
