// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 CoAsia Nexell Co., Ltd.
// swisp_tuning_tool - Nexell SW ISP live tuner (GLFW + ImGui).
//
// Change ISP values while watching the live picture; export them as config files when they look right.
// (swisp_tune_gui from nexell_isp_iqv_validation without datasets, sweeps and results; RAW capture and playback kept)
//
//   ┌──────────────────┬──────────────────────────────────────┐
//   │ controls         │ toolbar (view, magnifier, depth range)│
//   │  live            ├──────────────────────────────────────┤
//   │  depth ROI       │   L | R                               │
//   │  ISP panel       ├──────────────────────────────────────┤
//   │                  │   depth | rectified L (ROI drag)     │
//   ├──────────────────┼──────────────────────────────────────┤
//   │ system           │ log                                  │
//   └──────────────────┴──────────────────────────────────────┘
//
// The cameras run in this process (live_worker). The ISP tab's item list and
// the files it writes come from the Python half, `python3 -u -m swisp_live ...`
// (proc.hpp), with its output in the log panel.

#include "gpu_view.hpp"
#include "json.hpp"
#include "live_worker.hpp"
#include "proc.hpp"

#include "nexell/swisp/isp_config_io.hpp"
#include "nexell/swisp/version.hpp"

#include "imgui.h"
#include "imgui_impl_glfw.h"
#include "imgui_impl_opengl3.h"

#include <GLFW/glfw3.h>
#include <GL/gl.h>

#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>

#include <algorithm>
#include <pwd.h>
#include <unistd.h>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <regex>
#include <string>
#include <sys/statvfs.h>
#include <vector>
#include <thread>

#ifndef SWISP_LIVE_ROOT
#define SWISP_LIVE_ROOT "."
#endif
#ifndef SWISP_LIVE_VERSION
#define SWISP_LIVE_VERSION "dev"
#endif

namespace fs = std::filesystem;
using gui::Json;

namespace {

// ---------------------------------------------------------------- helpers ---

std::string root() {
    const char* e = std::getenv("SWISP_LIVE_ROOT");
    return e && *e ? e : SWISP_LIVE_ROOT;
}

ImTextureID texId(GLuint t) { return (ImTextureID)(intptr_t)t; }

struct Tex {
    GLuint id = 0;
    int w = 0, h = 0;
    // What the texture shows of its source: the full picture (scaled) or a crop.
    int src_w = 0, src_h = 0, x0 = 0, y0 = 0;
    bool fromGpu(gui::GpuView& v) {
        gui::StagedInfo i;
        if (!v.upload(id, i)) return false;
        w = i.w; h = i.h; src_w = i.src_w; src_h = i.src_h; x0 = i.x0; y0 = i.y0;
        return true;
    }
    void init(bool nearest) {
        glGenTextures(1, &id);
        glBindTexture(GL_TEXTURE_2D, id);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        // Nearest when magnified: the magnifier must show pixels, not a blur
        // of them -- that is what NR and sharpening are judged on.
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, nearest ? GL_NEAREST : GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    }
    // `bgra` (CV_8UC4) drawn for a source of src_w x src_h (0: its own size).
    void upload(const cv::Mat& bgra, int sw = 0, int sh = 0) {
        if (bgra.empty() || bgra.type() != CV_8UC4) return;
        cv::Mat m = bgra.isContinuous() ? bgra : bgra.clone();
        glBindTexture(GL_TEXTURE_2D, id);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        if (m.cols == w && m.rows == h) {
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, h, GL_BGRA, GL_UNSIGNED_BYTE, m.data);
        } else {
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, m.cols, m.rows, 0, GL_BGRA, GL_UNSIGNED_BYTE, m.data);
            w = m.cols;
            h = m.rows;
        }
        src_w = sw ? sw : w;
        src_h = sh ? sh : h;
    }
    bool valid() const { return w > 0; }
};

// Where an image landed on screen, to map the mouse back to its pixels.
struct Placed {
    ImVec2 p0, p1;
    int w = 0, h = 0;
    bool ok = false;
    bool contains(ImVec2 m) const { return ok && m.x >= p0.x && m.y >= p0.y && m.x < p1.x && m.y < p1.y; }
    ImVec2 toImg(ImVec2 m) const {
        return {(m.x - p0.x) / (p1.x - p0.x) * w, (m.y - p0.y) / (p1.y - p0.y) * h};
    }
    ImVec2 toScr(float x, float y) const {
        return {p0.x + x / w * (p1.x - p0.x), p0.y + y / h * (p1.y - p0.y)};
    }
};

// Fit `t` into the cell (aspect kept, centred), draw it, return where.
Placed drawFit(ImDrawList* dl, const Tex& t, ImVec2 c0, ImVec2 c1, const char* label) {
    Placed p;
    dl->AddRectFilled(c0, c1, IM_COL32(18, 18, 18, 255));
    if (!t.valid()) {
        if (label) dl->AddText(ImVec2(c0.x + 8, c0.y + 6), IM_COL32(120, 120, 120, 255), label);
        return p;
    }
    const float cw = c1.x - c0.x, ch = c1.y - c0.y;
    const float k = std::min(cw / t.w, ch / t.h);
    const float w = t.w * k, h = t.h * k;
    p.p0 = ImVec2(c0.x + (cw - w) / 2, c0.y + (ch - h) / 2);
    p.p1 = ImVec2(p.p0.x + w, p.p0.y + h);
    p.w = t.src_w ? t.src_w : t.w;   // mouse maps to the source's pixels
    p.h = t.src_h ? t.src_h : t.h;
    p.ok = true;
    dl->AddImage(texId(t.id), p.p0, p.p1);
    if (label) {
        const ImVec2 ts = ImGui::CalcTextSize(label);
        dl->AddRectFilled(ImVec2(p.p0.x, p.p0.y), ImVec2(p.p0.x + ts.x + 10, p.p0.y + ts.y + 6),
                          IM_COL32(0, 0, 0, 160));
        dl->AddText(ImVec2(p.p0.x + 5, p.p0.y + 3), IM_COL32(230, 230, 230, 255), label);
    }
    return p;
}

double diskFreeBytes(const std::string& path) {
    struct statvfs s;
    std::string p = path;
    while (!p.empty() && statvfs(p.c_str(), &s) != 0) p = fs::path(p).parent_path().string();
    if (p.empty()) return -1;
    return static_cast<double>(s.f_bavail) * s.f_frsize;
}

// Driver gain units (100 = 1x) as "5.66".
std::string fmtGain(int g) {
    char t[16];
    std::snprintf(t, sizeof t, "%.2f", g / 100.0);
    return t;
}

std::string fmtBytes(double b) {
    char t[32];
    if (b < 0) return "?";
    if (b >= 1e9) std::snprintf(t, sizeof t, "%.1f GB", b / 1e9);
    else std::snprintf(t, sizeof t, "%.0f MB", b / 1e6);
    return t;
}

// CPU / GPU / memory, once a second (the same files validation_tool reads).
struct SysMon {
    double cpu = -1, gpu = -1, mem_used = 0, mem_total = 0;
    unsigned long long idle0 = 0, total0 = 0;
    st::Clock::time_point t = st::Clock::now() - std::chrono::seconds(2);
    void update() {
        if (st::msSince(t) < 1000) return;
        t = st::Clock::now();
        std::ifstream f("/proc/stat");
        std::string tag;
        unsigned long long v[10] = {};
        f >> tag;
        for (auto& x : v) f >> x;
        const unsigned long long idle = v[3] + v[4];
        unsigned long long total = 0;
        for (int i = 0; i < 8; ++i) total += v[i];
        if (total0) cpu = 100.0 * (1.0 - double(idle - idle0) / std::max(1ULL, total - total0));
        idle0 = idle;
        total0 = total;
        std::ifstream g("/sys/devices/platform/gpu.0/load");
        int pm = -1;
        if (g >> pm) gpu = pm / 10.0;
        std::ifstream m("/proc/meminfo");
        std::string k;
        double val;
        std::string unit;
        double avail = 0;
        while (m >> k >> val >> unit) {
            if (k == "MemTotal:") mem_total = val * 1024;
            if (k == "MemAvailable:") avail = val * 1024;
        }
        mem_used = mem_total - avail;
    }
};

void GrayWrapped(const char* t) {
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
    ImGui::TextWrapped("%s", t);
    ImGui::PopStyleColor();
}

const char* kAeState[] = {"off", "converging", "converged", "locked", "limit"};

// One row of the ISP tab (config/isp_params.yaml).
struct Param {
    enum Type { Float, Int, Bool, Enum } type = Float;
    std::string key, label, dflt;
    float lo = 0, hi = 1, step = 0.01f;
    std::vector<std::string> options;
    bool live_only = false;   // no effect on the RAW simulation (AE/AWB)
};
struct ParamSection {
    std::string name;
    std::vector<Param> params;
};

std::string fmtNum(double v) {
    char b[32];
    std::snprintf(b, sizeof b, "%g", v);
    return b;
}

// An isp_config field onto the live session's config (every panel key, from
// SW ISP 0.10: the filter windows, shading limits and toe were tuning before). `k` without the
// "isp_config." prefix. False for a key this build does not know.
bool setIspField(nexell::swisp::IspConfig& c, const std::string& k, const std::string& v) {
    namespace sw = nexell::swisp;
    const bool on = v == "on" || v == "1" || v == "true";
    const float f = static_cast<float>(std::atof(v.c_str()));
    if (k == "luma_nr.enabled") c.luma_nr.enabled = on;
    else if (k == "luma_nr.strength") c.luma_nr.strength = f;
    else if (k == "luma_nr.method") c.luma_nr.method = v == "nlm" ? sw::LumaNrMethod::Nlm : sw::LumaNrMethod::Bilateral;
    else if (k == "luma_nr.radius") c.luma_nr.radius = std::atoi(v.c_str());
    else if (k == "chroma_nr.enabled") c.chroma_nr.enabled = on;
    else if (k == "chroma_nr.strength") c.chroma_nr.strength = f;
    else if (k == "chroma_nr.radius") c.chroma_nr.radius = std::atoi(v.c_str());
    else if (k == "chroma_nr.coarse_radius") c.chroma_nr.coarse_radius = std::atoi(v.c_str());
    else if (k == "sharpen.profile")
        c.sharpen.profile = v == "natural" ? sw::SharpenProfile::Natural
                          : v == "crisp"   ? sw::SharpenProfile::Crisp : sw::SharpenProfile::Off;
    else if (k == "sharpen.strength") c.sharpen.strength = f;
    else if (k == "sharpen.gain_floor") c.sharpen.gain_floor = f;
    else if (k == "tone.curve") c.tone.curve = v == "gamma" ? sw::ToneCurve::Gamma : sw::ToneCurve::Srgb;
    else if (k == "tone.gamma") c.tone.gamma = f;
    else if (k == "tone.contrast") c.tone.contrast = f;
    else if (k == "tone.lift") c.tone.lift = f;
    else if (k == "tone.toe_sigmas") c.tone.toe_sigmas = f;
    else if (k == "shading.strength") c.shading.strength = f;
    else if (k == "shading.gain_limit") c.shading.gain_limit = f;
    else if (k == "shading.high_gain_limit") c.shading.high_gain_limit = f;
    else if (k == "shading.high_gain_from_x") c.shading.high_gain_from_x = f;
    else if (k == "ccm.mode") c.ccm.mode = v == "off" ? sw::CcmMode::Off : sw::CcmMode::Sensor;
    else if (k == "awb.enabled") c.awb.enabled = on;
    else if (k == "ae.enabled") c.ae.enabled = on;
    else if (k == "ae.target") c.ae.target = f;
    else if (k == "ae.ev_stops") c.ae.ev_stops = f;
    else if (k == "ae.exposure_max_us") c.ae.exposure_max_us = std::atoi(v.c_str());
    else if (k == "ae.gain_max") c.ae.gain_max = f;
    else if (k == "ae.flicker_hz") c.ae.flicker_hz = std::atoi(v.c_str());
    else if (k == "ae.metering") c.ae.metering = v == "average" ? sw::AeMetering::Average : sw::AeMetering::Center;
    else if (k == "ae.speed") c.ae.speed = f;
    else return false;
    return true;
}

