# libswisp_tuning_tool — User Guide

libswisp_tuning_tool shows the stereo camera live through the Nexell SW ISP.

1. Change ISP settings and see the effect on the picture (and on depth) right away.
2. When you like the result, write it out as config files that nexell_swisp applications load.

3. Capture RAW scenes from the cameras, and play a RAW scene back instead of the cameras to tune on the same picture again.

---

## 1. Before you start

- Close **cndcam-viewer** and any other program that uses the cameras. Only one program can open `/dev/video100` and `/dev/video101` at a time.
- The cameras must be powered (PoC on). You can switch the power from inside the tool (see 3.1).
- Run the tool on the Jetson's own screen (`DISPLAY=:0`).

Installed from the package (`libswisp-tuning-tool_<version>_arm64.deb`):

```bash
DISPLAY=:0 swisp_tuning_tool
```

From the repository:

```bash
git clone https://github.com/CoasiaNexell/libswisp_tuning_tool.git ~/libswisp_tuning_tool
cd ~/libswisp_tuning_tool
cmake -S native -B build && cmake --build build -j$(nproc)   # once, and after updates
DISPLAY=:0 ./build/swisp_tuning_tool
```

---

## 2. The window

![Window layout](img/layout_annotated.png)

| # | Area | What it is for |
|---|---|---|
| 1 | **Live** | Camera power, sensor mode and fps, start/stop, live numbers |
| 2 | **Depth ROI** | The region of the depth map that the depth numbers are taken from |
| 3 | **ISP** | ISP settings, reset, config file export |
| 4 | Toolbar | What is shown, magnifier, grid, depth colour range |
| 5 | Top row | Left and right camera after the ISP |
| 6 | Bottom row | Depth map and the rectified left picture (shown when depth is on) |
| 7 | **system** | CPU, GPU, memory, and the output folder |
| 8 | Log | Messages: session opened, settings applied, files written, errors |

---

## 3. Starting the live view

![Live panel](img/live_panel.png)

### 3.1 Camera power (PoC)

| Button | Action |
|---|---|
| **On** | Powers the cameras |
| **Off** | Powers them off. Refused while the live view is running. |
| **Status** | Shows whether they are powered |

The result appears in the log. Power on and wait a few seconds before you start.

The buttons run `/usr/local/sbin/cnscam_eject.sh` as root without a password (a sudoers rule, `/etc/sudoers.d/cnscam-poc`). On a machine where that is not set up yet, the first press of **On**, **Off** or **Status** sets it up:

1. A password dialog (pkexec) asks once.
2. It installs the script shipped with the tool (`scripts/cnscam_eject.sh`) to `/usr/local/sbin/cnscam_eject.sh`, root-owned, when it is not there.
3. It adds the rule `<your user> ALL=(root) NOPASSWD: /usr/local/sbin/cnscam_eject.sh`, checked with `visudo` first.
4. Then it runs the button's command. From then on no password is asked.

Cancel the dialog and nothing is installed or run. With `poc_script` in `settings.yaml` set to another script, no setup is done: that script runs through a password dialog once per GUI session.

### 3.2 Source

| Source | What runs |
|---|---|
| **Cameras** | The live cameras, with auto exposure and white balance running |
| **RAW folder** | A RAW scene folder played back instead of the cameras (see 3.6) |

### 3.3 Sensor mode and fps

For **Cameras** only (a RAW folder brings its own size). Pick these **before** pressing Start. They are locked while the live view runs (hover them for a reminder): stop, change, start again. The fps applies as set: mode 4 at 30 fps runs at 30, not at the mode's 60.

| Mode | Size | Max fps | Depth |
|---|---|---|---|
| 0 | 4000x3000 | 28 | no |
| 1 | 2000x1500 | 30 | yes |
| 2 | 1920x1440 | 30 | yes |
| 3 | 1920x1080 | 30 | yes (default: cndcam_config.yaml 1920x1080) |
| 4 | 1280x960 | 60 | yes |
| 5 | 1280x720 | 60 | no |
| 6 | 640x480 | 120 | no |

"Depth: no" means the camera calibration or the engine table in `cndcam_config.yaml` has no entry for that size. The mode and fps selected at start, and whether the cameras open by themselves, come from `cndcam_config.yaml` as in cndcam_viewer (section 7). The live picture still works, and the log says why depth did not open.

