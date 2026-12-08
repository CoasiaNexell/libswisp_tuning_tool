// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 CoAsia Nexell Co., Ltd.
#include "live_pipe.hpp"

#include "nexell/swisp/isp_config_io.hpp"

#include <opencv2/imgcodecs.hpp>

#include <opencv2/core/persistence.hpp>

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <thread>
#include <tuple>
#include <fstream>
#include <sstream>

namespace sw = nexell::swisp;
namespace fs = std::filesystem;

namespace st {

bool LivePipe::open(const LiveOptions& o, std::string& err) {
    close();
    opt_ = o;
    if (!o.raw_dir.empty()) {
        if (!openRawDir(o.raw_dir, err)) return false;
        raw_sel_ = o.raw_frame;
        if (!reopen(o.overrides, err)) { close(); return false; }
        depth_on_ = false;
        depth_err_.clear();
        if (o.depth && depth_.open(o.depth_opt, opt_.mode, raw_w_, raw_h_, depth_err_)) depth_on_ = true;
        return true;
    }
    const ModeSize ms = modeSize(o.mode);
    if (ms.w == 0) { err = "unknown sensor mode " + std::to_string(o.mode); return false; }
    if (!cap_.open(o.left, o.right, o.mode, ms.w, ms.h, o.fps, err) || !cap_.start(err)) {
        cap_.close();
        return false;
    }
    sensors_ = std::make_unique<V4l2Sensors>(cap_);
    if (!reopen(o.overrides, err)) { close(); return false; }
    depth_on_ = false;
    depth_err_.clear();
    if (o.depth) {
        if (depth_.open(o.depth_opt, o.mode, ms.w, ms.h, depth_err_)) depth_on_ = true;
    }
    return true;
}

void LivePipe::close() {
    isp_.reset();
    sensors_.reset();
    cap_.close();
    depth_on_ = false;
    raw_on_ = false;
    raw_frames_.clear();
    raw_cache_.clear();
}

// One eye of a RAW scene: L_000.raw as Capture writes it (the VI's 16-bit
// little-endian samples as they are -- 10-bit value in bits 15..6, bits 5..0
// repeating its top bits -- no header, no row padding: width * 2 bytes a row), or a 16-bit PNG (older captures, swisp_tune datasets).
static cv::Mat readRaw(const std::string& path, int w, int h) {
    const auto dot = path.rfind('.');
    if (dot == std::string::npos || path.substr(dot) != ".raw") return cv::imread(path, cv::IMREAD_UNCHANGED);
    cv::Mat m(h, w, CV_16U);
    std::ifstream f(path, std::ios::binary);
    const std::streamsize n = static_cast<std::streamsize>(m.total() * m.elemSize());
    if (!f.read(reinterpret_cast<char*>(m.data), n) || f.peek() != std::char_traits<char>::eof()) return cv::Mat();
    return m;
}

bool LivePipe::openRawDir(const std::string& dir, std::string& err) {
    cv::FileStorage fsr;
    try {
        fsr.open(dir + "/meta.json", cv::FileStorage::READ);
    } catch (const cv::Exception& e) {
        err = dir + "/meta.json: " + e.what();
        return false;
    }
    if (!fsr.isOpened()) { err = dir + "/meta.json not found"; return false; }
    raw_w_ = (int)fsr["width"];
    raw_h_ = (int)fsr["height"];
    opt_.mode = (int)fsr["sensor_mode"];
    raw_frames_.clear();
    for (const auto& n : fsr["frames"]) {
        RawRec r;
        r.file[0] = (std::string)n["L"];
        r.file[1] = (std::string)n["R"];
        for (int e = 0; e < 2; ++e) {
            const auto s = n["sensor"][e];
            r.s[e].exposure_us = (int)s["exposure_us"];
            r.s[e].gain = (int)s["gain"];
            r.s[e].red_balance = (int)s["red"];
            r.s[e].blue_balance = (int)s["blue"];
        }
        raw_frames_.push_back(r);
    }
    if (raw_frames_.empty() || raw_w_ <= 0 || raw_h_ <= 0) { err = dir + ": no frames"; return false; }
    raw_dir_ = dir;
    raw_cache_.clear();
    raw_on_ = true;
    raw_i_ = raw_next_ = 0;
    return true;
}

// The same still, again and again: the ISP tab, the A/B session and the
// magnifier all work as on the cameras. Paced, so a still does not keep the
// GPU flat out.
bool LivePipe::stepRaw(sw::Frame& out, std::string& err, sw::IspSession* extra, sw::Frame* extra_out) {
    constexpr double kPeriodMs = 1000.0 / 12;
    const double wait = kPeriodMs - msSince(raw_t_);
    if (wait > 0) std::this_thread::sleep_for(std::chrono::microseconds(static_cast<int64_t>(wait * 1000)));
    raw_t_ = Clock::now();
    const int n = rawFrames();
    int i;
    if (raw_sel_ < 0) { i = raw_next_ % n; raw_next_ = i + 1; }
    else i = std::min(raw_sel_, n - 1);
    auto it = raw_cache_.find(i);
    if (it == raw_cache_.end()) {
        // Keep a few decoded pairs (12 MP: 48 MB a pair); cycling all of a
        // 12-frame scene would otherwise decode PNGs on every step.
        if (raw_cache_.size() >= 16) raw_cache_.erase(raw_cache_.begin());
        std::array<cv::Mat, 2> m;
        // Both eyes at once: a 12 MP 16-bit PNG takes ~0.35 s to decode.
        std::thread th([&] { m[1] = readRaw(raw_dir_ + "/" + raw_frames_[i].file[1], raw_w_, raw_h_); });
        m[0] = readRaw(raw_dir_ + "/" + raw_frames_[i].file[0], raw_w_, raw_h_);
        th.join();
        for (int e = 0; e < 2; ++e) {
            if (m[e].empty() || m[e].cols != raw_w_ || m[e].rows != raw_h_ || m[e].type() != CV_16U) {
                err = "RAW read failed: " + raw_dir_ + "/" + raw_frames_[i].file[e];
                return false;
            }
        }
        it = raw_cache_.emplace(i, m).first;
    }
    sw::RawFrame in;
    for (int e = 0; e < 2; ++e) {
        const cv::Mat& m = it->second[e];
        in.raw[e] = sw::Buffer::fromHost(m.data, m.cols, m.rows, m.step);
        in.sensor[e] = raw_frames_[i].s[e];
    }
    in.frames_elapsed = 1;
    const sw::Status s = isp_->process(in, out);
    if (!s.ok()) { err = s.message(); return false; }
    if (extra && extra_out) {
        const sw::Status s2 = extra->process(in, *extra_out);
        if (!s2.ok()) err = "compare: " + s2.message();
    }
    raw_i_ = i;
    return true;
}

bool LivePipe::reopen(const std::string& ovr, std::string& err) {
    isp_.reset();
    isp_ = openSession(width(), height(), opt_.mode, ovr, raw_on_ ? nullptr : sensors_.get(), err);
    if (!isp_) return false;
    overrides_ = ovr;
    if (manual_.on && !raw_on_) return applyManual(err);   // a new session starts with AE on
    return true;
}

// AE off in the session, then the values straight to the sensors. Each control
// is written off by one first: V4L2 skips a write of the value it already
// holds, and at stream start the driver puts the DTS default on the sensor
// without updating the control (see StereoCapture::resyncSensorCtrls).
bool LivePipe::applyManual(std::string& err) {
    sw::IspConfig cfg = isp_->config();
    cfg.ae.enabled = false;
    isp_->setConfig(cfg);
    for (int e = 0; e < 2; ++e) {
        int emn, emx, gmn, gmx;
        if (!sensors_->exposureRange(e, emn, emx) || !sensors_->gainRange(e, gmn, gmx)) {
            err = "could not read the sensor ranges";
            return false;
        }
        if (manual_.exposure_us < emn || manual_.exposure_us > emx || manual_.gain < gmn || manual_.gain > gmx) {
            err = "manual values outside the sensor range: exposure " + std::to_string(manual_.exposure_us) + " µs (" + std::to_string(emn) +
                  "~" + std::to_string(emx) + "), gain " + std::to_string(manual_.gain) + " (" + std::to_string(gmn) +
                  "~" + std::to_string(gmx) + ", 100 = 1x)";
            return false;
        }
        sensors_->prepareGainWrites(e);
        Eye& eye = cap_.eye(e);
        for (auto [id, v, mn] : {std::tuple<uint32_t, int, int>{kCtrlExposure, manual_.exposure_us, emn},
                                 std::tuple<uint32_t, int, int>{kCtrlGain, manual_.gain, gmn}}) {
            eye.setCtrl(id, v > mn ? v - 1 : v + 1);
            if (!eye.setCtrl(id, v)) { err = "sensor write failed (" + eye.device() + ")"; return false; }
        }
    }
    return true;
}

bool LivePipe::setManual(const ManualExposure& m, std::string& err) {
    if (raw_on_ || !isp_ || !sensors_) { err = "only with the cameras live"; return false; }
    if (!m.on) {
        manual_ = ManualExposure();
        sw::IspConfig cfg = isp_->config();
        cfg.ae.enabled = true;
        isp_->setConfig(cfg);
        return true;
    }
    manual_ = m;
    // A write the driver accepts but the sensor does not take (2026-11-27: L6_000 cc_D65_50, left
    // eye stayed at the previous 5.66x after 16x was written; controls read 1600, no I2C error).
    // The controls cannot show it, the picture can: both eyes see the same scene, so their RAW
    // levels differ by a few % at most (lvl L/R within 15 % in every capture so far). A pair more
    // than kLrMax apart is written again, up to 3 times.
    constexpr double kLrMax = 1.35;
    double ratio = 1;
    for (int attempt = 0; attempt < 3; ++attempt) {
        if (!applyManual(err)) { manual_ = ManualExposure(); return false; }
        // Let the writes reach the frames (the sensor latches at the next frame start).
        for (int i = 0; i < 6; ++i) {
            sw::Frame out;
            if (!step(out, err)) return false;
        }
        double lv[2];
        if (!rawLevels(lv, err)) return false;
        ratio = lv[0] > 0.5 && lv[1] > 0.5 ? lv[0] / lv[1] : 1.0;   // too dark to tell: trust the write
        if (ratio < kLrMax && ratio > 1 / kLrMax) break;
        std::fprintf(stderr, "[manual] L/R RAW level %.1f / %.1f (x%.2f) after writing gain %d: writing again\n",
                     lv[0], lv[1], ratio, m.gain);
        if (attempt == 2) {
            char t[200];
            std::snprintf(t, sizeof t, "the eyes differ %.2fx in brightness (L %.1f / R %.1f DN) -- the %s sensor ignores gain/exposure. "
                          "Power-cycle PoC and retry", ratio, lv[0], lv[1], ratio < 1 ? "L" : "R");
            err = t;
            return false;
        }
    }
    for (int e = 0; e < 2; ++e) {
        int us = 0, g = 0;
        sensors_->exposure(e, us);
        sensors_->gain(e, g);
        if (us != m.exposure_us || g != m.gain) {
            err = std::string(e ? "R" : "L") + " sensor ignored the manual values: exposure " + std::to_string(us) + " µs, gain " +
                  std::to_string(g) + " (asked " + std::to_string(m.exposure_us) + ", " + std::to_string(m.gain) + ")";
            return false;
        }
    }
    return true;
}

// Mean RAW level (DN10 above black) of the middle half of each eye, every 8th
// pixel of one frame pair.
bool LivePipe::rawLevels(double lv[2], std::string& err) {
    Pair p;
    if (!cap_.grab(p, 2000)) { err = "no frame"; return false; }
    for (int e = 0; e < 2; ++e) {
        Eye& eye = cap_.eye(e);
        const int w = eye.width(), h = eye.height();
        double sum = 0;
        long n = 0;
        for (int y = h / 4; y < 3 * h / 4; y += 8) {
            const uint16_t* row = reinterpret_cast<const uint16_t*>(eye.data(p.index[e]) + y * eye.pitch());
            for (int x = w / 4; x < 3 * w / 4; x += 8) { sum += (row[x] >> 6) - 64.0; ++n; }
        }
        lv[e] = n ? sum / n : 0;
    }
    cap_.release(p);
    return true;
}

bool LivePipe::applyConfig(const std::string& path, std::string& adjusted, std::string& err) {
    sw::IspConfig cfg = isp_->config();
    if (!sw::readIspConfig(path, cfg, err)) return false;
    const auto r = isp_->setConfig(cfg);
    adjusted.clear();
    for (const auto& x : r.adjusted) adjusted += x.field + ": " + x.reason + "; ";
    return true;
}

sw::RawFrame LivePipe::frameOf(const Pair& p) {
    sw::RawFrame in;
    for (int e = 0; e < 2; ++e) {
        Eye& eye = cap_.eye(e);
        // Zero-copy: the ISP reads the pages the VI wrote through their dma_buf.
        // An upload from the mapping costs ~25 ms an eye at 4000x3000 and held
        // the pair to 10 fps (MEASURED 2026-11-20: 92 -> 25 ms a pair).
        const int fd = eye.dmabuf(p.index[e]);
        in.raw[e] = fd >= 0 && dmabuf_ok_
                        ? sw::Buffer::fromDmaBuf(fd, eye.width(), eye.height(), eye.pitch())
                        : sw::Buffer::fromHost(eye.data(p.index[e]), eye.width(), eye.height(), eye.pitch());
        sensors_->exposure(e, in.sensor[e].exposure_us);
        sensors_->gain(e, in.sensor[e].gain);
        int r = 256, b = 256;
        if (sensors_->balance(e, r, b)) { in.sensor[e].red_balance = r; in.sensor[e].blue_balance = b; }
    }
    in.frames_elapsed = p.frames_elapsed;
    in.timestamp_ns = p.ts_ns[0];
    return in;
}

bool LivePipe::step(sw::Frame& out, std::string& err, sw::IspSession* extra, sw::Frame* extra_out,
                    int timeout_ms) {
    if (raw_on_) return stepRaw(out, err, extra, extra_out);
    Pair p;
    if (!cap_.grab(p, timeout_ms)) { err = "no frame for " + std::to_string(timeout_ms) + " ms"; return false; }
    sw::RawFrame in = frameOf(p);
    sw::Status s = isp_->process(in, out);
    if (!s.ok() && dmabuf_ok_ && in.raw[0].kind == sw::Buffer::Kind::DmaBuf) {
        // An import the ISP refuses: upload from the mapping from now on.
        dmabuf_ok_ = false;
        err = "dma_buf input refused (" + s.message() + "), uploading instead";
        in = frameOf(p);
        s = isp_->process(in, out);
    }
    if (s.ok() && extra && extra_out) {
        const sw::Status s2 = extra->process(in, *extra_out);
        if (!s2.ok()) err = "compare: " + s2.message();
    }
    cap_.release(p);
    if (!s.ok()) { err = s.message(); return false; }
    return true;
}

// The module serial in the S5K3LU calibration EEPROM header (libcndcam
// calib_eeprom.hpp: "3LUY" at 0x00, char[24] at 0x18), "" when the node is not
// there or not readable. 0x11 = left, 0x12 = right; same lookup as
// alignment_checker and swisp_tune/module_id.py.
std::string eepromSerial(int eye) {
    const std::string want = eye ? "-0012/" : "-0011/";
    for (const char* dir : {"/sys/bus/nvmem/devices", "/sys/kernel/debug"}) {
        std::error_code ec;
        for (const auto& e : fs::directory_iterator(dir, ec)) {
            const std::string name = e.path().filename().string();
            if (name.rfind("s5k3lu-", 0) != 0) continue;
            const std::string node = e.path().string() + "/" + (std::string(dir) == "/sys/kernel/debug" ? "eeprom" : "nvmem");
            if ((e.path().string() + "/").find(want) == std::string::npos) continue;
            std::ifstream f(node, std::ios::binary);
            char hdr[0x18 + 24] = {};
            if (!f.read(hdr, sizeof hdr)) continue;
            if (std::memcmp(hdr, "3LUY", 4) != 0) {
                // Erased part (all 0xFF): recorded as BLANK, which module_id.py maps like a serial.
                bool blank = true;
                for (char c : hdr) blank = blank && (unsigned char)c == 0xFF;
                if (blank) return "BLANK";
                continue;
            }
            std::string s;
            for (int i = 0x18; i < 0x18 + 24 && hdr[i] >= 0x20 && hdr[i] <= 0x7e; ++i) s.push_back(hdr[i]);
            if (!s.empty()) return s;
        }
    }
    return {};
}

bool LivePipe::capture(const std::string& dir, int n, const std::string& kind,
                       const std::function<void(int, int)>& progress, std::string& err, const CaptureInfo& info) {
    if (raw_on_) { err = "cannot capture during RAW playback"; return false; }
    // Manual exposure: write it again and check both eyes took it, every capture. A sensor
    // can lose its registers on its own (2026-11-27 02:21, 9-0011 "lost its init", GMSL control
    // channel dropping transfers): the driver re-inits it at default gain, the controls still
    // read the old value, and with AE off nothing writes it back -- one eye goes dark.
    if (manual_.on) {
        const ManualExposure m = manual_;
        std::string e2;
        if (!setManual(m, e2)) { err = "re-writing the manual values failed: " + e2; return false; }
    }
    std::error_code ec;
    fs::create_directories(dir, ec);
    // A retake into the same scene: drop the previous frames first, or a
    // shorter retake leaves the old tail behind.
    for (const auto& e : fs::directory_iterator(dir, ec)) {
        const std::string n = e.path().filename().string();
        if ((n.rfind("L_", 0) == 0 || n.rfind("R_", 0) == 0 || n == "meta.json" || n.rfind("preview_", 0) == 0) &&
            e.is_regular_file())
            fs::remove(e.path(), ec);
    }
    const sw::IspConfig saved = isp_->config();
    const bool host_was = isp_->hostOutput();
    isp_->setHostOutput(true);   // preview_L/R.jpg
    struct Restore {
        sw::IspSession* s;
        bool on;
        ~Restore() { s->setHostOutput(on); }
    } restore{isp_.get(), host_was};
    sw::IspConfig lock = saved;
    lock.ae.enabled = false;
    lock.awb.enabled = false;
    isp_->setConfig(lock);
    // Let the last writes show (ae_latency_frames 4, awb_settle 4) and the lock take.
    for (int i = 0; i < 10; ++i) {
        sw::Frame out;
        if (!step(out, err)) { isp_->setConfig(saved); return false; }
    }
    std::ostringstream meta;
    meta << "{\n  \"width\": " << cap_.width() << ", \"height\": " << cap_.height()
         << ", \"sensor_mode\": " << opt_.mode << ", \"fps\": " << opt_.fps << ", \"pattern\": \"grbg\", \"bits\": 10,\n"
         << "  \"raw_format\": \"16-bit little-endian, no header, no row padding (width*2 bytes a row), "
            "10-bit value in bits 15..6 (value = sample >> 6), bits 5..0 repeat its top bits as the VI writes them\",\n"
         << "  \"kind\": \"" << jsonEsc(kind) << "\",\n  \"overrides\": \"" << jsonEsc(overrides_)
         << "\",\n  \"ae\": \"" << (manual_.on ? "manual" : "auto") << "\"";
    if (manual_.on)
        meta << ", \"manual\": {\"exposure_us\": " << manual_.exposure_us << ", \"gain\": " << manual_.gain << "}";
    if (info.lux_meter >= 0) meta << ", \"lux_meter\": " << info.lux_meter;
    if (!info.plan.empty()) meta << ", \"plan\": \"" << jsonEsc(info.plan) << "\"";
    if (!info.module.empty()) meta << ", \"module\": {\"L\": \"" << jsonEsc(info.module) << "\", \"R\": \"\"}";
    meta << ",\n  \"frames\": [\n";
    for (int i = 0; i < n; ++i) {
        Pair p;
        if (!cap_.grab(p, 2000)) { err = "no frame"; isp_->setConfig(saved); return false; }
        const sw::RawFrame in = frameOf(p);
        char nm[2][32];
        for (int e = 0; e < 2; ++e) {
            std::snprintf(nm[e], sizeof nm[e], "%c_%03d.raw", e ? 'R' : 'L', i);
            Eye& eye = cap_.eye(e);
            // The VI buffer as it is, less the row padding (the stride is the driver's
            // and written nowhere): width * 2 bytes a row.
            bool ok = false;
            if (std::FILE* f = std::fopen((dir + "/" + nm[e]).c_str(), "wb")) {
                const size_t row = static_cast<size_t>(eye.width()) * 2;
                ok = true;
                for (int y = 0; y < eye.height() && ok; ++y)
                    ok = std::fwrite(eye.data(p.index[e]) + static_cast<size_t>(y) * eye.pitch(), 1, row, f) == row;
                ok = std::fclose(f) == 0 && ok;
            }
            if (!ok) {
                err = "write failed: " + dir + "/" + nm[e] + " (disk full?)";
                cap_.release(p);
                isp_->setConfig(saved);
                return false;
            }
        }
        if (i == 0) {   // what the scene looked like, for drawing ROIs
            sw::Frame out;
            if (isp_->process(in, out).ok()) {
                cv::imwrite(dir + "/preview_L.jpg", hostMat(out.host_image[0]));
                cv::imwrite(dir + "/preview_R.jpg", hostMat(out.host_image[1]));
            }
        }
        meta << "    {\"L\": \"" << nm[0] << "\", \"R\": \"" << nm[1] << "\", \"ts\": " << p.ts_ns[0]
             << ", \"sensor\": [";
        for (int e = 0; e < 2; ++e)
            meta << (e ? ", " : "") << "{\"exposure_us\": " << in.sensor[e].exposure_us
                 << ", \"gain\": " << in.sensor[e].gain << ", \"red\": " << in.sensor[e].red_balance
                 << ", \"blue\": " << in.sensor[e].blue_balance << "}";
        meta << "]}" << (i + 1 < n ? "," : "") << "\n";
        cap_.release(p);
        if (progress) progress(i + 1, n);
    }
    meta << "  ]\n}\n";
    std::ofstream(dir + "/meta.json") << meta.str();
    isp_->setConfig(saved);
    return true;
}

} // namespace st
