// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 CoAsia Nexell Co., Ltd.
#include "v4l2_stereo.hpp"

#include <dirent.h>
#include <fcntl.h>
#include <linux/videodev2.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#include <fstream>

namespace st {
namespace {

int xioctl(int fd, unsigned long req, void* arg) {
    int r;
    do { r = ioctl(fd, req, arg); } while (r < 0 && errno == EINTR);
    return r;
}

std::string sysfsName(const std::string& node) {
    std::ifstream f("/sys/class/video4linux/" + node + "/name");
    std::string s;
    std::getline(f, s);
    return s;
}

// "vi-output, s5k3lu 9-0012" -> the v4l-subdev named "s5k3lu 9-0012".
int openSensorSubdev(const std::string& video_path) {
    const std::string video = video_path.substr(video_path.find_last_of('/') + 1);
    const std::string vi = sysfsName(video);
    const size_t comma = vi.find(", ");
    if (comma == std::string::npos) return -1;
    const std::string sensor = vi.substr(comma + 2);
    DIR* dir = opendir("/sys/class/video4linux");
    if (!dir) return -1;
    int fd = -1;
    while (dirent* e = readdir(dir)) {
        const std::string node = e->d_name;
        if (node.rfind("v4l-subdev", 0) != 0 || sysfsName(node) != sensor) continue;
        fd = ::open(("/dev/" + node).c_str(), O_RDWR);
        break;
    }
    closedir(dir);
    return fd;
}

bool getExt(int fd, uint32_t id, int64_t& v) {
    if (fd < 0) return false;
    v4l2_ext_control c{};
    c.id = id;
    v4l2_ext_controls cs{};
    cs.which = V4L2_CTRL_WHICH_CUR_VAL;
    cs.count = 1;
    cs.controls = &c;
    if (xioctl(fd, VIDIOC_G_EXT_CTRLS, &cs) < 0) return false;
    v = c.value64;
    return true;
}

bool setExt(int fd, uint32_t id, int64_t v) {
    if (fd < 0) return false;
    v4l2_ext_control c{};
    c.id = id;
    c.value64 = v;
    v4l2_ext_controls cs{};
    cs.which = V4L2_CTRL_WHICH_CUR_VAL;
    cs.count = 1;
    cs.controls = &c;
    return xioctl(fd, VIDIOC_S_EXT_CTRLS, &cs) == 0;
}

} // namespace

bool Eye::open(const std::string& dev, int sensor_mode, int width, int height, int fps,
               std::string& err) {
    close();
    dev_ = dev;
    fd_ = ::open(dev.c_str(), O_RDWR | O_NONBLOCK);
    if (fd_ < 0) { err = dev + ": " + std::strerror(errno); return false; }
    sub_fd_ = openSensorSubdev(dev);

    // Mode first, then the format in this same process (the VI forgets the
    // format when the last fd closes; the sensor_mode control persists).
    setExt(fd_, kCtrlBypassMode, 0);
    if (!setExt(fd_, kCtrlSensorMode, sensor_mode)) {
        err = dev + ": sensor_mode " + std::to_string(sensor_mode) + " refused";
        return false;
    }
    v4l2_format f{};
    f.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    f.fmt.pix.width = width;
    f.fmt.pix.height = height;
    f.fmt.pix.pixelformat = v4l2_fourcc('B', 'A', '1', '0');
    f.fmt.pix.field = V4L2_FIELD_NONE;
    if (xioctl(fd_, VIDIOC_S_FMT, &f) < 0) { err = dev + ": S_FMT " + std::strerror(errno); return false; }
    if (static_cast<int>(f.fmt.pix.width) != width || static_cast<int>(f.fmt.pix.height) != height) {
        err = dev + ": driver gave " + std::to_string(f.fmt.pix.width) + "x" +
              std::to_string(f.fmt.pix.height);
        return false;
    }
    width_ = width;
    height_ = height;
    pitch_ = f.fmt.pix.bytesperline;
    fps_ = fps;
    if (fps > 0) setExt(fd_, kCtrlFrameRate, static_cast<int64_t>(fps) * 1000000);

    v4l2_requestbuffers rb{};
    rb.count = 6;
    rb.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    rb.memory = V4L2_MEMORY_MMAP;
    if (xioctl(fd_, VIDIOC_REQBUFS, &rb) < 0) { err = dev + ": REQBUFS " + std::strerror(errno); return false; }
    bufs_.resize(rb.count);
    for (unsigned i = 0; i < rb.count; ++i) {
        v4l2_buffer b{};
        b.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        b.memory = V4L2_MEMORY_MMAP;
        b.index = i;
        if (xioctl(fd_, VIDIOC_QUERYBUF, &b) < 0) { err = dev + ": QUERYBUF"; return false; }
        bufs_[i].len = b.length;
        bufs_[i].p = mmap(nullptr, b.length, PROT_READ | PROT_WRITE, MAP_SHARED, fd_, b.m.offset);
        if (bufs_[i].p == MAP_FAILED) { bufs_[i].p = nullptr; err = dev + ": mmap"; return false; }
        v4l2_exportbuffer x{};
        x.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        x.index = i;
        x.flags = O_RDWR | O_CLOEXEC;   // read-write, or CUDA will not import it
        if (xioctl(fd_, VIDIOC_EXPBUF, &x) == 0) bufs_[i].dmabuf_fd = x.fd;
    }
    return true;
}

bool Eye::start(std::string& err) {
    for (size_t i = 0; i < bufs_.size(); ++i) requeue(static_cast<int>(i));
    int type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    if (xioctl(fd_, VIDIOC_STREAMON, &type) < 0) { err = dev_ + ": STREAMON " + std::strerror(errno); return false; }
    streaming_ = true;
    // The Tegra sensor driver programs the mode's own frame length on STREAMON,
    // so the frame_rate open() wrote is overwritten and the mode runs at its full
    // rate (MEASURED 2026-12-07: mode 4 asked 30 fps, streamed 60; read back said
    // 30). Written again now it takes effect, by way of a neighbour value: the
    // control framework skips a write equal to the value it holds. As libcndcam's
    // TegraV4l2Capture::start() does.
    if (fps_ > 0) {
        const int64_t rate = static_cast<int64_t>(fps_) * 1000000;
        int64_t mn = 0, mx = 0;
        if (range(kCtrlFrameRate, mn, mx)) {
            setExt(fd_, kCtrlFrameRate, rate + 1 <= mx ? rate + 1 : rate - 1);
            setExt(fd_, kCtrlFrameRate, rate);
        }
    }
    return true;
}

void Eye::stop() {
    if (!streaming_) return;
    int type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    xioctl(fd_, VIDIOC_STREAMOFF, &type);
    streaming_ = false;
}

void Eye::close() {
    stop();
    for (auto& b : bufs_) {
        if (b.p) munmap(b.p, b.len);
        if (b.dmabuf_fd >= 0) ::close(b.dmabuf_fd);
    }
    bufs_.clear();
    if (fd_ >= 0) {
        v4l2_requestbuffers rb{};
        rb.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        rb.memory = V4L2_MEMORY_MMAP;
        xioctl(fd_, VIDIOC_REQBUFS, &rb);
        ::close(fd_);
    }
    if (sub_fd_ >= 0) ::close(sub_fd_);
    fd_ = sub_fd_ = -1;
}

bool Eye::dequeue(int& index, uint64_t& ts_ns, uint32_t& seq) {
    v4l2_buffer b{};
    b.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    b.memory = V4L2_MEMORY_MMAP;
    if (xioctl(fd_, VIDIOC_DQBUF, &b) < 0) return false;
    index = b.index;
    ts_ns = static_cast<uint64_t>(b.timestamp.tv_sec) * 1000000000ull +
            static_cast<uint64_t>(b.timestamp.tv_usec) * 1000ull;
    seq = b.sequence;
    return true;
}

void Eye::requeue(int index) {
    v4l2_buffer b{};
    b.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    b.memory = V4L2_MEMORY_MMAP;
    b.index = index;
    xioctl(fd_, VIDIOC_QBUF, &b);
}

bool Eye::ctrl(uint32_t id, int64_t& v) const { return getExt(fd_, id, v); }
bool Eye::setCtrl(uint32_t id, int64_t v) const { return setExt(fd_, id, v); }

bool Eye::range(uint32_t id, int64_t& mn, int64_t& mx) const {
    v4l2_query_ext_ctrl q{};
    q.id = id;
    if (fd_ < 0 || xioctl(fd_, VIDIOC_QUERY_EXT_CTRL, &q) < 0) return false;
    mn = q.minimum;
    mx = q.maximum;
    return true;
}

bool Eye::subCtrl(uint32_t id, int32_t& v) const {
    if (sub_fd_ < 0) return false;
    v4l2_control c{};
    c.id = id;
    if (xioctl(sub_fd_, VIDIOC_G_CTRL, &c) < 0) return false;
    v = c.value;
    return true;
}

bool Eye::setSubCtrl(uint32_t id, int32_t v) const {
    if (sub_fd_ < 0) return false;
    v4l2_control c{};
    c.id = id;
    c.value = v;
    return xioctl(sub_fd_, VIDIOC_S_CTRL, &c) == 0;
}

// --- StereoCapture -------------------------------------------------------------

bool StereoCapture::open(const std::string& left, const std::string& right, int sensor_mode,
                         int width, int height, int fps, std::string& err) {
    fps_ = fps > 0 ? fps : 30;
    return eye_[0].open(left, sensor_mode, width, height, fps, err) &&
           eye_[1].open(right, sensor_mode, width, height, fps, err);
}

bool StereoCapture::start(std::string& err) {
    if (!(eye_[0].start(err) && eye_[1].start(err))) return false;
    resyncSensorCtrls();
    return true;
}

// nv_s5k3lu (2026-11-24): at stream start the driver writes the DTS default gain/exposure straight to the
// sensor (2000x1500: 6x / 16 ms, 4000x3000: 4x / 34 ms) but leaves the V4L2 controls at their old values.
// V4L2 skips a write of the value a control already holds, so an AE that asks for that value (or starts
// from it and sees a picture it likes) never reaches the sensor, and the frames say one gain while the
// sensor runs another. Writing each control off by one and back forces the driver to send the real value.
void StereoCapture::resyncSensorCtrls() {
    for (int e = 0; e < 2; ++e) {
        for (uint32_t id : {kCtrlGain, kCtrlExposure}) {
            int64_t v, mn, mx;
            if (!eye_[e].ctrl(id, v) || !eye_[e].range(id, mn, mx)) continue;
            eye_[e].setCtrl(id, v > mn ? v - 1 : v + 1);
            eye_[e].setCtrl(id, v);
        }
    }
}

void StereoCapture::close() {
    for (int e = 0; e < 2; ++e) {
        pending_[e] = -1;
        eye_[e].close();
    }
}

bool StereoCapture::grab(Pair& p, int timeout_ms) {
    const uint64_t half_period = 500000000ull / fps_;
    int waited = 0;
    while (waited <= timeout_ms) {
        pollfd fds[2] = {{eye_[0].fd(), POLLIN, 0}, {eye_[1].fd(), POLLIN, 0}};
        if (poll(fds, 2, 20) < 0 && errno != EINTR) return false;
        waited += 20;
        for (int e = 0; e < 2; ++e) {
            int idx;
            uint64_t ts;
            uint32_t seq;
            while (eye_[e].dequeue(idx, ts, seq)) {
                if (pending_[e] >= 0) eye_[e].requeue(pending_[e]);   // keep the newest only
                pending_[e] = idx;
                pending_ts_[e] = ts;
                pending_seq_[e] = seq;
            }
        }
        if (pending_[0] < 0 || pending_[1] < 0) continue;
        const uint64_t a = pending_ts_[0], b = pending_ts_[1];
        const uint64_t d = a > b ? a - b : b - a;
        if (d > half_period) {
            // Drop the older one and wait for its partner.
            const int old = a < b ? 0 : 1;
            eye_[old].requeue(pending_[old]);
            pending_[old] = -1;
            continue;
        }
        for (int e = 0; e < 2; ++e) {
            p.index[e] = pending_[e];
            p.ts_ns[e] = pending_ts_[e];
            p.seq[e] = pending_seq_[e];
            pending_[e] = -1;
        }
        p.frames_elapsed = have_last_ && p.seq[0] > last_seq_ ? static_cast<int>(p.seq[0] - last_seq_) : 1;
        last_seq_ = p.seq[0];
        have_last_ = true;
        return true;
    }
    return false;
}

void StereoCapture::release(const Pair& p) {
    for (int e = 0; e < 2; ++e)
        if (p.index[e] >= 0) eye_[e].requeue(p.index[e]);
}

// --- V4l2Sensors --------------------------------------------------------------

bool V4l2Sensors::exposureRange(int s, int& mn, int& mx) {
    int64_t a, b;
    if (!cap_.eye(s).range(kCtrlExposure, a, b)) return false;
    mn = static_cast<int>(a);
    mx = static_cast<int>(b);
    return true;
}
bool V4l2Sensors::gainRange(int s, int& mn, int& mx) {
    int64_t a, b;
    if (!cap_.eye(s).range(kCtrlGain, a, b)) return false;
    mn = static_cast<int>(a);
    mx = static_cast<int>(b);
    return true;
}
bool V4l2Sensors::exposure(int s, int& us) {
    int64_t v;
    if (!cap_.eye(s).ctrl(kCtrlExposure, v)) return false;
    us = static_cast<int>(v);
    return true;
}
bool V4l2Sensors::gain(int s, int& value) {
    int64_t v;
    if (!cap_.eye(s).ctrl(kCtrlGain, v)) return false;
    value = static_cast<int>(v);
    return true;
}
bool V4l2Sensors::balance(int s, int& red, int& blue) {
    int32_t r, b;
    if (!cap_.eye(s).subCtrl(V4L2_CID_RED_BALANCE, r) || !cap_.eye(s).subCtrl(V4L2_CID_BLUE_BALANCE, b))
        return false;
    red = r;
    blue = b;
    return true;
}
bool V4l2Sensors::setExposure(int s, int us) { return cap_.eye(s).setCtrl(kCtrlExposure, us); }
bool V4l2Sensors::setGain(int s, int value) { return cap_.eye(s).setCtrl(kCtrlGain, value); }
bool V4l2Sensors::setBalance(int s, int red, int blue) {
    return cap_.eye(s).setSubCtrl(V4L2_CID_RED_BALANCE, red) &&
           cap_.eye(s).setSubCtrl(V4L2_CID_BLUE_BALANCE, blue);
}
// The total gain control is split into analogue and digital by the driver
// only while the subdev's autogain is on; with it off a gain write is
// accepted and ignored.
void V4l2Sensors::prepareGainWrites(int s) {
    int32_t on = 1;
    if (cap_.eye(s).subCtrl(V4L2_CID_AUTOGAIN, on) && on == 0) cap_.eye(s).setSubCtrl(V4L2_CID_AUTOGAIN, 1);
}

} // namespace st