### 3.4 Start / stop

- **Depth** checkbox: tick it before starting if you want the depth map.
- **Start** opens the cameras. Allow a few seconds for the session to open and for auto exposure to settle.
- **Stop** closes them.

### 3.5 Live numbers

| Line | Meaning |
|---|---|
| `30.0 fps  AE locked +0.00 EV  5275 K` | Live frame rate, auto exposure state and error, white balance colour temperature |
| `exposure 16667 / 16667 us  gain 5.54 / 5.54` | Exposure and gain of the left and right sensors |
| `ROI fill 91.8 %  median 2.204 m  std …  64 ms` | Inside the depth ROI: share of pixels with depth, median distance, spread, time per depth result |
| `session: base (shipped defaults)` | The settings the session was opened with. `base` = shipped defaults; otherwise an id such as `v` and 10 hex digits, made from the keys that differ from the shipped values. |

The live picture runs at the camera rate. The depth map updates more slowly (about 12–17 per second at 1920x1440); frames are skipped while depth is busy. When another program loads the GPU, both rates drop, but the window keeps responding.

### 3.6 RAW folder (play back a scene)

A RAW scene folder holds `meta.json` and the RAW pairs `L_000.raw`, `R_000.raw`, … (see 3.7). **Capture** (3.7) writes them. Folders with 16-bit PNG pairs (`L_000.png`, …: captures from before 0.1.1, swisp_tune datasets under `<dataset>/raw/<scene>`) play as well.

1. Stop the live view, pick **Source: RAW folder**.
2. Type the folder, press **Browse**, or pick one of your captures from the **▼** list (newest first).
3. Press **Start**.

While it plays:

- **frame** slider picks the pair; **cycle** plays them all in turn (about 12 per second).
- The ISP panel works as on the cameras. Auto exposure and white balance do not run: each frame keeps the exposure, gain and balance it was captured with, so the AE settings have no effect.
- Depth uses the calibration in `settings.yaml` (`eeprom` = the camera module plugged in now). For a scene shot with another module, set `depth.calib` to that module's calibration file.

### 3.7 Capture

With the cameras running, type a name and the number of **frames**, and press **Capture**.

- It saves to `<output folder>/captures/<name>_<date>_<time>/`.
- Auto exposure and white balance are held while it runs, so every frame has the same exposure. The picture stops moving until it ends (about 1 s per 5 frames at 1920x1440).
- Afterwards **open as RAW** plays the capture back at once.

| File | Content |
|---|---|
| `L_000.raw`, `R_000.raw`, … | The RAW pairs as the camera delivered them: no header, 16-bit little-endian, width × 2 bytes a row (no padding), so width × height × 2 bytes a file. The 10-bit value is in bits 15..6 (value = sample >> 6); bits 5..0 repeat its top bits, as the VI writes them. Width, height, Bayer pattern (`grbg`) and bits are in `meta.json` |
| `meta.json` | Size, sensor mode, and the exposure, gain and balance of every frame |
| `preview_L.jpg`, `preview_R.jpg` | The ISP picture of the first frame, with the settings in force |
| `isp_config.yaml` | Every ISP setting in force, in `readIspConfig()` form |
| `isp_variant.json` | The panel values that differed from the shipped defaults |

---

## 4. Looking at the picture

### Toolbar

- **top: L | R / L** — Both cameras side by side, or the left one only (larger).
- **depth row** — Show or hide the bottom row.
- **magnifier off / x1 / x2 / x4** — Hold the mouse over the top pictures to see the pixels under it at real size, magnified. Use it to judge noise reduction and sharpening.
- **grid** — 2x2, 3x3 or 4x4 lines over the top pictures.
- **depth m** — The distance range of the depth colours. Drag either number. It is set from the calibration when depth opens (0.19–2.83 m for the 60 mm baseline), the same as cndcam_viewer.

### Depth ROI

- **80% / 60% / 40% / 20%** — A centred ROI of that size.
- **Drag** on the depth map or the rectified picture to move it (green box).
- **Hover** over the depth map to read the distance of the pixel under the mouse.

---