// The value of a panel key in a config, as the panel writes it. "" for a key
// setIspField() does not know.
std::string getIspField(const nexell::swisp::IspConfig& c, const std::string& k) {
    namespace sw = nexell::swisp;
    auto b = [](bool v) { return std::string(v ? "on" : "off"); };
    auto i = [](int v) { return std::to_string(v); };
    if (k == "luma_nr.enabled") return b(c.luma_nr.enabled);
    if (k == "luma_nr.strength") return fmtNum(c.luma_nr.strength);
    if (k == "luma_nr.method") return c.luma_nr.method == sw::LumaNrMethod::Nlm ? "nlm" : "bilateral";
    if (k == "luma_nr.radius") return i(c.luma_nr.radius);
    if (k == "chroma_nr.enabled") return b(c.chroma_nr.enabled);
    if (k == "chroma_nr.strength") return fmtNum(c.chroma_nr.strength);
    if (k == "chroma_nr.radius") return i(c.chroma_nr.radius);
    if (k == "chroma_nr.coarse_radius") return i(c.chroma_nr.coarse_radius);
    if (k == "sharpen.profile")
        return c.sharpen.profile == sw::SharpenProfile::Natural ? "natural"
             : c.sharpen.profile == sw::SharpenProfile::Crisp   ? "crisp" : "off";
    if (k == "sharpen.strength") return fmtNum(c.sharpen.strength);
    if (k == "sharpen.gain_floor") return fmtNum(c.sharpen.gain_floor);
    if (k == "tone.curve") return c.tone.curve == sw::ToneCurve::Gamma ? "gamma" : "srgb";
    if (k == "tone.gamma") return fmtNum(c.tone.gamma);
    if (k == "tone.contrast") return fmtNum(c.tone.contrast);
    if (k == "tone.lift") return fmtNum(c.tone.lift);
    if (k == "tone.toe_sigmas") return fmtNum(c.tone.toe_sigmas);
    if (k == "shading.strength") return fmtNum(c.shading.strength);
    if (k == "shading.gain_limit") return fmtNum(c.shading.gain_limit);
    if (k == "shading.high_gain_limit") return fmtNum(c.shading.high_gain_limit);
    if (k == "shading.high_gain_from_x") return fmtNum(c.shading.high_gain_from_x);
    if (k == "ccm.mode") return c.ccm.mode == sw::CcmMode::Off ? "off" : "sensor";
    if (k == "awb.enabled") return b(c.awb.enabled);
    if (k == "ae.enabled") return b(c.ae.enabled);
    if (k == "ae.target") return fmtNum(c.ae.target);
    if (k == "ae.ev_stops") return fmtNum(c.ae.ev_stops);
    if (k == "ae.exposure_max_us") return i(c.ae.exposure_max_us);
    if (k == "ae.gain_max") return fmtNum(c.ae.gain_max);
    if (k == "ae.flicker_hz") return i(c.ae.flicker_hz);
    if (k == "ae.metering") return c.ae.metering == sw::AeMetering::Average ? "average" : "center";
    if (k == "ae.speed") return fmtNum(c.ae.speed);
    return "";
}

// Every key getIspField() knows.
const char* const kIspKeys[] = {
    "luma_nr.enabled", "luma_nr.strength", "luma_nr.method", "luma_nr.radius", "chroma_nr.enabled",
    "chroma_nr.strength", "chroma_nr.radius", "chroma_nr.coarse_radius", "sharpen.profile", "sharpen.strength",
    "sharpen.gain_floor", "tone.curve", "tone.gamma", "tone.contrast", "tone.lift", "tone.toe_sigmas",
    "shading.strength", "shading.gain_limit", "shading.high_gain_limit", "shading.high_gain_from_x", "ccm.mode",
    "awb.enabled", "ae.enabled", "ae.target", "ae.ev_stops", "ae.exposure_max_us", "ae.gain_max", "ae.flicker_hz",
    "ae.metering", "ae.speed"};

// Two panel values the same? Numbers by value ("1.35" and "1.350"), the rest as text.
bool sameValue(const std::string& a, const std::string& b) {
    if (a == b) return true;
    char* ea = nullptr;
    char* eb = nullptr;
    const double x = std::strtod(a.c_str(), &ea), y = std::strtod(b.c_str(), &eb);
    if (a.empty() || b.empty() || *ea || *eb) return false;
    return std::fabs(x - y) <= 1e-4 * std::max(1.0, std::fabs(y));
}

// Redraw only when there is something new, as cndcam_viewer (image_viewer.cpp
// spinOnce): a new picture or depth result, input, a message from a thread, or
// every 0.1 s. Redrawing at the screen's 60 Hz regardless took GPU time from
// the ISP: 4000x3000 ran at 25-26 fps instead of 28 (measured 2026-12-02).
namespace redraw {
constexpr double kIdleS = 0.1;
constexpr int kInputFrames = 3;
std::atomic<bool> content{false};
int input_frames = kInputFrames;   // GL thread only
std::mutex wake_m;
bool wake_ok = false;              // under wake_m; glfwPostEmptyEvent is not allowed after glfwTerminate
void wake() {
    std::lock_guard<std::mutex> g(wake_m);
    if (wake_ok) glfwPostEmptyEvent();
}
void mark() {
    content = true;
    wake();
}
void onInput() { input_frames = kInputFrames; }
void installInputCallbacks(GLFWwindow* w) {   // before ImGui's, which chain to these
    glfwSetCursorPosCallback(w, [](GLFWwindow*, double, double) { onInput(); });
    glfwSetMouseButtonCallback(w, [](GLFWwindow*, int, int, int) { onInput(); });
    glfwSetScrollCallback(w, [](GLFWwindow*, double, double) { onInput(); });
    glfwSetKeyCallback(w, [](GLFWwindow*, int, int, int, int) { onInput(); });
    glfwSetCharCallback(w, [](GLFWwindow*, unsigned int) { onInput(); });
    glfwSetCursorEnterCallback(w, [](GLFWwindow*, int) { onInput(); });
    glfwSetWindowFocusCallback(w, [](GLFWwindow*, int) { onInput(); });
    glfwSetWindowSizeCallback(w, [](GLFWwindow*, int, int) { onInput(); });
    glfwSetWindowRefreshCallback(w, [](GLFWwindow*) { onInput(); });
}
} // namespace redraw

struct Setting {   // what the live session was opened over
    std::string path;   // overrides file, "" = shipped defaults
    std::string id = "base";
    std::string desc = "shipped defaults";
    Json variant;       // its keys (dotted, as the overrides file); empty = defaults
};

const int kModeW[] = {4000, 2000, 1920, 1920, 1280, 1280, 640};
const int kModeH[] = {3000, 1500, 1440, 1080, 960, 720, 480};
const int kModeMaxFps[] = {28, 30, 30, 30, 60, 60, 120};

class App {
public:
    // --start [mode]: open the live view at once; fps etc. also go to stderr every 2 s
    int autostart_mode_ = -2;   // -2 off, -1 settings.yaml's mode
    bool autostart_depth_ = false;
    std::string autostart_raw_;   // --raw <scene folder>: play it instead of the cameras
    int autocapture_frames_ = 0;  // --capture N: one capture, 5 s after the live view is up
    bool init();
    void run();
    void shutdown();

private:
    // threads -> GUI
    void onMain(std::function<void()> f) {
        {
            std::lock_guard<std::mutex> g(qm_);
            mainq_.push_back(std::move(f));
        }
        redraw::mark();
    }
    void log(const std::string& s) {
        if (autostart_mode_ > -2 && (s.rfind("[live]", 0) == 0 || s.rfind("[gui]", 0) == 0))
            std::fprintf(stderr, "%s\n", s.c_str());   // --start: the log on stderr too
        {
            std::lock_guard<std::mutex> g(lm_);
            log_.push_back(s);
            while (log_.size() > 3000) log_.pop_front();
            ++log_count_;
        }
        redraw::mark();
    }

    // the Python half
    std::vector<std::string> py(std::vector<std::string> args) const {
        std::vector<std::string> a = {"python3", "-u", "-m", "swisp_live"};
        a.insert(a.end(), args.begin(), args.end());
        return a;
    }
    void query(const std::vector<std::string>& args, std::function<void(const Json&)> done);
    bool job(const std::string& name, const std::vector<std::string>& args, std::function<void(int)> done = {});
    void refreshState();

    // camera PoC power (settings.yaml poc_script): root via sudo -n if allowed, else pkexec
    void pocRun(const std::string& cmd);
    // First use on a machine: installs the bundled scripts/cnscam_eject.sh as
    // kPocScript and its sudoers NOPASSWD rule (one pkexec password prompt),
    // then runs `cmd`.
    void pocSetup(const std::string& cmd, bool need_script);
    std::unique_ptr<gui::Proc> poc_setup_;
    void drawPocRow();
    std::unique_ptr<gui::Proc> poc_;
    std::string poc_cmd_;
    std::atomic<bool> poc_busy_{false};
    std::atomic<bool> poc_auth_{false};
    std::atomic<int> poc_state_{-1};   // -1 unknown, 0 off, 1 on

    // live
    void startLive();
    void startLiveNow();
    void applyA(const Setting& s);

