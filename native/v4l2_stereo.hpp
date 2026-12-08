// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 CoAsia Nexell Co., Ltd.
#pragma once
// v4l2_stereo.hpp - the two S5K3LU RAW nodes (tegra VI, BA10) as one stereo
// capture, and the nexell::swisp::SensorControl the session's 3A loops drive
// them through.
//
// Exposure and gain are the tegracam controls on the video node; the R/B
// balance and the autogain switch live on the sensor's subdev only (the VI
// copied the control handler before the driver added them), found by the
// sensor name in sysfs.

#include "nexell/swisp/sensor_control.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace st {

constexpr uint32_t kCtrlSensorMode = 0x009a2008;
constexpr uint32_t kCtrlGain = 0x009a2009;
constexpr uint32_t kCtrlExposure = 0x009a200a;
constexpr uint32_t kCtrlFrameRate = 0x009a200b;
constexpr uint32_t kCtrlBypassMode = 0x009a2064;

class Eye {
public:
    ~Eye() { close(); }
    bool open(const std::string& dev, int sensor_mode, int width, int height, int fps,
              std::string& err);
    bool start(std::string& err);
    void stop();
    void close();

    int fd() const { return fd_; }
    int width() const { return width_; }
    int height() const { return height_; }
    size_t pitch() const { return pitch_; }
    const std::string& device() const { return dev_; }
    const uint8_t* data(int index) const { return static_cast<const uint8_t*>(bufs_[index].p); }
    // The buffer exported as a dma_buf (VIDIOC_EXPBUF), -1 when the driver
    // would not: the ISP then imports it without a host copy.
    int dmabuf(int index) const { return bufs_[index].dmabuf_fd; }

    // Non-blocking; false when nothing is ready.
    bool dequeue(int& index, uint64_t& ts_ns, uint32_t& seq);
    void requeue(int index);

    bool ctrl(uint32_t id, int64_t& v) const;
    bool setCtrl(uint32_t id, int64_t v) const;
    bool range(uint32_t id, int64_t& mn, int64_t& mx) const;
    bool subCtrl(uint32_t id, int32_t& v) const;
    bool setSubCtrl(uint32_t id, int32_t v) const;

private:
    struct Buf { void* p = nullptr; size_t len = 0; int dmabuf_fd = -1; };
    std::string dev_;
    int fd_ = -1;
    int sub_fd_ = -1;
    int width_ = 0, height_ = 0;
    size_t pitch_ = 0;
    bool streaming_ = false;
    int fps_ = 0;   // asked of open(); written again after STREAMON
    std::vector<Buf> bufs_;
};

struct Pair {
    int index[2] = {-1, -1};
    uint64_t ts_ns[2] = {0, 0};
    uint32_t seq[2] = {0, 0};
    int frames_elapsed = 1;
};

class StereoCapture {
public:
    bool open(const std::string& left, const std::string& right, int sensor_mode, int width,
              int height, int fps, std::string& err);
    bool start(std::string& err);
    void close();
    // A left/right pair shot together (timestamps within half a frame).
    bool grab(Pair& p, int timeout_ms);
    void release(const Pair& p);
    Eye& eye(int i) { return eye_[i]; }
    int width() const { return eye_[0].width(); }
    int height() const { return eye_[0].height(); }

private:
    void resyncSensorCtrls();
    Eye eye_[2];
    int fps_ = 30;
    int pending_[2] = {-1, -1};
    uint64_t pending_ts_[2] = {0, 0};
    uint32_t pending_seq_[2] = {0, 0};
    uint32_t last_seq_ = 0;
    bool have_last_ = false;
};

// Sensor 0 is the left eye, 1 the right.
class V4l2Sensors final : public nexell::swisp::SensorControl {
public:
    explicit V4l2Sensors(StereoCapture& cap) : cap_(cap) {}
    bool exposureRange(int s, int& min_us, int& max_us) override;
    bool gainRange(int s, int& min, int& max) override;
    bool exposure(int s, int& us) override;
    bool gain(int s, int& value) override;
    bool balance(int s, int& red, int& blue) override;
    bool setExposure(int s, int us) override;
    bool setGain(int s, int value) override;
    bool setBalance(int s, int red, int blue) override;
    void prepareGainWrites(int s) override;

private:
    StereoCapture& cap_;
};

} // namespace st