## 5. Tuning the ISP

![ISP panel](img/isp_panel.png)

### 5.1 How settings apply

Every setting in the panel is an `isp_config` key, an `IspConfig` field in Nexell SW ISP 0.10. It applies **immediately** to the running picture; nothing needs a session reopen. (Up to 0.9, the filter radii, the lens shading limits, `gain_floor` and `toe_sigmas` were `tuning` keys that took a reopen. In 0.10 they are `isp_config` keys too.)

- A **blue** name means the value differs from the shipped default.
- A **default** button appears next to such a setting to put it back.
- Hover over a setting (its control or its name) for its full key and its shipped value.

### 5.2 Buttons

| Button | Action |
|---|---|
| **Back to session** | Puts the panel back to what the running session was opened with, and applies it |
| **Shipped defaults** | Sets every value to the shipped default |
| **Load config file** | Puts the panel at what a config file gives and applies it (see 6.1) |

### 5.3 Settings

| Section | Settings |
|---|---|
| Luma NR (noise reduction) | enabled, strength, method (bilateral / nlm), radius |
| Chroma NR | enabled, strength, radius, coarse_radius |
| Sharpen | profile (off / natural / crisp), strength, gain_floor |
| Tone | curve (srgb / gamma), gamma, contrast, lift, toe_sigmas |
| Lens shading | strength, gain_limit, high_gain_limit, high_gain_from_x |
| Colour | ccm.mode (off / sensor), awb.enabled |
| AE (live only) | enabled, target, ev_stops, exposure_max_us, gain_max, flicker_hz, metering, speed |

Some settings do nothing unless another one is on. For example:

- **Sharpen strength** needs a profile other than `off`.
- **Tone gamma** needs `curve: gamma`.

The shipped defaults are what the library opens with when there is no overrides file: its installed profiles plus the module's usage profile (`usage/view_low_light.yaml` in 0.10, for 200 lux and below: luma NR strength 1.35 and radius 4, sharpen natural 1.8). The library also installs `usage/view_high_light.yaml` (400 lux and above: the same without the strength 1.35), which an application picks with `ProfileParams::usage_profile`; the tool always starts from the module's default. The panel asks the library for them through `build/swisp_live_defaults`.

> **Note:** a sensor mode can allow less than the panel's range. In mode 0 (4000x3000) the luma NR radius is limited to 1. The library lowers a larger value, the log shows `[isp] luma_nr.radius: …` with the reason, and the slider moves to the value in force (`[gui] luma_nr.radius: panel 3 -> 1 (the value in force)`). The same happens when a mode 0 session opens: the shipped radius 4 shows as 1. Since the panel is what you export, an export made in mode 0 carries radius 1.

---

## 6. Exporting the config files

1. Type a name in the box next to **Export config files**, for example `office_v1`. Letters, digits, `_ . -` only.
2. Press **Export config files**.
3. The log lists the files written to the output folder (`out/` in the repository, shown in the **system** panel).

The overrides and isp_config files hold only the settings that **differ from the shipped defaults**. If nothing differs, the overrides file says so and contains no keys. The usage file also holds the shipped usage profile's keys (see the table).

| File | Where to use it |
|---|---|
| `office_v1_overrides.yaml` | Copy it to `/var/lib/nexell_swisp/overrides.yaml`, or pass it as `ProfileParams::overrides`. It is read last, over every profile. Applications pick it up when they open their session. |
| `office_v1_usage.yaml` | A usage profile: copy it to `/var/lib/nexell_swisp/usage/<name>.yaml` and pass that as `ProfileParams::usage_profile`. A usage profile takes the place of the shipped one (`view_low_light`), so this file holds every key the shipped one sets as well as your changes; it opens to the same settings as the overrides file. Use one of the two, not both. |
| `office_v1_isp_config.yaml` | The same keys in the form `readIspConfig()` reads, for an application that applies them at run time with `setConfig()`. |

Example (sharpen strength 0.6, luma NR radius 3):

```yaml
%YAML:1.0
---
# libswisp_tuning_tool 2026-12-03 00:20
# v...: luma_nr.radius=3, sharpen.strength=0.6
# Copy to /var/lib/nexell_swisp/overrides.yaml (or ProfileParams::overrides). Reopen to apply.
version: 1
isp_config:
   luma_nr:
      radius: 3
   sharpen:
      strength: 0.6
```