    // source: the cameras or a RAW scene folder (meta.json + L_/R_ .raw or 16-bit PNG,
    // as Capture writes it and as swisp_tune datasets keep it under raw/<scene>)
    void drawSourceRow();
    void browseRaw();
    void browseConfig();
    void loadConfig();
    std::vector<std::string> recentCaptures() const;
    std::string capturesDir() const { return state_["out_dir"].str("out") + "/captures"; }
    int source_ = 0;              // 0 cameras, 1 RAW folder
    char raw_dir_[512] = "";
    int raw_sel_ = 0;
    bool raw_cycle_ = false;
    std::unique_ptr<gui::Proc> browse_;
    std::unique_ptr<gui::Proc> browse_cfg_;

    // capture (cameras): RAW pairs + meta.json + the ISP picture and settings
    void drawCaptureRow();
    void capture();
    char cap_name_[64] = "scene";
    int cap_frames_ = 10;
    std::atomic<int> cap_done_{0}, cap_total_{0};
    std::atomic<bool> capturing_{false};
    std::string last_capture_;

    // drawing
    void drawControls(ImVec2 pos, ImVec2 size);
    void drawLiveSection();
    void drawRoiSection();
    void drawIspTab();
    void drawToolbar(ImVec2 pos, ImVec2 size);
    void drawPreview(ImVec2 pos, ImVec2 size);
    void drawSystem(ImVec2 pos, ImVec2 size);
    void drawLog(ImVec2 pos, ImVec2 size);
    void magnifier(const Placed& a, const char* la, const Placed* b, const char* lb);

    // ISP tab
    void loadParams(const Json& sections);
    void panelFrom(const Json& variant);          // defaults + variant
    std::string variantJson(bool with_live) const;
    void ispChanged(const Param& p);
    // Panel keys whose value in force differs from the panel (a sensor mode's
    // limit, a value brought into range): the panel takes the value in force.
    void syncApplied(const std::vector<std::string>& keys);
    // At session open: every panel key against the config in force (in mode 0
    // the session opens with luma_nr.radius 1 where the panel says 4).
    void syncAtOpen();

    GLFWwindow* win_ = nullptr;
    Tex t_left_, t_right_, t_depth_, t_rect_, t_crop_[2];

    gui::LiveWorker live_;
    gui::LiveSnapshot snap_;
    uint64_t snap_seq_ = 0;
    bool want_depth_ = true;
    int mode_ = 2, fps_ = 30;
    Setting a_;

    std::mutex qm_;
    std::deque<std::function<void()>> mainq_;
    std::mutex lm_;
    std::deque<std::string> log_;
    size_t log_count_ = 0, log_seen_ = 0;

    Json state_;
    bool state_loaded_ = false;
    std::vector<std::unique_ptr<gui::Proc>> queries_;
    std::unique_ptr<gui::Proc> job_;
    std::string job_name_;
    std::atomic<int> job_done_{0}, job_total_{0};

    // depth ROI (depth-map pixels)
    cv::Rect roi_;
    int roi_ratio_ = -1;  // 80 60 40 20 %, -1 = the default (50 %)
    bool dragging_ = false;
    ImVec2 drag_off_;

    // view
    int top_view_ = 0;      // 0 L|R, 1 L
    int zoom_ = 2;          // 0 off, 1 x1, 2 x2, 3 x4
    bool show_depth_row_ = true;
    float depth_lo_ = (float)st::kDepthLoM, depth_hi_ = (float)st::kDepthHiM;   // cndcam_viewer's
    int range_seq_seen_ = 0;
    int grid_ = 0;
    // --start: the GUI thread's worst gap between redraws and worst texture
    // upload over the last 2 s (a stall shows here, not in the camera fps).
    // work = one redraw from the hand-overs to the end of swap: while it runs the
    // window takes no input.
    double gap_max_ms_ = 0, upload_max_ms_ = 0, work_max_ms_ = 0, swap_max_ms_ = 0;

    SysMon sys_;

    // ISP tab
    std::vector<ParamSection> params_;
    std::map<std::string, std::string> cur_;    // key -> value, every key of the tab
    bool panel_edited_ = false;    // differs from what the session was opened over
    char export_name_[64] = "manual";
    char load_path_[512] = "";
};

// --------------------------------------------------------------- python ---

void App::query(const std::vector<std::string>& args, std::function<void(const Json&)> done) {
    auto p = std::make_unique<gui::Proc>();
    gui::Proc* raw = p.get();
    const bool ok = raw->start(py(args), root(), nullptr, [this, done, args](int code, const std::string& out) {
        // The JSON is the last line that starts with '{'; anything before it is
        // a library warning.
        std::string js;
        size_t e = out.size();
        while (e > 0) {
            size_t b = out.rfind('\n', e - 1);
            b = b == std::string::npos ? 0 : b + 1;
            const std::string line = out.substr(b, e - b);
            if (!line.empty() && line[0] == '{') { js = line; break; }
            if (b == 0) break;
            e = b - 1;
        }
        std::string err;
        Json j = js.empty() ? Json() : Json::parse(js, &err);
        if (code != 0 || js.empty() || !err.empty()) {
            std::string tail = out.size() > 600 ? out.substr(out.size() - 600) : out;
            onMain([this, args, tail, code] {
                log("[gui] " + args[0] + " failed (code " + std::to_string(code) + ")\n" + tail);
            });
            j = Json();
        }
        onMain([done, j] { done(j); });
    });
    if (!ok) { log("[gui] could not run python3"); return; }
    queries_.push_back(std::move(p));
}

bool App::job(const std::string& name, const std::vector<std::string>& args, std::function<void(int)> done) {
    if (job_ && job_->running()) {
        log("[gui] busy: " + job_name_ + " -- try again when it ends");
        return false;
    }
    job_ = std::make_unique<gui::Proc>();
    job_name_ = name;
    job_done_ = 0;
    job_total_ = 0;
    log("--- " + name);
    static const std::regex prog(R"(\[sweep\] (\d+)/(\d+) )");
    const bool ok = job_->start(
        py(args), root(),
        [this](const std::string& line) {
            std::smatch m;
            if (std::regex_search(line, m, prog)) {
                job_done_ = std::stoi(m[1]);
                job_total_ = std::stoi(m[2]);
            }
            log(line);
        },
        [this, name, done](int code, const std::string&) {
            onMain([this, name, done, code] {
                log("--- " + name + (code == 0 ? " done" : " failed (code " + std::to_string(code) + ")"));
                if (done) done(code);
            });
        });
    if (!ok) log("[gui] could not run python3");
    return ok;
}

void App::refreshState() {
    query({"state"}, [this](const Json& j) {
        if (!j.isObj()) return;
        state_ = j;
        if (!state_loaded_) {
            state_loaded_ = true;
            mode_ = std::clamp(state_["settings"]["sensor_mode"].i(2), 0, 6);
            if (autostart_mode_ >= 0) mode_ = std::clamp(autostart_mode_, 0, 6);
            fps_ = std::min(state_["settings"]["fps"].i(30), kModeMaxFps[mode_]);
            if (autostart_mode_ >= 0) fps_ = kModeMaxFps[mode_];
            if (!autostart_raw_.empty()) {
                source_ = 1;
                std::snprintf(raw_dir_, sizeof raw_dir_, "%s", autostart_raw_.c_str());
                raw_cycle_ = true;
            }
            const Json& set = state_["settings"];
            if (!set["cndcam_config_used"].str().empty()) {
                const Json& d = set["depth"];
                log("[gui] startup from " + set["cndcam_config_used"].str() + " (as cndcam_viewer): " +
                    set["left"].str() + " / " + set["right"].str() + ", mode " + std::to_string(mode_) + " " +
                    std::to_string(kModeW[mode_]) + "x" + std::to_string(kModeH[mode_]) + " @ " + std::to_string(fps_) +
                    " fps, depth " + d["backend"].str() + ", " + std::to_string(d["engines"].size()) +
                    " NSDNet engines, auto open " + (set["autostart"].b() ? "on" : "off"));
            }
            for (const auto& n : set["cndcam_config_notes"].items()) log("[gui] cndcam_config: warning: " + n.str());
            if (autostart_mode_ > -2) {
                want_depth_ = autostart_depth_;
                startLive();
            } else if (set["autostart"].b()) {   // cndcam_config.yaml auto_apply
                want_depth_ = true;
                startLive();
            }
        }
        if (params_.empty()) {
            loadParams(state_["params"]);
            panelFrom(a_.variant);
        }
    });
}

// ----------------------------------------------------------------- live ---

void App::startLive() {
    // Edits made while live was off go into a file first, so the session
    // opens over what the tab shows.
    if (panel_edited_) {
        query({"write-overrides", "--variant-json", variantJson(true)}, [this](const Json& j) {
            if (j.isObj()) {
                a_.path = j["path"].str();
                a_.id = j["id"].str();
                a_.desc = j["desc"].str();
                a_.variant = j["variant"];
                panel_edited_ = false;
            }
            startLiveNow();
        });
        return;
    }
    startLiveNow();
}

void App::startLiveNow() {
    const Json& set = state_["settings"];
    st::LiveOptions o;
    o.left = set["left"].str("/dev/video101");
    o.right = set["right"].str("/dev/video100");
    o.mode = mode_;
    o.fps = std::min(fps_, kModeMaxFps[mode_]);
    o.overrides = a_.path;
    o.depth = want_depth_;
    if (source_ == 1) {
        const std::string d = raw_dir_;
        if (d.empty() || !fs::exists(d + "/meta.json")) {
            log("[gui] RAW folder: no meta.json in '" + d + "' -- pick a scene folder (Capture writes them)");
            return;
        }
        o.raw_dir = d;
        o.raw_frame = raw_cycle_ ? -1 : raw_sel_;
    }
    const Json& d = set["depth"];
    o.depth_opt.backend = d["backend"].str("nsdnet");
    o.depth_opt.engine = d["engine"].str("auto");
    o.depth_opt.models_dir = d["models_dir"].str();
    o.depth_opt.calib = d["calib"].str("eeprom");
    for (const auto& e : d["engines"].items()) {   // cndcam_config.yaml's NSDNet table
        st::EngineEntry x;
        x.baseline_mm = e["baseline_mm"].num();
        x.width = e["width"].i();
        x.height = e["height"].i();
        x.file = e["file"].str();
        o.depth_opt.engines.push_back(x);
    }
    o.depth_opt.engines_from = set["cndcam_config_used"].str("cndcam_config.yaml");
    roi_ = cv::Rect();   // the depth size may differ: the worker picks the default
    roi_ratio_ = -1;
    live_.setRoi(roi_);
    live_.setDepthRange(depth_lo_, depth_hi_);
    live_.start(o, [this](const std::string& s) { log(s); });
    syncAtOpen();   // runs once the session is open: a mode's limits show on the panel
}

