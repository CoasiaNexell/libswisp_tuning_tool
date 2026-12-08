# libswisp_tuning_tool

Tune the Nexell SW ISP on the live S5K3LU stereo picture (with depth), and export
the settings you like as nexell_swisp config files.

![swisp_tuning_tool](docs/img/live_depth.png)

**Using it:** see the [User Guide](docs/USER_GUIDE.md). **Testing it:** [Test Cases](docs/TEST_CASES.md).

It started as the swisp_tune GUI from `~/nexell_isp_iqv_validation`, without its datasets, sweeps,
results, A/B compare and wedge ROI. It keeps RAW capture and RAW playback.

## Build and run

```bash
git clone https://github.com/CoasiaNexell/libswisp_tuning_tool.git ~/libswisp_tuning_tool
cd ~/libswisp_tuning_tool
cmake -S native -B build && cmake --build build -j$(nproc)
DISPLAY=:0 ./build/swisp_tuning_tool
```

Requirements:

- `libnexell-swisp` 0.10 (the installed package). CMake requires 0.10 (`find_package(nexell_swisp 0.10)`), and the build stops on any other version.
- libcndcam in `/usr/local`: core, rectify, calibstore and calcdepth.
- OpenCV 4.10 in `/usr/local`. The system OpenCV 4.5 must not be mixed in.
- The system glfw3, and CUDA (arch 87, Orin).
- ImGui v1.91.8. The build uses `~/cndcam_validation_tool/build/_deps/imgui-src` if it is there, and downloads it otherwise.
- python3 with PyYAML.

### Command line

| Command | What it does |
|---|---|
| `swisp_tuning_tool` | The window. Press **Start** to open the cameras. |
| `swisp_tuning_tool --start [mode] [--depth]` | Opens the live view at once, in sensor mode `mode` at its top fps. It also prints fps, depth time, ROI, exposure and the GUI thread's worst redraw time to stderr every 2 s. |
| `swisp_tuning_tool --raw <scene> [--depth]` | Plays a RAW scene folder (`meta.json` + `L_/R_*.raw`, or 16-bit PNG pairs) instead of the cameras. |
| `swisp_tuning_tool --start [mode] --capture N` | Captures N frames once, 5 s after the live view is up (to `out/captures/`). |
| `swisp_live_defaults <file> [--overrides f] [--usage f] [--isp-config f]` | Writes the ISP settings a session opens with (`IspSession::defaultConfig()`) in `readIspConfig()` form. No option: the shipped settings, which the ISP panel reads through it. With an exported file: what an application opens with that file, to check it without installing it. |
| `swisp_live_bench --mode 0 --fps 28 [--depth] [--engine f]` | Times each stage of the live loop with no window: ISP, display staging and depth. |
| `python3 -m swisp_live export --variant-json '{...}' --name n [--out dir]` | Writes the config files from the command line. |
| `python3 -m swisp_live load --file f [--kind auto\|overrides\|usage\|isp-config]` | The panel values a config file gives, as JSON (what **Load config file** runs). |

## Package

```bash
packaging/build_deb.sh            # -> dist/libswisp-tuning-tool_<VERSION>_arm64.deb
sudo dpkg -i dist/libswisp-tuning-tool_0.1.0_arm64.deb
swisp_tuning_tool
```

- The version is in `VERSION`. Pass another as the first argument to override it.
- It installs to `/opt/libswisp_tuning_tool`, with `/usr/bin/swisp_tuning_tool` and a desktop entry.
- It depends on `libnexell-swisp` 0.10.x and the Ubuntu/L4T packages it links: `libglfw3`, `libopengl0`, `cuda-cudart-12-6`, `python3-yaml`.
- Not in the package, so it can't depend on them:
  - libcndcam and OpenCV 4.10 in `/usr/local`. `postinst` warns when one is missing.
  - The depth models: libcndcam installs them with `/usr/local/etc/cndcam/cndcam_config.yaml`, which the tool reads by default. Another config: `cndcam_config` in `~/.config/swisp_live/settings.yaml`.
- Output (exports, captures) goes to `~/swisp_live/out`.

## Layout

