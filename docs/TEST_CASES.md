# libswisp_tuning_tool — Test Cases

Run these on a Jetson (Orin, JetPack 6, S5K3LU CNS100 stereo module).
Each item says what to do and what must be true. "Ref" is the result of a run on jetson-03 on
2026-12-06 to 07 (Nexell SW ISP 0.10.0); it is for comparison, not a pass criterion.

Do the build (section 1) with shell commands, and the rest (sections 2 to 4) in the `swisp_tuning_tool`
window at the Jetson's display. Use only this tool. Whether a file exported by another nexell_swisp app
applies correctly is for that app's own tests.

Set this once at the start:

```bash
T=~/libswisp_tuning_tool          # repository location
```

---

## 1. Build

| ID | Step | Command | Pass |
|---|---|---|---|
| B-1 | Clone | `git clone git@github.com:CoasiaNexell/libswisp_tuning_tool.git $T` | Succeeds |
| B-2 | Configure | `cd $T && cmake -S native -B build 2>&1 \| grep -E "Nexell SW ISP\|OpenCV\|ImGui\|libswisp_tuning_tool"` | `Nexell SW ISP: 0.10.x`, `OpenCV ... 4.10.0`, the ImGui path, `libswisp_tuning_tool <VERSION>` |
| B-3 | Build | `cmake --build build -j$(nproc) 2>&1 \| grep -ci warning; ls build/swisp_{tuning_tool,live_bench,live_defaults}` | 0 warnings, three programs. Ref: 30 seconds from scratch |
| B-4 | Build stops on a different SW ISP version | (only on a machine with a different libnexell-swisp version installed) `cmake -S native -B build` | Configure fails at `find_package(nexell_swisp 0.10)` |
| B-5 | Rebuild after an edit | `touch native/common.cpp && cmake --build build -j$(nproc)` | Only the touched file and the programs are rebuilt |

---

## 2. Live camera (GUI)

Open the window with `DISPLAY=:0 ./build/swisp_tuning_tool`. Read the log in the log pane at the bottom of the window.