void App::applyA(const Setting& s) {
    a_ = s;
    panelFrom(s.variant);
    if (!live_.running()) { log("[gui] " + s.id + " (applies when the live view starts)"); return; }
    const std::string p = s.path, id = s.id;
    live_.post([this, p, id](st::LivePipe& pipe) {
        std::string err;
        if (pipe.reopen(p, err)) log("[live] session = " + id + (p.empty() ? "  (shipped defaults)" : "  " + p));
        else log("[live] reopen failed: " + err);
    });
}

// --------------------------------------------------------------- panels ---

constexpr ImGuiWindowFlags kPanel = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                                    ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
                                    ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoSavedSettings;

void App::drawControls(ImVec2 pos, ImVec2 size) {
    ImGui::SetNextWindowPos(pos);
    ImGui::SetNextWindowSize(size);
    ImGui::Begin("controls", nullptr, kPanel);
    drawLiveSection();
    drawRoiSection();
    ImGui::Spacing();
    ImGui::SeparatorText("ISP");
    drawIspTab();
    ImGui::End();
}


// ------------------------------------------------------------- camera PoC ---

// Where the setup puts the power script: root-owned, so a NOPASSWD rule for it
// lets nobody else run code as root. /etc/sudoers.d/cnscam-poc holds the rule.
constexpr const char* kPocScript = "/usr/local/sbin/cnscam_eject.sh";
constexpr const char* kPocSudoers = "/etc/sudoers.d/cnscam-poc";

void App::pocRun(const std::string& cmd) {
    if (poc_busy_) { log("[poc] already running: " + poc_cmd_); return; }
    std::string script = state_["settings"]["poc_script"].str(kPocScript);
    if (!script.empty() && script[0] == '~') script = std::string(std::getenv("HOME") ? std::getenv("HOME") : "") + script.substr(1);
    const bool have = std::filesystem::exists(script);
    if (script == kPocScript && !(poc_ && poc_->running())) {
        // Not set up yet (a new machine): no script, or no rule to run it without a password.
        const bool rule = have && std::system(("sudo -n -l " + script + " >/dev/null 2>&1").c_str()) == 0;
        if (!have || !rule) { pocSetup(cmd, !have); return; }
    }
    if (!have) { log("[poc] script not found: " + script + "  (config/settings.yaml poc_script)"); return; }
    if (cmd == "off" && live_.running()) {
        log("[poc] stop the live view first (the script refuses while the cameras are open)");
        live_.stop();
    }
    poc_cmd_ = cmd;
    poc_busy_ = true;
    log("--- camera power " + cmd + "  (" + script + ")");
    if (!(poc_ && poc_->running())) {
        // The helper: a root shell that takes only on / off / status, one per line,
        // and answers "__POC_DONE <exit code>" after each. stdin EOF (GUI closed) ends it.
        // $2 = "sudo": the script has a sudoers NOPASSWD rule (/etc/sudoers.d/cnscam-poc), so the
        // helper stays a user shell and runs each step with `sudo -n`; else pkexec asks once for root.
        static const char* kLoop =
            "s=\"$1\"; echo __POC_READY; "
            "while IFS= read -r c; do case \"$c\" in "
            "on|off|status) if [ \"$2\" = sudo ]; then sudo -n \"$s\" \"$c\" 2>&1; else \"$s\" \"$c\" 2>&1; fi; "
            "echo \"__POC_DONE $?\";; "
            "*) echo \"__POC_DONE 2\";; esac; done";
        const std::vector<std::string> argv = {
            "sh", "-c",
            "if sudo -n -l \"$1\" >/dev/null 2>&1; then exec /bin/sh -c \"$0\" poc-helper \"$1\" sudo; "
            "else exec pkexec /bin/sh -c \"$0\" poc-helper \"$1\"; fi",
            kLoop, script};
        poc_auth_ = false;
        poc_ = std::make_unique<gui::Proc>();
        const bool ok = poc_->start(
            argv, "",
            [this](const std::string& raw) {
                std::string line = raw;
                if (auto r = line.find_last_of('\r'); r != std::string::npos) line = line.substr(r + 1);
                if (line.empty()) return;
                if (line == "__POC_READY") {
                    poc_auth_ = true;
                    onMain([this] { log("[poc] root granted -- no password prompt again until the GUI closes"); });
                    return;
                }
                if (line.rfind("__POC_DONE ", 0) == 0) {
                    const int code = std::atoi(line.c_str() + 11);
                    const std::string c = poc_cmd_;
                    poc_busy_ = false;
                    onMain([this, c, code] {
                        log("--- camera power " + c + (code == 0 ? " done" : " failed (code " + std::to_string(code) + ")"));
                    });
                    return;
                }
                static const std::regex st(R"(PoC 0x02BC = \S+ -> (on|off))");
                std::smatch m;
                if (std::regex_search(line, m, st)) poc_state_ = m[1] == "on" ? 1 : 0;
                if (line.rfind("PoC OFF", 0) == 0) poc_state_ = 0;
                if (line.rfind("PoC ON", 0) == 0) poc_state_ = 1;
                onMain([this, line] { log("[poc] " + line); });
            },
            [this](int code, const std::string&) {
                const bool had = poc_auth_;
                const bool busy = poc_busy_;
                const std::string c = poc_cmd_;
                poc_busy_ = false;
                poc_auth_ = false;
                onMain([this, had, busy, c, code] {
                    if (!had)
                        log("--- camera power " + c + ": authentication cancelled or could not run (code " + std::to_string(code) + ")");
                    else if (busy)
                        log("--- camera power " + c + ": root helper exited (code " + std::to_string(code) + ")");
                    else
                        log("[poc] root released");
                });
            },
            true);
        if (!ok) { poc_busy_ = false; log("[poc] failed to run"); return; }
    }
    if (!poc_->write(cmd + "\n")) { poc_busy_ = false; log("[poc] could not reach the root helper"); }
}

void App::pocSetup(const std::string& cmd, bool need_script) {
    const std::string src = root() + "/scripts/cnscam_eject.sh";
    if (need_script && !std::filesystem::exists(src)) { log("[poc] " + std::string(kPocScript) + " not installed, and no " + src + " to install"); return; }
    const passwd* pw = getpwuid(getuid());
    const std::string user = pw ? pw->pw_name : "";
    if (user.empty() || user.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-") != std::string::npos) {
        log("[poc] setup: cannot tell the user name");
        return;
    }
    poc_cmd_ = cmd;
    poc_busy_ = true;
    log(std::string("--- camera power setup: ") + (need_script ? "install " + std::string(kPocScript) + " and " : "") +
        "a sudoers rule (" + kPocSudoers + ") so that On / Off / Status run without a password from now on. "
        "Asking for your password once.");
    // $1 source script ("" = keep the installed one), $2 target, $3 sudoers file, $4 user.
    // The rule is checked with visudo before it goes in: a broken sudoers file locks sudo out.
    static const char* kSetup =
        "set -e; "
        "if [ -n \"$1\" ]; then install -o root -g root -m 0755 \"$1\" \"$2\"; echo \"installed $2\"; fi; "
        "t=$(mktemp); trap 'rm -f \"$t\"' EXIT; "
        "echo \"$4 ALL=(root) NOPASSWD: $2\" > \"$t\"; "
        "visudo -cqf \"$t\"; "
        "install -o root -g root -m 0440 \"$t\" \"$3\"; echo \"installed $3: $4 may run $2 without a password\"";
    const std::vector<std::string> argv = {"pkexec", "/bin/sh", "-c", kSetup, "poc-setup",
                                           need_script ? src : std::string(), kPocScript, kPocSudoers, user};
    poc_setup_ = std::make_unique<gui::Proc>();
    const bool ok = poc_setup_->start(
        argv, "",
        [this](const std::string& line) { if (!line.empty()) onMain([this, line] { log("[poc] " + line); }); },
        [this, cmd](int code, const std::string&) {
            onMain([this, cmd, code] {
                poc_busy_ = false;
                if (code != 0) {
                    log("--- camera power setup failed or cancelled (code " + std::to_string(code) + "); nothing run");
                    return;
                }
                log("--- camera power setup done");
                pocRun(cmd);
            });
        });
    if (!ok) { poc_busy_ = false; log("[poc] setup: could not run pkexec"); }
}