```
native/              C++ (build/swisp_tuning_tool, swisp_live_bench, swisp_live_defaults)
  live_pipe.*          cameras -> SW ISP (3A running)
  v4l2_stereo.*        video100/101 RAW stereo capture + sensor controls
  depth_stage.*        calibration -> cndcam::StereoPipeline (rectifyStage / depthStage)
  common.*             session open, depth colour map, depth display range
  gui/                 GLFW + ImGui window, live worker, GPU display path
  bench.cpp            swisp_live_bench
swisp_live/          Python half, run by the GUI: state / write-overrides / export
config/              settings.yaml (cameras, depth, output), isp_params.yaml (the ISP panel)
docs/                USER_GUIDE.md, screenshots
packaging/           build_deb.sh
VERSION              package version
out/                 exported files and captures (not in git)
```

The camera, ISP and depth code (`native/*.cpp`) started as a copy of swisp_tune's.

## Threads

The threads are split the way cndcam_viewer splits them (`apps/session/cns_session.cpp`, `cndcam_imageviewer`).

```
capture thread   grab -> ISP (GPU) -> display downscale on the GPU, to the size it is drawn,
                       written as BGRA straight into pinned host memory
                       -> rectify on the GPU, reading the ISP output in place
                              |  two slots; while both are taken, depth skips the frame
depth thread                  v  depthStage -> copy to host -> colour map, ROI statistics,
                                 display-sized BGRA copies
GUI thread       redraws only on a new picture, on input, or every 0.1 s; no CUDA call,
                 copies only screen-sized BGRA pictures into textures
```

Measured on 2026-12-02 (Orin Nano):

| Case | Before the split | After |
|---|---|---|
| 4000x3000, depth off | 25–26 fps | 28 fps |
| 1920x1440 + depth, live | 10.9 fps | 30 fps |
| 1920x1440 + depth, depth results | 10.9 fps | 10–13 fps |

Viewer stalls under GPU load (2026-12-03, 1920x1440 + depth, a second program keeping the GPU busy):

| | GUI thread, worst redraw | of it: picture upload |
|---|---|---|
| Before | 31–34 ms, every frame | 18–26 ms (waited for its own CUDA kernel, then copied full-size BGR) |
| After | 20–21 ms | 1–2 ms |

The rest is mostly the GL driver waiting for the 60 Hz display (16.7 ms). With the GPU fully loaded at 4000x3000, the camera rate drops to 14 fps. The window keeps responding.

Two causes of the earlier fps loss:

- **Depth inline.** Depth used to run inside the capture loop, through host copies.
- **Constant redraw.** The GUI used to redraw at 60 Hz regardless, which took GPU time from the ISP.

## Depth

- **Startup and engine: cndcam_viewer's `cndcam_config.yaml`.** `settings.yaml` `cndcam_config` names it (default: `/usr/local/etc/cndcam/cndcam_config.yaml`, the copy libcndcam installs; its engines are in `/usr/local/lib/cndcam/models`). What cndcam_viewer starts with, the tool starts with:
  - the cameras (`left_camera`, `right_camera`)
  - the capture size and fps, as the sensor mode
  - the depth engine (`nsdnet` / `sgbm`)
  - `auto_apply` (open the cameras at start)
  - the NSDNet engine table. `engine: auto` uses it the way cndcam_viewer does: the group nearest the calibration's baseline (within 15 mm), then the line for the rectified size exactly. A size with no line gets no depth, with the same message.
  - With the current file: 2000x1500 and 1920x1440 use 960x720_large, 1920x1080 uses 960x540_large, 1280x960 uses 640x480_small. 4000x3000, 1280x720 and 640x480 have no depth.
  - Without the file (`cndcam_config: ""`), `settings.yaml` decides, and `auto` falls back to a fixed rule over `models_dir`.
  - The ISP: cndcam_viewer opens over `/var/lib/nexell_swisp/overrides.yaml` when that file exists. This tool does not, since it is the tool that writes that file; it starts from the shipped defaults.
- **NSDNet input.** ImageNet mean/std normalization, RGB order, as cndcam_viewer.
- **Display colour range.** Taken from the calibration baseline, as cndcam_viewer: 0.19–2.83 m for 60 mm and 0.07–0.94 m for 20 mm.

## License

libswisp_tuning_tool is licensed under the [Apache License 2.0](LICENSE); see also [NOTICE](NOTICE).

What it links or fetches keeps its own license:

- The Nexell SW ISP (`libnexell-swisp`): a proprietary binary package of CoAsia Nexell.
- libcndcam: Apache License 2.0.
- Dear ImGui (fetched at build time): MIT.