| ID | Action | Pass |
|---|---|---|
| G-1 | Open the window | Log `[gui] startup from /usr/local/etc/cndcam/cndcam_config.yaml (as cndcam_viewer): /dev/video101 / /dev/video100, mode 3 1920x1080 @ 30 fps, depth nsdnet, 8 NSDNet engines, auto open on`; the cameras open by themselves because the viewer config has `auto_apply: 1` |
| G-2 | Power: **Status**, **Off** while running, Stop, **Off**, **On**, wait a moment, **Status** | The status appears in the log; Off is refused while running; the power goes off and back on |
| G-2b | First-time power setup: **Status** on a machine without `/usr/local/sbin/cnscam_eject.sh` and `/etc/sudoers.d/cnscam-poc` | Log `--- camera power setup: install …`; one password dialog appears; after the password is entered, `installed /usr/local/sbin/cnscam_eject.sh`, `installed /etc/sudoers.d/cnscam-poc: …`, `--- camera power setup done`, then the status; close the window, open it again and press **Status** → no password is asked for. Cancelling the password dialog gives `setup failed or cancelled`, and nothing is installed |
| G-3 | Stop → mode 3, check **Depth** → Start | Log `[live] started 1920x1080 mode 3 + depth 1920x1080 (nsdnet_baseline60_960x540_large_base2_fp16_v1.0.engine)  (shipped defaults)`; the lower row shows the depth map and the rectified left image |
| G-4 | In the G-3 state, watch the Live panel for 10 seconds | `30.0 fps  AE locked …  … K`; left/right exposure and gain; `ROI fill … median … m  std … mm  … ms`; `session: base  (shipped defaults)`. Ref: 29.7 to 30.4 fps, depth 40 to 70 ms, ROI fill 100 % |
| G-5 | Modes with depth: Start in each of modes 1, 2 and 4 | Engine in the log: 1, 2 → `…960x720_large…`, 4 → `…640x480_small…`; each mode's fps |
| G-6 | Modes without depth: mode 5 (also 0 and 6) | Log `[live] depth open failed: no NSDNet engine for 1280x720 at a 59.9 mm baseline in /usr/local/etc/cndcam/cndcam_config.yaml; add one there`, then `[live] started … mode 5`; the live view runs (Ref 60 fps) |
| G-7 | While running, hover over the mode and fps fields and try to change them | They do not change; tooltip `Stop to change the mode and fps; Start opens the cameras with them.` |
| G-7b | Stop → mode 4, fps 30 → Start; Stop again → fps 15 → Start | The Live panel shows about 30 and 15 fps respectively (the value set, not the mode's maximum of 60). Ref: 30.0, 15.0 fps |
| G-8 | Cameras in use: with the first window live, open a second window and press Start | Second window's log `[live] open failed: /dev/video101: S_FMT Device or resource busy`; the window stays open |
| G-9 | Capture: enter a name, frames 5, **Capture** | Log `--- capture done: <out>/captures/<name>_<date>_<time>`; that folder has `L_000..004.raw`, `R_000..004.raw` (each file is width×height×2 bytes; 4147200 for 1920x1080), `meta.json`, `preview_L.jpg`, `preview_R.jpg`, `isp_config.yaml`, `isp_variant.json` |
| G-10 | Toolbar: **L \| R / L**, **depth row**, **magnifier** x1/x2/x4, **grid** 2x2/3x3/4x4, drag **depth m** | The view changes as each name says; the magnifier follows the mouse |
| G-11 | Depth ROI: the 80/60/40/20 % buttons; drag on the depth map; hover | The green box moves; the ROI numbers change; the distance at the mouse position is shown |
| G-12 | Depth color range (60 mm module) | The range starts at 0.19 to 2.83 m |

---

## 3. RAW playback (GUI)

| ID | Action | Pass |
|---|---|---|
| R-1 | Right after G-9, **open as RAW** | That capture starts playing immediately |
| R-2 | Stop → Source: RAW folder → pick a capture from **▼** → check **Depth** → Start | Log `[live] RAW playback … (5 frames, no 3A)  1920x1080 mode 3 + depth`; the panel shows `RAW: no 3A …; mode from meta.json`; **Capture** is disabled. Ref: about 12 fps, depth 31 to 40 ms |
| R-3 | Uncheck **Depth** and Start | Plays without `+ depth` |
| R-4 | Play a capture taken in another mode (e.g. mode 0, 4000x3000) | The size and mode in the log are the capture's (`4000x3000 mode 0`), not the mode selected in the window |
| R-5 | **frame** slider, **cycle** | The slider changes the frame; with cycle on, it loops through all frames |
| R-6 | Enter the folder one level above a capture (`out/captures`) in the folder field and Start | Log `[gui] RAW folder: no meta.json in '…' -- pick a scene folder (Capture writes them)`; no crash |

---

## 4. ISP panel and export (GUI)

| ID | Item | Action | Pass |
|---|---|---|---|
| I-1 | Tooltip | Hover over a setting (a slider, combo or checkbox, or its name) | For every type, the tooltip shows the full key and the shipped value. Shipped values (0.10, usage `view_low_light`): luma_nr on, bilateral, strength 1.35, radius 4; chroma_nr strength 1.5, radius 3, coarse_radius 2; sharpen natural, strength 1.8 |
| I-2 | Change a value while live | While live, sharpen strength 1.8 → 0.6 | The image softens immediately (no reopen); the name turns blue; a **default** button appears |
| I-3 | **default** button | After I-2, press that **default** | The value returns to 1.8 and the name is no longer blue |
| I-4 | Integer and combo settings | luma NR radius 4 → 1, then method nlm | The image changes immediately each time; the log shows the applied setting |
| I-5 | Settings that depend on another setting | Change strength with sharpen profile `off`; change gamma with tone curve `srgb` | Neither changes the image |
| I-6 | Mode 0 limit | Start in mode 0; then set luma NR radius to 3 | Right after the start, log `[gui] luma_nr.radius: panel 4 -> 1 (the value in force)` and the slider shows 1; setting radius to 3 logs `[isp] luma_nr.radius: …` (the reason) and `panel 3 -> 1`, and the slider returns to 1 |
| I-7 | AE settings | On the cameras, change AE target / ev_stops | The brightness follows; no effect in RAW playback |
| I-8 | **Shipped defaults** button | Change several values, then press it | Every value returns to the shipped values in I-1, and no name is blue |
| I-9 | **Back to session** | Change values, then press it | The values return to those in effect when the session was opened |
| I-10 | Export | Set sharpen strength to 0.6 and luma NR radius to 3; change luma NR strength, then set it back to 1.35; name `office_v1`, **Export config files** | The log shows `out/office_v1_{overrides,usage,isp_config}.yaml` and an id (`v` followed by 10 hex digits; it differs with the changed values); overrides and isp_config contain only `luma_nr.radius: 3` and `sharpen.strength: 0.6` (strength 1.35 equals the shipped value, so it is not written); usage contains the two values on top of the shipped usage keys (including luma_nr strength 1.35 and sharpen natural) |
| I-11 | Export with nothing changed | **Shipped defaults**, then export | id `base`; overrides contains `# no keys changed: the shipped defaults`; no `_isp_config.yaml`; usage = the shipped usage keys (luma_nr strength 1.35, radius 4; sharpen natural, 1.8) |
| I-12 | Export with an invalid name | Name `my test/1` | Saved as `my_test_1_*` |
| I-13 | Capture keeps the settings | Change one setting and capture | The capture's `isp_variant.json` has that key; `preview_L.jpg` reflects it |
| I-14 | Value edited while stopped | Stop; sharpen strength 0.6; Start | The session opens with that value: Live panel `session: <id>  sharpen.strength=0.6` (not `base`); `out/live/live_<id>.yaml` is created |
| I-15 | Load an exported file | After I-10: **Shipped defaults** → put `out/office_v1_overrides.yaml` in the file-to-load field (or **Browse**) → **Load config file**. Repeat with `_usage.yaml` and `_isp_config.yaml` | Log `[gui] loaded out/office_v1_overrides.yaml (overrides): <id>  luma_nr.radius=3, sharpen.strength=0.6  -- 2 panel value(s) changed`, with the same id as the I-10 export; usage shows `(usage)` and isp_config shows `(isp-config)`, with the same id; the panel has the same values as at the I-10 export (radius 3, sharpen 0.6, the rest shipped values), and they apply to the image immediately |

---

## 5. After the tests

Captures and exported files stay in `out/`. Delete them if you do not need them.