void App::drawPocRow() {
    const bool busy = poc_busy_;
    const int st = poc_state_;
    ImGui::TextUnformatted("Camera power (PoC)");
    ImGui::SameLine();
    if (busy) ImGui::TextColored(ImVec4(1, 0.8f, 0.3f, 1), "%s ...", poc_cmd_.c_str());
    else if (st == 1) ImGui::TextColored(ImVec4(0.5f, 0.9f, 0.5f, 1), "on");
    else if (st == 0) ImGui::TextColored(ImVec4(0.6f, 0.6f, 0.6f, 1), "off (safe to unplug)");
    else ImGui::TextDisabled("?");
    const bool cam_job = job_ && job_->running();
    ImGui::SameLine();
    ImGui::BeginDisabled(busy || cam_job);
    if (ImGui::SmallButton("On")) pocRun("on");
    ImGui::SameLine();
    if (ImGui::SmallButton("Off")) pocRun("off");
    ImGui::SameLine();
    if (ImGui::SmallButton("Status")) pocRun("status");
    ImGui::EndDisabled();
    if (poc_auth_) {
        ImGui::SameLine();
        ImGui::TextDisabled("(root held)");
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("The root helper, authorized once, stays until the GUI closes.\n"
                              "It accepts no command but on / off / status.");
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip("cnscam_eject.sh on / off / status, as root without a password.\n"
                          "First time on a machine: installs the script and its sudoers rule (asks your password once).\n"
                          "Off: unloads the driver, switches PoC off and waits about 15 s for discharge.\n"
                          "     Unplug the cameras only after 'off (safe to unplug)' shows.\n"
                          "On: loads the driver, switches PoC on and checks both cameras are found.\n"
                          "Not available while a config export is running.");
}

void App::drawLiveSection() {
    ImGui::SeparatorText("Live");
    drawPocRow();
    drawSourceRow();
    // sensor mode / fps (picked before starting; a RAW folder brings its own)
    ImGui::BeginGroup();
    ImGui::BeginDisabled(live_.running());
    if (source_ == 0) {
        char cur[48];
        std::snprintf(cur, sizeof cur, "%d  %dx%d", mode_, kModeW[mode_], kModeH[mode_]);
        ImGui::SetNextItemWidth(150);
        if (ImGui::BeginCombo("mode", cur)) {
            for (int m = 0; m < 7; ++m) {
                char b[48];
                std::snprintf(b, sizeof b, "%d  %dx%d", m, kModeW[m], kModeH[m]);
                if (ImGui::Selectable(b, m == mode_)) {
                    mode_ = m;
                    fps_ = std::min(fps_, kModeMaxFps[m]);
                }
            }
            ImGui::EndCombo();
        }
        ImGui::SameLine();
        ImGui::SetNextItemWidth(90);
        if (ImGui::InputInt("fps", &fps_)) fps_ = std::clamp(fps_, 1, kModeMaxFps[mode_]);
    }
    ImGui::EndDisabled();
    ImGui::EndGroup();
    if (live_.running() && source_ == 0 && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip("Stop to change the mode and fps; Start opens the cameras with them.");
    if (!live_.running()) {
        if (ImGui::Button("Start", ImVec2(90, 0))) startLive();
        ImGui::SameLine();
        ImGui::Checkbox("Depth", &want_depth_);
    } else {
        if (ImGui::Button("Stop", ImVec2(90, 0))) live_.stop();
        ImGui::SameLine();
        if (!live_.ready()) ImGui::TextDisabled("opening...");
        else ImGui::TextDisabled("%dx%d%s%s", live_.width(), live_.height(), live_.depthOn() ? " + depth" : "",
                                 live_.raw() ? "  (RAW)" : "");
    }
    if (live_.ready() && live_.raw()) {   // which frame of the scene
        const int n = live_.rawFrames();
        ImGui::BeginDisabled(raw_cycle_);
        ImGui::SetNextItemWidth(200);
        if (ImGui::SliderInt("frame", &raw_sel_, 0, std::max(0, n - 1))) live_.setRawFrame(raw_sel_);
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Checkbox("cycle", &raw_cycle_)) live_.setRawFrame(raw_cycle_ ? -1 : raw_sel_);
        ImGui::SameLine();
        ImGui::TextDisabled("%d / %d", snap_.stats.raw_frame, n);
    }
    drawCaptureRow();
    if (live_.ready()) {
        const gui::LiveStats& k = snap_.stats;
        const int ae = std::clamp(k.ae_state, 0, 4);
        ImGui::Text("%.1f fps   AE %s %+.2f EV%s   %.0f K", k.fps, kAeState[ae], k.ae_err,
                    k.ae_limit ? " (at limit)" : "", k.cct);
        ImGui::Text("exposure %d / %d us   gain %s / %s", k.exposure_us[0], k.exposure_us[1], fmtGain(k.gain[0]).c_str(),
                    fmtGain(k.gain[1]).c_str());
        if (live_.depthOn() && k.fill_pct >= 0)
            ImGui::Text("ROI fill %.1f %%   median %.3f m   std %.1f mm   %.0f ms", k.fill_pct, k.median_m,
                        k.spatial_mm, k.depth_ms);
    }
    std::string d = a_.desc;
    if (d.size() > 56) d = d.substr(0, 53) + "...";
    ImGui::TextDisabled("session: %s  %s", a_.id.c_str(), a_.id == "base" ? "(shipped defaults)" : d.c_str());
    if (ImGui::IsItemHovered() && !a_.path.empty()) ImGui::SetTooltip("%s\n%s", a_.desc.c_str(), a_.path.c_str());
}

void App::drawSourceRow() {
    ImGui::BeginDisabled(live_.running());
    ImGui::TextUnformatted("Source");
    ImGui::SameLine();
    ImGui::RadioButton("Cameras", &source_, 0);
    ImGui::SameLine();
    ImGui::RadioButton("RAW folder", &source_, 1);
    if (source_ == 1) {
        ImGui::SetNextItemWidth(300);
        ImGui::InputTextWithHint("##rawdir", "scene folder with meta.json", raw_dir_, sizeof raw_dir_);
        if (ImGui::IsItemHovered() && raw_dir_[0]) ImGui::SetTooltip("%s", raw_dir_);
        ImGui::SameLine();
        ImGui::BeginDisabled(browse_ && browse_->running());
        if (ImGui::Button("Browse")) browseRaw();
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::BeginCombo("##recent", "recent", ImGuiComboFlags_NoPreview | ImGuiComboFlags_HeightLarge)) {
            const auto caps = recentCaptures();
            if (caps.empty()) ImGui::TextDisabled("no captures in %s", capturesDir().c_str());
            for (const auto& c : caps)
                if (ImGui::Selectable(fs::path(c).filename().c_str())) {
                    std::snprintf(raw_dir_, sizeof raw_dir_, "%s", c.c_str());
                    raw_sel_ = 0;
                }
            ImGui::EndCombo();
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Captures made here (%s), newest first", capturesDir().c_str());
    }
    ImGui::EndDisabled();
    if (source_ == 1 && !live_.running())
        ImGui::TextDisabled("RAW: no 3A (the exposure of each frame is replayed); mode from meta.json");
}

namespace {
// zenity's answer: the last line starting with '/' (GTK may print warnings first).
std::string zenityPath(const std::string& out) {
    std::string path;
    size_t b = 0;
    while (b < out.size()) {
        size_t e = out.find('\n', b);
        if (e == std::string::npos) e = out.size();
        const std::string line = out.substr(b, e - b);
        if (!line.empty() && line[0] == '/') path = line;
        b = e + 1;
    }
    return path;
}
} // namespace

void App::browseRaw() {
    std::string start = raw_dir_[0] ? std::string(raw_dir_) : capturesDir();
    if (!start.empty() && start.back() != '/') start += '/';
    browse_ = std::make_unique<gui::Proc>();
    const bool ok = browse_->start(
        {"zenity", "--file-selection", "--directory", "--title=RAW scene folder (with meta.json)",
         "--filename=" + start},
        "", nullptr, [this](int code, const std::string& out) {
            const std::string path = zenityPath(out);
            onMain([this, code, path] {
                if (code != 0 || path.empty()) return;   // cancelled
                std::snprintf(raw_dir_, sizeof raw_dir_, "%s", path.c_str());
                raw_sel_ = 0;
                if (!fs::exists(path + "/meta.json")) log("[gui] " + path + ": no meta.json -- not a RAW scene folder");
            });
        });
    if (!ok) log("[gui] could not run zenity -- type the folder path instead");
}

void App::browseConfig() {
    std::string start = load_path_[0] ? std::string(load_path_) : state_["out_dir"].str("out") + "/";
    browse_cfg_ = std::make_unique<gui::Proc>();
    const bool ok = browse_cfg_->start(
        {"zenity", "--file-selection", "--title=Config file (overrides, usage or isp_config)",
         "--file-filter=YAML | *.yaml *.yml", "--file-filter=All files | *", "--filename=" + start},
        "", nullptr, [this](int code, const std::string& out) {
            const std::string path = zenityPath(out);
            onMain([this, code, path] {
                if (code != 0 || path.empty()) return;   // cancelled
                std::snprintf(load_path_, sizeof load_path_, "%s", path.c_str());
            });
        });
    if (!ok) log("[gui] could not run zenity -- type the file path instead");
}

// A config file (exported here, or written by hand) -> the panel, applied live.
// The library reads it as an application would (python3 -m swisp_live load ->
// swisp_live_defaults), so the panel shows what that file gives.
void App::loadConfig() {
    if (!load_path_[0]) { log("[gui] load: type or browse a config file first"); return; }
    const std::string file = load_path_;
    query({"load", "--file", file}, [this, file](const Json& j) {
        if (!j.isObj()) return;   // query() logged the failure
        if (!j["error"].isNull()) { log("[gui] load " + file + ": " + j["error"].str()); return; }
        const Json& v = j["variant"];
        int n = 0;
        for (const auto& s : params_)
            for (const auto& p : s.params) {
                const std::string want = v[p.key].isNull() ? p.dflt : v[p.key].str();
                if (cur_[p.key] != want) {
                    cur_[p.key] = want;
                    ispChanged(p);
                    ++n;
                }
            }
        log("[gui] loaded " + file + " (" + j["kind"].str() + "): " + j["id"].str() + "  " + j["desc"].str() +
            "  -- " + std::to_string(n) + " panel value(s) changed");
        for (const auto& k : j["outside_panel"].items())
            log("[gui] load: " + k.str() + " is not on the panel; not applied");
    });
}

std::vector<std::string> App::recentCaptures() const {
    std::vector<std::pair<fs::file_time_type, std::string>> v;
    std::error_code ec;
    for (const auto& e : fs::directory_iterator(capturesDir(), ec))
        if (e.is_directory(ec) && fs::exists(e.path() / "meta.json", ec))
            v.emplace_back(fs::last_write_time(e.path(), ec), e.path().string());
    std::sort(v.begin(), v.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    std::vector<std::string> out;
    for (size_t i = 0; i < v.size() && i < 30; ++i) out.push_back(v[i].second);
    return out;
}

void App::drawCaptureRow() {
    if (!live_.ready()) return;
    if (capturing_) {
        ImGui::TextColored(ImVec4(1, 0.8f, 0.3f, 1), "capturing %d / %d ...", int(cap_done_), int(cap_total_));
        return;
    }
    ImGui::BeginDisabled(live_.raw());
    ImGui::SetNextItemWidth(120);
    ImGui::InputText("##capname", cap_name_, sizeof cap_name_);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(80);
    if (ImGui::InputInt("frames", &cap_frames_)) cap_frames_ = std::clamp(cap_frames_, 1, 300);
    ImGui::SameLine();
    if (ImGui::Button("Capture")) capture();
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip(live_.raw() ? "Capture takes the cameras (not during RAW playback)."
                                      : "Saves `frames` RAW pairs (16-bit PNG) with meta.json, the ISP picture (preview_L/R.jpg)\n"
                                        "and the ISP settings in force (isp_config.yaml) to\n%s/<name>_<date>_<time>/.\n"
                                        "AE and AWB are held while it runs. Open it again with Source: RAW folder.",
                          capturesDir().c_str());
    if (!last_capture_.empty()) {
        ImGui::TextDisabled("last: %s", fs::path(last_capture_).filename().c_str());
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", last_capture_.c_str());
        ImGui::SameLine();
        if (ImGui::SmallButton("open as RAW")) {
            std::snprintf(raw_dir_, sizeof raw_dir_, "%s", last_capture_.c_str());
            source_ = 1;
            raw_sel_ = 0;
            live_.stop();
            startLive();
        }
    }
}

void App::capture() {
    std::string name;
    for (const char* c = cap_name_; *c; ++c)
        name += (std::isalnum((unsigned char)*c) || *c == '_' || *c == '-' || *c == '.') ? *c : '_';
    if (name.empty()) name = "scene";
    char ts[32];
    const std::time_t now = std::time(nullptr);
    std::strftime(ts, sizeof ts, "%Y%m%d_%H%M%S", std::localtime(&now));
    std::string dir = capturesDir() + "/" + name + "_" + ts;
    if (!fs::path(dir).is_absolute()) dir = (fs::path(root()) / dir).string();
    const int n = cap_frames_;
    cap_done_ = 0;
    cap_total_ = n;
    capturing_ = true;
    const std::string variant = variantJson(true);
    log("--- capture " + std::to_string(n) + " frames -> " + dir);
    live_.post([this, dir, n, variant](st::LivePipe& pipe) {
        std::string err;
        const bool ok = pipe.capture(dir, n, "swisp_live",
                                     [this](int i, int) { cap_done_ = i; redraw::mark(); }, err);
        if (ok) {
            // The ISP settings the frames were looked at with: the whole config in
            // force (readIspConfig() form) and the panel's changes from shipped.
            std::string e2;
            if (!nexell::swisp::writeIspConfig(dir + "/isp_config.yaml", pipe.isp()->config(), e2))
                log("[capture] isp_config.yaml: " + e2);
            std::ofstream(dir + "/isp_variant.json") << variant << "\n";
        }
        onMain([this, ok, err, dir] {
            capturing_ = false;
            if (ok) {
                last_capture_ = dir;
                log("--- capture done: " + dir);
            } else {
                log("--- capture failed: " + err);
            }
        });
    });
}

void App::drawRoiSection() {
    ImGui::SeparatorText("Depth ROI");
    const int dw = live_.depthWidth(), dh = live_.depthHeight();
    static const int ratios[] = {80, 60, 40, 20};
    for (int i = 0; i < 4; ++i) {
        if (i) ImGui::SameLine();
        char b[16];
        std::snprintf(b, sizeof b, "%d%%", ratios[i]);
        const bool sel = roi_ratio_ == i;
        if (sel) ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
        if (ImGui::Button(b, ImVec2(54, 0)) && dw > 0) {
            roi_ratio_ = i;
            const int w = dw * ratios[i] / 100, h = dh * ratios[i] / 100;
            roi_ = cv::Rect((dw - w) / 2, (dh - h) / 2, w, h);
            live_.setRoi(roi_);
        }
        if (sel) ImGui::PopStyleColor();
    }
    ImGui::SameLine();
    if (roi_.area()) ImGui::TextDisabled("%d,%d %dx%d", roi_.x, roi_.y, roi_.width, roi_.height);
    else ImGui::TextDisabled("set when depth opens");
    ImGui::TextDisabled("drag on the depth / rectified picture to move it");
}

// ---------------------------------------------------------------- ISP ---

void App::loadParams(const Json& sections) {
    params_.clear();
    for (const auto& s : sections.items()) {
        ParamSection sec;
        sec.name = s["name"].str();
        for (const auto& p : s["params"].items()) {
            Param x;
            x.key = p["key"].str();
            const std::string t = p["type"].str();
            x.type = t == "int" ? Param::Int : t == "bool" ? Param::Bool : t == "enum" ? Param::Enum : Param::Float;
            if (p["range"].size() == 2) {
                x.lo = (float)p["range"][0].num();
                x.hi = (float)p["range"][1].num();
            }
            x.step = (float)p["step"].num(0.01);
            for (const auto& o : p["options"].items()) x.options.push_back(o.str());
            x.dflt = p["default"].str();
            x.live_only = p["live"].b();
            const size_t dot = x.key.find('.');
            x.label = x.key.substr(x.key.find('.', dot + 1) + 1);
            sec.params.push_back(x);
        }
        params_.push_back(sec);
    }
}

void App::panelFrom(const Json& variant) {
    cur_.clear();
    for (const auto& s : params_)
        for (const auto& p : s.params) {
            const Json& v = variant[p.key];
            cur_[p.key] = v.isNull() ? p.dflt : v.str();
        }
    panel_edited_ = false;
}

std::string App::variantJson(bool with_live) const {
    std::string o = "{";
    for (const auto& s : params_)
        for (const auto& p : s.params) {
            if (p.live_only && !with_live) continue;
            auto it = cur_.find(p.key);
            if (it == cur_.end() || it->second == p.dflt) continue;
            const bool numeric = p.type == Param::Float || p.type == Param::Int ||
                                 (p.type == Param::Enum && !it->second.empty() &&
                                  it->second.find_first_not_of("0123456789.-") == std::string::npos);
            if (o.size() > 1) o += ", ";
            o += "\"" + p.key + "\": " + (numeric ? it->second : "\"" + st::jsonEsc(it->second) + "\"");
        }
    return o + "}";
}

void App::ispChanged(const Param& p) {
    panel_edited_ = true;
    if (!live_.ready()) return;
    const std::string k = p.key.substr(std::string("isp_config.").size()), v = cur_[p.key];
    live_.post([this, k, v](st::LivePipe& pipe) {
        nexell::swisp::IspConfig c = pipe.isp()->config();
        if (!setIspField(c, k, v)) { log("[isp] unknown key " + k); return; }
        const auto r = pipe.isp()->setConfig(c);
        std::vector<std::string> keys;
        for (const auto& a : r.adjusted) {
            log("[isp] " + a.field + ": " + a.reason);
            keys.push_back("isp_config." + a.field);
        }
        if (!keys.empty()) onMain([this, keys] { syncApplied(keys); });
    });
}

void App::syncAtOpen() {
    std::vector<std::string> keys;
    for (const char* k : kIspKeys) keys.push_back(std::string("isp_config.") + k);
    syncApplied(keys);
}

void App::syncApplied(const std::vector<std::string>& keys) {
    live_.post([this, keys](st::LivePipe& pipe) {
        if (!pipe.isp()) return;
        const nexell::swisp::IspConfig c = pipe.isp()->config();
        std::vector<std::pair<std::string, std::string>> got;
        for (const auto& k : keys) {
            const std::string v = getIspField(c, k.substr(std::string("isp_config.").size()));
            if (!v.empty()) got.emplace_back(k, v);
        }
        onMain([this, got] {
            for (const auto& [k, v] : got) {
                auto it = cur_.find(k);
                if (it == cur_.end() || sameValue(it->second, v)) continue;
                log("[gui] " + k.substr(std::string("isp_config.").size()) + ": panel " + it->second + " -> " + v +
                    " (the value in force)");
                it->second = v;
            }
        });
    });
}

void App::drawIspTab() {
    if (params_.empty()) { ImGui::TextDisabled("loading..."); return; }
    if (panel_edited_) ImGui::TextColored(ImVec4(0.5f, 0.8f, 1, 1), "edited (already live)");
    else ImGui::TextDisabled("= session values");

    if (ImGui::Button("Back to session")) {
        panelFrom(a_.variant);
        for (const auto& s : params_)
            for (const auto& p : s.params) ispChanged(p);
        panel_edited_ = false;
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("The values the live session was opened over, applied live again.");
    ImGui::SameLine();
    if (ImGui::Button("Shipped defaults")) {
        for (const auto& s : params_)
            for (const auto& p : s.params)
                if (cur_[p.key] != p.dflt) {
                    cur_[p.key] = p.dflt;
                    ispChanged(p);
                }
    }

    // export
    ImGui::SetNextItemWidth(120);
    ImGui::InputText("##name", export_name_, sizeof export_name_);
    ImGui::SameLine();
    if (ImGui::Button("Export config files")) {
        std::vector<std::string> a = {"export", "--variant-json", variantJson(true)};
        if (export_name_[0]) a.insert(a.end(), {"--name", export_name_});
        job("config export", a);
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s/<name>_overrides.yaml  (for /var/lib/nexell_swisp/overrides.yaml)\n"
                          "<name>_usage.yaml       (a usage profile)\n"
                          "<name>_isp_config.yaml  (readIspConfig() form, for setConfig())",
                          state_["out_dir"].str("out").c_str());

    // load
    ImGui::SetNextItemWidth(220);
    ImGui::InputTextWithHint("##load", "config file to load", load_path_, sizeof load_path_);
    ImGui::SameLine();
    ImGui::BeginDisabled(browse_cfg_ && browse_cfg_->running());
    if (ImGui::Button("Browse##cfg")) browseConfig();
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button("Load config file")) loadConfig();
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Puts the panel at what the file gives, read as an application reads it, and applies it live:\n"
                          "<name>_overrides.yaml  over the shipped settings (as /var/lib/nexell_swisp/overrides.yaml)\n"
                          "<name>_usage.yaml      in place of the shipped usage profile\n"
                          "<name>_isp_config.yaml through readIspConfig() over the shipped settings\n"
                          "The kind is told from the file: no 'version:' = isp_config, *_usage.yaml = usage.");
    ImGui::Separator();

    ImGui::BeginChild("isp_params", ImVec2(0, 0));
    for (auto& sec : params_) {
        if (!ImGui::CollapsingHeader(sec.name.c_str(), ImGuiTreeNodeFlags_DefaultOpen)) continue;
        for (auto& p : sec.params) {
            ImGui::PushID(p.key.c_str());
            std::string& v = cur_[p.key];
            const bool changed_from_default = v != p.dflt;
            bool ch = false;
            ImGui::BeginGroup();   // the control and its name: one hover area for the tooltip
            ImGui::SetNextItemWidth(200);
            switch (p.type) {
            case Param::Float: {
                float f = (float)std::atof(v.c_str());
                const char* fmt = p.step >= 1 ? "%.0f" : p.step >= 0.1f ? "%.1f" : p.step >= 0.01f ? "%.2f" : "%.3f";
                if (ImGui::SliderFloat("##v", &f, p.lo, p.hi, fmt)) {
                    f = std::round(f / p.step) * p.step;
                    v = fmtNum(f);
                    ch = true;
                }
                break;
            }
            case Param::Int: {
                int i = std::atoi(v.c_str());
                if (ImGui::SliderInt("##v", &i, (int)p.lo, (int)p.hi)) {
                    v = std::to_string(i);
                    ch = true;
                }
                break;
            }
            case Param::Bool: {
                bool b = v == "on" || v == "1" || v == "true";
                if (ImGui::Checkbox("##v", &b)) {
                    v = b ? "on" : "off";
                    ch = true;
                }
                break;
            }
            case Param::Enum: {
                if (ImGui::BeginCombo("##v", v.c_str())) {
                    for (const auto& o : p.options)
                        if (ImGui::Selectable(o.c_str(), o == v)) {
                            v = o;
                            ch = true;
                        }
                    ImGui::EndCombo();
                }
                break;
            }
            }
            if (ch) ispChanged(p);
            ImGui::SameLine();
            const ImVec4 col = changed_from_default ? ImVec4(0.5f, 0.8f, 1, 1) : ImGui::GetStyleColorVec4(ImGuiCol_Text);
            ImGui::TextColored(col, "%s", p.label.c_str());
            ImGui::EndGroup();
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip))
                ImGui::SetTooltip("%s\nshipped %s\napplies live at once", p.key.c_str(), p.dflt.c_str());
            if (changed_from_default) {
                ImGui::SameLine();
                if (ImGui::SmallButton("default")) {
                    v = p.dflt;
                    ispChanged(p);
                }
            }
            ImGui::PopID();
        }
    }
    ImGui::TextDisabled("Every value applies live (setConfig).  Blue name = differs from shipped.");
    ImGui::EndChild();
}