To check an export in cndcam-viewer:

```bash
sudo cp out/office_v1_overrides.yaml /var/lib/nexell_swisp/overrides.yaml
# then restart cndcam-viewer
```

Remove `/var/lib/nexell_swisp/overrides.yaml` to go back to the shipped defaults.

### 6.1 Loading a config file

Type a file path in the box next to **Load config file** (or press **Browse**), then press **Load config file**. Any of the three exported files works, and so does a file written by hand.

- The library reads the file the way an application reads it: an overrides file over the shipped settings, a usage file in place of the shipped usage profile, an isp_config file through `readIspConfig()`.
- The panel takes the values that gives and applies them live at once, like any other change.
- The kind is told from the file: no `version:` line = isp_config, a name ending `_usage.yaml` = usage, otherwise overrides.
- The log names the kind and the id, for example `[gui] loaded out/office_v1_overrides.yaml (overrides): <id>  luma_nr.radius=3, sharpen.strength=0.6`. Keys in the file that are not on the panel are listed and not applied.

Loading what you exported gives the same panel and the same id as when you exported it: a quick check that the file holds what you tuned. It is also how to go on tuning from a file saved earlier.

---

## 7. Settings file

`config/settings.yaml` is read when the window opens. Restart the tool after editing it.

Your own `~/.config/swisp_live/settings.yaml` goes over it, key by key. Use it for the installed package, whose `config/` is in root-owned `/opt/libswisp_tuning_tool`. For example:

```yaml
cndcam_config: /home/me/libcndcam_sw_isp/apps/presets/cndcam_config.yaml   # another viewer config than the installed one
out_dir: ~/swisp_live/out
```

| Key | Meaning |
|---|---|
| `cndcam_config` | cndcam_viewer's `cndcam_config.yaml` (default `/usr/local/etc/cndcam/cndcam_config.yaml`, installed by libcndcam). When set, its startup values go over the keys below: cameras, capture size and fps (as the sensor mode), depth engine, `auto_apply` (open the cameras at start), and the NSDNet engine table that `depth.engine: auto` picks from. The log says what it took. `""` = not used. |
| `sensor_mode`, `fps` | Mode and fps selected at start |
| `left`, `right` | Camera nodes (left `/dev/video101`, right `/dev/video100`, as cndcam_viewer) |
| `depth.backend` | `nsdnet` (default) or `sgbm` |
| `depth.engine` | `auto` (the engine `cndcam_config.yaml` names for the baseline and size, as cndcam_viewer) or a path to a `.engine` file |
| `depth.models_dir` | Where `auto` looks for engines when there is no `cndcam_config` |
| `depth.calib` | `eeprom` (read from the left camera module) or a calibration YAML |
| `out_dir` | Output folder for exports and captures. Relative: from the repository, or from `~/swisp_live` for the installed package. |
| `poc_script` | Camera power script |

---

## 8. Troubleshooting

| Symptom | Cause and fix |
|---|---|
| The log says `open failed` | The cameras are unpowered or in use. Close cndcam-viewer, check **Status**, power on, wait, start again. |
| `depth open failed: calibration has no mode for …` | No calibration for this sensor mode. Use mode 1–4. |
| `depth open failed: no NSDNet engine for …` | `cndcam_config.yaml` has no engine for that size (as in cndcam_viewer). Use mode 1–4, or add a line there. |
| The cameras open by themselves at start | `cndcam_config.yaml` has `auto_apply: 1`, as cndcam_viewer. |
| Depth map is all one colour | Objects are outside the **depth m** range. Widen it, or check the distance by hovering. |
| fps lower than expected | Close other programs that use the GPU (cndcam-viewer, other tuners). Run `./build/swisp_live_bench --mode N` to see the rate without the window. |
| A setting did nothing | Check that the setting it depends on is on (5.3). |
| Power **Off** refused | Stop the live view first. |
| **Capture** is greyed out | It needs the cameras: not during RAW playback. |
| RAW folder: `no meta.json` | Pick the scene folder itself (the one with `meta.json`), not the dataset or `raw/` above it. |