void App::drawToolbar(ImVec2 pos, ImVec2 size) {
    ImGui::SetNextWindowPos(pos);
    ImGui::SetNextWindowSize(size);
    ImGui::Begin("toolbar", nullptr, kPanel | ImGuiWindowFlags_NoScrollbar);
    ImGui::Text("top");
    ImGui::SameLine();
    ImGui::RadioButton("L | R", &top_view_, 0);
    ImGui::SameLine();
    ImGui::RadioButton("L", &top_view_, 1);
    ImGui::SameLine(0, 24);
    ImGui::Checkbox("depth row", &show_depth_row_);
    ImGui::SameLine(0, 24);
    static const char* zm[] = {"magnifier off", "magnifier x1", "magnifier x2", "magnifier x4"};
    ImGui::SetNextItemWidth(120);
    ImGui::Combo("##zoom", &zoom_, zm, 4);
    ImGui::SameLine(0, 24);
    static const char* gr[] = {"grid off", "2x2", "3x3", "4x4"};
    ImGui::SetNextItemWidth(90);
    ImGui::Combo("##grid", &grid_, gr, 4);
    ImGui::SameLine(0, 24);
    ImGui::SetNextItemWidth(160);
    if (live_.rangeSeq() != range_seq_seen_) {   // depth opened: the baseline's range, as cndcam_viewer
        range_seq_seen_ = live_.rangeSeq();
        depth_lo_ = (float)live_.depthLo();
        depth_hi_ = (float)live_.depthHi();
    }
    if (ImGui::DragFloatRange2("depth m", &depth_lo_, &depth_hi_, 0.01f, 0.05f, 10.f, "%.2f", "%.2f"))
        live_.setDepthRange(depth_lo_, depth_hi_);
    ImGui::End();
}

void App::magnifier(const Placed& a, const char* la, const Placed* b, const char* lb) {
    const ImVec2 m = ImGui::GetIO().MousePos;
    const Placed* hit = zoom_ ? (a.contains(m) ? &a : (b && b->contains(m) ? b : nullptr)) : nullptr;
    if (!hit || !ImGui::IsWindowHovered()) {
        live_.setMagnifier(false, 0, 0);
        return;
    }
    // The worker cuts a full-resolution square around this point from the
    // device pictures (a frame behind the cursor); the screen textures are
    // only a scaled-down copy.
    const ImVec2 px = hit->toImg(m);
    live_.setMagnifier(true, (int)px.x, (int)px.y);
    const float k = zoom_ == 1 ? 1.f : zoom_ == 2 ? 2.f : 4.f;
    const float view = 300;
    const float half = view / k / 2;
    auto one = [&](const Tex& t, const char* label) {
        ImGui::BeginGroup();
        ImGui::TextUnformatted(label);
        if (!t.valid()) {
            ImGui::Dummy(ImVec2(view, view));
        } else {
            const float cx = std::clamp(px.x, (float)t.x0 + half, (float)t.x0 + t.w - half);
            const float cy = std::clamp(px.y, (float)t.y0 + half, (float)t.y0 + t.h - half);
            ImGui::Image(texId(t.id), ImVec2(view, view),
                         ImVec2((cx - half - t.x0) / t.w, (cy - half - t.y0) / t.h),
                         ImVec2((cx + half - t.x0) / t.w, (cy + half - t.y0) / t.h));
        }
        ImGui::EndGroup();
    };
    ImGui::BeginTooltip();
    one(t_crop_[0], la);
    if (b) {
        ImGui::SameLine();
        one(t_crop_[1], lb);
    }
    ImGui::TextDisabled("(%d, %d)  x%g  source pixels", (int)px.x, (int)px.y, k);
    ImGui::EndTooltip();
}

void App::drawPreview(ImVec2 pos, ImVec2 size) {
    ImGui::SetNextWindowPos(pos);
    ImGui::SetNextWindowSize(size);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::Begin("preview", nullptr, kPanel | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p0 = pos, p1(pos.x + size.x, pos.y + size.y);
    const bool depth_row = show_depth_row_ && live_.depthOn();
    const float split = depth_row ? p0.y + size.y * 0.56f : p1.y;
    const float gap = 4;

    if (!live_.ready()) {
        const char* msg = live_.running() ? "opening the cameras..." : "live view off -- press Start on the left";
        const ImVec2 ts = ImGui::CalcTextSize(msg);
        dl->AddRectFilled(p0, p1, IM_COL32(18, 18, 18, 255));
        dl->AddText(ImVec2(p0.x + (size.x - ts.x) / 2, p0.y + (size.y - ts.y) / 2), IM_COL32(140, 140, 140, 255), msg);
        ImGui::End();
        ImGui::PopStyleVar();
        return;
    }

    // top: L|R or L
    Placed ta, tb;
    const bool two = top_view_ == 0;
    const char* la = "L";
    const char* lb = "R";
    if (two) {
        const float mid = p0.x + size.x / 2;
        ta = drawFit(dl, t_left_, p0, ImVec2(mid - gap / 2, split - gap / 2), la);
        tb = drawFit(dl, t_right_, ImVec2(mid + gap / 2, p0.y), ImVec2(p1.x, split - gap / 2), lb);
    } else {
        ta = drawFit(dl, t_left_, p0, ImVec2(p1.x, split - gap / 2), la);
    }
    {   // stage the top pictures no larger than they are drawn
        const float fb = ImGui::GetIO().DisplayFramebufferScale.x;
        float wmax = 0;
        for (const Placed* p : {&ta, &tb})
            if (p->ok) wmax = std::max(wmax, p->p1.x - p->p0.x);
        if (wmax > 0) live_.setShowWidth(int(wmax * (fb > 0 ? fb : 1)));
    }
    if (grid_) {
        const int n = grid_ + 1;
        for (const Placed* p : {&ta, &tb}) {
            if (!p->ok) continue;
            for (int i = 1; i < n; ++i) {
                const float x = p->p0.x + (p->p1.x - p->p0.x) * i / n, y = p->p0.y + (p->p1.y - p->p0.y) * i / n;
                dl->AddLine(ImVec2(x, p->p0.y), ImVec2(x, p->p1.y), IM_COL32(255, 255, 255, 70));
                dl->AddLine(ImVec2(p->p0.x, y), ImVec2(p->p1.x, y), IM_COL32(255, 255, 255, 70));
            }
        }
    }

    // bottom: depth | rectified L, ROI drag on either
    if (depth_row) {
        const float mid = p0.x + size.x / 2;
        const Placed pd = drawFit(dl, t_depth_, ImVec2(p0.x, split + gap / 2), ImVec2(mid - gap / 2, p1.y), "depth");
        const Placed pr =
            drawFit(dl, t_rect_, ImVec2(mid + gap / 2, split + gap / 2), p1, "rectified L (depth ROI frame)");
        const ImVec2 m = ImGui::GetIO().MousePos;
        for (const Placed* p : {&pd, &pr}) {
            if (!p->ok || roi_.area() == 0) continue;
            dl->AddRect(p->toScr(roi_.x, roi_.y), p->toScr(roi_.x + roi_.width, roi_.y + roi_.height),
                        IM_COL32(60, 255, 90, 255), 0, 0, 2);
        }
        const Placed* hit = pd.contains(m) ? &pd : pr.contains(m) ? &pr : nullptr;
        if (hit && ImGui::IsWindowHovered()) {
            const ImVec2 q = hit->toImg(m);
            if (ImGui::IsMouseClicked(0)) {
                dragging_ = true;
                const bool inside = q.x >= roi_.x && q.y >= roi_.y && q.x < roi_.br().x && q.y < roi_.br().y;
                drag_off_ = inside ? ImVec2(q.x - roi_.x, q.y - roi_.y) : ImVec2(roi_.width / 2.f, roi_.height / 2.f);
            }
            if (hit == &pd && !snap_.depth16.empty() && !dragging_) {
                const int x = std::clamp((int)q.x, 0, snap_.depth16.cols - 1),
                          y = std::clamp((int)q.y, 0, snap_.depth16.rows - 1);
                const uint16_t z = snap_.depth16.at<uint16_t>(y, x);
                if (z) ImGui::SetTooltip("(%d, %d)  %.3f m", x, y, z * snap_.depth_scale);
                else ImGui::SetTooltip("(%d, %d)  no depth", x, y);
            }
        }
        if (dragging_) {
            if (!ImGui::IsMouseDown(0)) {
                dragging_ = false;
            } else {
                const Placed* ref = pd.ok ? &pd : &pr;
                if (ref->ok) {
                    const ImVec2 q = ref == &pd && !pd.contains(m) && pr.contains(m) ? pr.toImg(m) : ref->toImg(m);
                    const int dw = live_.depthWidth(), dh = live_.depthHeight();
                    roi_.x = std::clamp((int)(q.x - drag_off_.x), 0, std::max(0, dw - roi_.width));
                    roi_.y = std::clamp((int)(q.y - drag_off_.y), 0, std::max(0, dh - roi_.height));
                    live_.setRoi(roi_);
                }
            }
        }
    }
    if (!dragging_) magnifier(ta, la, two ? &tb : nullptr, lb);
    else live_.setMagnifier(false, 0, 0);
    ImGui::End();
    ImGui::PopStyleVar();
}

void App::drawSystem(ImVec2 pos, ImVec2 size) {
    ImGui::SetNextWindowPos(pos);
    ImGui::SetNextWindowSize(size);
    ImGui::Begin("system", nullptr, kPanel);
    sys_.update();
    ImGui::SeparatorText("system");
    ImGui::Text("CPU %s   GPU %s", sys_.cpu < 0 ? "-" : (std::to_string((int)sys_.cpu) + " %").c_str(),
                sys_.gpu < 0 ? "-" : (std::to_string((int)sys_.gpu) + " %").c_str());
    ImGui::Text("memory %s / %s", fmtBytes(sys_.mem_used).c_str(), fmtBytes(sys_.mem_total).c_str());
    ImGui::TextDisabled("output %s", state_["out_dir"].str("out").c_str());
    if (job_ && job_->running()) ImGui::TextColored(ImVec4(0.5f, 0.8f, 1, 1), "job: %s", job_name_.c_str());
    ImGui::End();
}

void App::drawLog(ImVec2 pos, ImVec2 size) {
    ImGui::SetNextWindowPos(pos);
    ImGui::SetNextWindowSize(size);
    ImGui::Begin("log", nullptr, kPanel);
    std::lock_guard<std::mutex> g(lm_);
    ImGuiListClipper clip;
    clip.Begin((int)log_.size());
    while (clip.Step())
        for (int i = clip.DisplayStart; i < clip.DisplayEnd; ++i) {
            const std::string& s = log_[i];
            if (s.find("warning") != std::string::npos || s.find("WARN") != std::string::npos)
                ImGui::TextColored(ImVec4(1, 0.75f, 0.3f, 1), "%s", s.c_str());
            else if (s.find("failed") != std::string::npos || s.find("error") != std::string::npos ||
                s.find("Error") != std::string::npos || s.find("Traceback") != std::string::npos)
                ImGui::TextColored(ImVec4(1, 0.5f, 0.45f, 1), "%s", s.c_str());
            else if (s.rfind("---", 0) == 0)
                ImGui::TextColored(ImVec4(0.5f, 0.8f, 1, 1), "%s", s.c_str());
            else
                ImGui::TextUnformatted(s.c_str());
        }
    if (log_count_ != log_seen_) {
        log_seen_ = log_count_;
        ImGui::SetScrollHereY(1.0f);
    }
    ImGui::End();
}

// ----------------------------------------------------------------- main ---

bool App::init() {
    if (!glfwInit()) {
        std::fprintf(stderr, "glfwInit failed\n");
        return false;
    }
    glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 3);
    glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 0);
    win_ = glfwCreateWindow(1680, 1000, "swisp_live - Nexell SW ISP live tuner", nullptr, nullptr);
    if (!win_) {
        std::fprintf(stderr, "glfwCreateWindow failed -- needs a display (DISPLAY=:0)\n");
        glfwTerminate();
        return false;
    }
    glfwMakeContextCurrent(win_);
    glfwSwapInterval(1);
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    ImGui::StyleColorsDark();
    ImGui::GetStyle().FrameRounding = 3;
    // Korean labels need a font that has them.
    const char* fonts[] = {"/usr/share/fonts/truetype/nanum/NanumGothic.ttf",
                           "/usr/share/fonts/truetype/nanum/NanumBarunGothic.ttf"};
    bool font = false;
    // Korean, plus the Greek and symbols the panels print (σ Σ ↑ ↓ ∩ ≥ ★ ·).
    static ImVector<ImWchar> ranges;
    if (ranges.empty()) {
        ImFontGlyphRangesBuilder b;
        b.AddRanges(io.Fonts->GetGlyphRangesKorean());
        static const ImWchar extra[] = {0x0370, 0x03FF, 0x2190, 0x21FF, 0x2200, 0x22FF, 0x2500, 0x25FF,
                                        0x2600, 0x26FF, 0};
        b.AddRanges(extra);
        b.BuildRanges(&ranges);
    }
    for (const char* f : fonts)
        if (fs::exists(f) && io.Fonts->AddFontFromFileTTF(f, 16.0f, nullptr, ranges.Data)) {
            font = true;
            break;
        }
    if (!font) io.Fonts->AddFontDefault();
    redraw::installInputCallbacks(win_);
    {
        std::lock_guard<std::mutex> g(redraw::wake_m);
        redraw::wake_ok = true;
    }
    live_.setNotify(redraw::mark);
    ImGui_ImplGlfw_InitForOpenGL(win_, true);
    ImGui_ImplOpenGL3_Init("#version 130");
    t_left_.init(true);
    t_right_.init(true);
    t_crop_[0].init(true);
    t_crop_[1].init(true);
    t_depth_.init(true);
    t_rect_.init(true);
    log(std::string("[gui] libswisp_tuning_tool ") + SWISP_LIVE_VERSION + "  (" + root() + ")  Nexell SW ISP " +
        NEXELL_SWISP_VERSION_STRING);
    refreshState();
    return true;
}

void App::run() {
    double last_render = 0;
    while (!glfwWindowShouldClose(win_)) {
        const auto due = [&] {
            return redraw::input_frames > 0 || redraw::content.load() ||
                   glfwGetTime() - last_render >= redraw::kIdleS;
        };
        if (!due()) glfwWaitEventsTimeout(std::max(redraw::kIdleS - (glfwGetTime() - last_render), 0.0));
        else glfwPollEvents();
        if (!due()) continue;
        // Lowered before the hand-overs are read: one landing from here on is
        // taken below or raises the flag again.
        redraw::content = false;
        const auto t_work = st::Clock::now();
        if (last_render > 0) gap_max_ms_ = std::max(gap_max_ms_, (glfwGetTime() - last_render) * 1000);
        last_render = glfwGetTime();
        if (redraw::input_frames > 0) --redraw::input_frames;
        {
            std::deque<std::function<void()>> q;
            {
                std::lock_guard<std::mutex> g(qm_);
                q.swap(mainq_);
            }
            for (auto& f : q) f();
        }
        // finished one-shot processes
        queries_.erase(std::remove_if(queries_.begin(), queries_.end(),
                                      [](const std::unique_ptr<gui::Proc>& p) {
                                          if (p->running()) return false;
                                          p->wait();
                                          return true;
                                      }),
                       queries_.end());

        if (autocapture_frames_ > 0 && live_.ready() && !live_.raw()) {
            static auto since = st::Clock::now();
            if (st::msSince(since) > 5000) {
                cap_frames_ = autocapture_frames_;
                autocapture_frames_ = 0;
                capture();
            }
        }
        if (autostart_mode_ > -2 && live_.ready()) {   // --start: numbers on stderr too
            static auto last = st::Clock::now();
            if (st::msSince(last) > 2000) {
                last = st::Clock::now();
                std::fprintf(stderr, "[fps] live %.1f  depth %.1f ms (%.1f fps)  ROI fill %.1f%% median %.3f m  exp %d us gain %d  "
                             "gui %.0f  gap max %.0f ms  work max %.1f ms (upload %.1f, swap %.1f)\n",
                             snap_.stats.fps, snap_.stats.depth_ms, snap_.stats.depth_fps, snap_.stats.fill_pct,
                             snap_.stats.median_m, snap_.stats.exposure_us[0], snap_.stats.gain[0], ImGui::GetIO().Framerate,
                             gap_max_ms_, work_max_ms_, upload_max_ms_, swap_max_ms_);
                gap_max_ms_ = upload_max_ms_ = work_max_ms_ = swap_max_ms_ = 0;
            }
        }
        if (live_.running() && live_.snapshot(snap_, snap_seq_)) {
            snap_seq_ = snap_.seq;
            if (!snap_.depth_color.empty()) t_depth_.upload(snap_.depth_color, snap_.depth16.cols, snap_.depth16.rows);
            if (!snap_.rect_left.empty()) t_rect_.upload(snap_.rect_left, snap_.depth16.cols, snap_.depth16.rows);
            if (roi_.area() == 0 && live_.depthOn()) roi_ = live_.roi();
        }
        live_.setDepthView(show_depth_row_);
        live_.setSecond(top_view_ == 0 ? 1 : 0);
        const auto t_up = st::Clock::now();
        if (live_.running()) {
            t_left_.fromGpu(live_.top(0));
            t_right_.fromGpu(live_.top(1));
            for (int i = 0; i < 2; ++i) t_crop_[i].fromGpu(live_.crop(i));
        }
        upload_max_ms_ = std::max(upload_max_ms_, st::msSince(t_up));

        ImGui_ImplOpenGL3_NewFrame();
        ImGui_ImplGlfw_NewFrame();
        ImGui::NewFrame();
        const ImVec2 d = ImGui::GetIO().DisplaySize;
        const float left_w = 470, bottom_h = 150, tool_h = 36;
        drawControls(ImVec2(0, 0), ImVec2(left_w, d.y - bottom_h));
        drawToolbar(ImVec2(left_w, 0), ImVec2(d.x - left_w, tool_h));
        drawPreview(ImVec2(left_w, tool_h), ImVec2(d.x - left_w, d.y - bottom_h - tool_h));
        drawSystem(ImVec2(0, d.y - bottom_h), ImVec2(left_w, bottom_h));
        drawLog(ImVec2(left_w, d.y - bottom_h), ImVec2(d.x - left_w, bottom_h));
        ImGui::Render();
        int fw, fh;
        glfwGetFramebufferSize(win_, &fw, &fh);
        glViewport(0, 0, fw, fh);
        glClearColor(0.08f, 0.08f, 0.08f, 1);
        glClear(GL_COLOR_BUFFER_BIT);
        ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
        const auto t_swap = st::Clock::now();
        glfwSwapBuffers(win_);
        swap_max_ms_ = std::max(swap_max_ms_, st::msSince(t_swap));
        work_max_ms_ = std::max(work_max_ms_, st::msSince(t_work));
    }
}

void App::shutdown() {
    live_.stop();
    {
        std::lock_guard<std::mutex> g(redraw::wake_m);
        redraw::wake_ok = false;
    }
    for (int i = 0; i < 2; ++i) {
        live_.top(i).releaseGl();
        live_.crop(i).releaseGl();
    }
    if (job_ && job_->running()) {
        std::fprintf(stderr, "[gui] stopping job: %s\n", job_name_.c_str());
        job_->terminate();
    }
    job_.reset();
    queries_.clear();
    ImGui_ImplOpenGL3_Shutdown();
    ImGui_ImplGlfw_Shutdown();
    ImGui::DestroyContext();
    glfwDestroyWindow(win_);
    glfwTerminate();
}

} // namespace

int main(int argc, char** argv) {
    // The ISP imports the capture buffers through EGL. On an X server that is
    // not NVIDIA's (Xvfb, xrdp) the default EGL display is that server's and
    // the import fails, which drops a 4000x3000 pair from 28 to 9 fps. The
    // device platform does not depend on the X server. GLFW draws with GLX.
    setenv("EGL_PLATFORM", "device", 0);
    App app;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--start") {
            app.autostart_mode_ = -1;
            if (i + 1 < argc && std::isdigit((unsigned char)argv[i + 1][0])) app.autostart_mode_ = std::atoi(argv[++i]);
        } else if (a == "--depth") {
            app.autostart_depth_ = true;
        } else if (a == "--capture" && i + 1 < argc) {
            app.autocapture_frames_ = std::max(1, std::atoi(argv[++i]));
            if (app.autostart_mode_ == -2) app.autostart_mode_ = -1;
        } else if (a == "--raw" && i + 1 < argc) {
            app.autostart_raw_ = argv[++i];
            if (app.autostart_mode_ == -2) app.autostart_mode_ = -1;
        }
    }
    if (!app.init()) return 1;
    app.run();
    app.shutdown();
    return 0;
}
