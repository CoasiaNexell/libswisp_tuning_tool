# libswisp_tuning_tool — 테스트케이스

Jetson(Orin, JetPack 6, S5K3LU CNS100 스테레오 모듈)에서 진행한다.
항목마다 무엇을 하고 무엇이 맞아야 하는지 적었다. "Ref"는 2026-12-06~07 jetson-03에서
돌린 결과(Nexell SW ISP 0.10.0)로, 비교용이지 합격 기준이 아니다.

빌드(1장)는 셸 명령으로, 나머지(2~4장)는 Jetson 화면 앞에서 `swisp_tuning_tool` 창으로
확인한다. 이 도구만 쓴다. 다른 nexell_swisp 앱이 export한 파일을 적용하는지는 그 앱의 테스트다.

처음에 한 번 설정:

```bash
T=~/libswisp_tuning_tool          # 저장소 위치
```

---

## 1. 빌드

| ID | 단계 | 명령 | 통과 |
|---|---|---|---|
| B-1 | clone | `git clone git@github.com:CoasiaNexell/libswisp_tuning_tool.git $T` | 성공 |
| B-2 | configure | `cd $T && cmake -S native -B build 2>&1 \| grep -E "Nexell SW ISP\|OpenCV\|ImGui\|libswisp_tuning_tool"` | `Nexell SW ISP: 0.10.x`, `OpenCV ... 4.10.0`, ImGui 경로, `libswisp_tuning_tool <VERSION>` |
| B-3 | 빌드 | `cmake --build build -j$(nproc) 2>&1 \| grep -ci warning; ls build/swisp_{tuning_tool,live_bench,live_defaults}` | 경고 0, 프로그램 세 개. Ref: 처음부터 30초 |
| B-4 | 다른 SW ISP 버전이면 빌드 중단 | (다른 버전의 libnexell-swisp가 깔린 장비에서만) `cmake -S native -B build` | `find_package(nexell_swisp 0.10)`에서 configure 실패 |
| B-5 | 수정 후 다시 빌드 | `touch native/common.cpp && cmake --build build -j$(nproc)` | 건드린 파일과 프로그램만 다시 빌드된다 |

---

## 2. 카메라 라이브 (GUI)

`DISPLAY=:0 ./build/swisp_tuning_tool`로 창을 띄우고 확인한다. 로그는 창 아래쪽 로그 창에서 본다.

| ID | 조작 | 통과 |
|---|---|---|
| G-1 | 창 띄우기 | 로그 `[gui] startup from /usr/local/etc/cndcam/cndcam_config.yaml (as cndcam_viewer): /dev/video101 / /dev/video100, mode 3 1920x1080 @ 30 fps, depth nsdnet, 8 NSDNet engines, auto open on`; viewer 설정이 `auto_apply: 1`이므로 카메라가 저절로 열린다 |
| G-2 | 전원: **Status**, 실행 중 **Off**, Stop, **Off**, **On**, 잠시 대기, **Status** | 상태가 로그에 나온다; 실행 중 Off는 거부; 전원이 껐다 켜진다 |
| G-2b | 전원 최초 설정: `/usr/local/sbin/cnscam_eject.sh`와 `/etc/sudoers.d/cnscam-poc`가 없는 장비에서 **Status** | 로그 `--- camera power setup: install …`; 비밀번호 창이 한 번 뜬다; 입력 후 `installed /usr/local/sbin/cnscam_eject.sh`, `installed /etc/sudoers.d/cnscam-poc: …`, `--- camera power setup done`, 이어서 상태 출력; 창을 닫고 다시 띄워 **Status** → 비밀번호를 묻지 않는다. 비밀번호 창에서 취소하면 `setup failed or cancelled`, 아무것도 설치되지 않는다 |
| G-3 | Stop → 모드 3, **Depth** 체크 → Start | 로그 `[live] started 1920x1080 mode 3 + depth 1920x1080 (nsdnet_baseline60_960x540_large_base2_fp16_v1.0.engine)  (shipped defaults)`; 아래 줄에 depth 맵과 정렬된 왼쪽 그림 |
| G-4 | G-3 상태로 Live 패널 10초 관찰 | `30.0 fps  AE locked …  … K`; 좌우 노출/게인; `ROI fill … median … m  std … mm  … ms`; `session: base  (shipped defaults)`. Ref: 29.7~30.4 fps, depth 40~70 ms, ROI fill 100 % |
| G-5 | depth 되는 모드: 모드 1, 2, 4로 각각 Start | 로그의 엔진: 1, 2 → `…960x720_large…`, 4 → `…640x480_small…`; 각 모드의 fps |
| G-6 | depth 안 되는 모드: 모드 5 (0, 6도) | 로그 `[live] depth open failed: no NSDNet engine for 1280x720 at a 59.9 mm baseline in /usr/local/etc/cndcam/cndcam_config.yaml; add one there` 다음 `[live] started … mode 5`; 라이브 화면은 돈다 (Ref 60 fps) |
| G-7 | 실행 중 모드·fps 칸에 마우스 올리기, 바꾸기 시도 | 바뀌지 않고, 툴팁 `Stop to change the mode and fps; Start opens the cameras with them.` |
| G-7b | Stop → 모드 4, fps 30 → Start; 다시 Stop → fps 15 → Start | Live 패널 fps가 각각 약 30, 15 (모드 최대 60이 아니라 설정한 값). Ref: 30.0, 15.0 fps |
| G-8 | 카메라 사용 중: 첫 창이 라이브인 채로 두 번째 창을 띄워 Start | 두 번째 창 로그 `[live] open failed: /dev/video101: S_FMT Device or resource busy`; 창은 꺼지지 않는다 |
| G-9 | 캡처: 이름 입력, frames 5, **Capture** | 로그 `--- capture done: <out>/captures/<이름>_<날짜>_<시간>`; 그 폴더에 `L_000..004.raw`, `R_000..004.raw`(파일마다 폭×높이×2 바이트, 1920x1080이면 4147200), `meta.json`, `preview_L.jpg`, `preview_R.jpg`, `isp_config.yaml`, `isp_variant.json` |
| G-10 | 툴바: **L \| R / L**, **depth row**, **magnifier** x1/x2/x4, **grid** 2x2/3x3/4x4, **depth m** 드래그 | 이름대로 화면이 바뀐다; 돋보기가 마우스를 따라간다 |
| G-11 | depth ROI: 80/60/40/20 % 버튼; depth 맵에서 드래그; 마우스 올리기 | 초록 상자가 움직인다; ROI 수치가 바뀐다; 마우스 위치의 거리가 보인다 |
| G-12 | depth 색 범위 (60 mm 모듈) | 범위가 0.19~2.83 m로 시작 |

---

## 3. RAW 재생 (GUI)

| ID | 조작 | 통과 |
|---|---|---|
| R-1 | G-9 직후 **open as RAW** | 그 캡처가 바로 재생된다 |
| R-2 | Stop → Source: RAW folder → **▼**에서 캡처 선택 → **Depth** 체크 → Start | 로그 `[live] RAW playback … (5 frames, no 3A)  1920x1080 mode 3 + depth`; 패널에 `RAW: no 3A …; mode from meta.json`; **Capture** 비활성. Ref: 약 12 fps, depth 31~40 ms |
| R-3 | **Depth** 끄고 Start | `+ depth` 없이 재생 |
| R-4 | 다른 모드로 찍은 캡처 재생 (예: 모드 0 4000x3000) | 로그의 크기·모드가 캡처의 것 (`4000x3000 mode 0`), 창에서 고른 모드가 아님 |
| R-5 | **frame** 슬라이더, **cycle** | 슬라이더로 프레임이 바뀐다; cycle이면 전부 순환 |
| R-6 | 폴더 칸에 캡처의 한 단계 위 폴더(`out/captures`)를 넣고 Start | 로그 `[gui] RAW folder: no meta.json in '…' -- pick a scene folder (Capture writes them)`; 죽지 않는다 |

---

## 4. ISP 패널과 export (GUI)

| ID | 항목 | 조작 | 통과 |
|---|---|---|---|
| I-1 | 툴팁 | 설정(슬라이더·콤보·체크박스 또는 이름)에 마우스 올리기 | 모든 종류에서 전체 키와 출하값이 툴팁으로 나온다. 출하값(0.10, usage `view_low_light`): luma_nr on, bilateral, strength 1.35, radius 4; chroma_nr strength 1.5, radius 3, coarse_radius 2; sharpen natural, strength 1.8 |
| I-2 | 라이브 중 값 바꾸기 | 라이브 중 sharpen strength 1.8 → 0.6 | 그림이 바로 부드러워진다 (다시 열기 없음); 이름이 파란색; **default** 버튼이 생긴다 |
| I-3 | **default** 버튼 | I-2 다음, 그 **default** 누르기 | 값이 1.8로 돌아가고, 이름이 파란색이 아니다 |
| I-4 | 정수·콤보 설정 | luma NR radius 4 → 1, 그다음 method nlm | 바꿀 때마다 그림이 바로 바뀐다; 로그에 적용된 설정 |
| I-5 | 다른 설정에 묶인 설정 | sharpen profile `off`에서 strength 변경; tone curve `srgb`에서 gamma 변경 | 둘 다 그림 변화 없음 |
| I-6 | 모드 0 제한 | 모드 0으로 Start; 이어서 luma NR radius 3 | 시작하자마자 로그 `[gui] luma_nr.radius: panel 4 -> 1 (the value in force)`, 슬라이더 1; radius 3으로 바꾸면 로그 `[isp] luma_nr.radius: …`(이유)와 `panel 3 -> 1`, 슬라이더가 1로 돌아간다 |
| I-7 | AE 설정 | 카메라에서 AE target / ev_stops 변경 | 밝기가 따라간다; RAW 재생에서는 효과 없음 |
| I-8 | **Shipped defaults** 버튼 | 여러 값을 바꾼 뒤 누르기 | 모든 값이 I-1의 출하값으로 돌아가고, 파란 이름이 없다 |
| I-9 | **Back to session** | 값을 바꾼 뒤 누르기 | 세션을 연 시점의 값으로 돌아간다 |
| I-10 | export | sharpen strength 0.6, luma NR radius 3으로 바꾸고, luma NR strength는 바꿨다가 1.35로 되돌린다; 이름 `office_v1`, **Export config files** | 로그에 `out/office_v1_{overrides,usage,isp_config}.yaml`과 id(`v`로 시작하는 10자리, 바꾼 값마다 다름); overrides와 isp_config에는 `luma_nr.radius: 3`, `sharpen.strength: 0.6`만 (strength 1.35는 출하값과 같아서 안 적힘); usage에는 출하 usage 키 위에 두 값 (luma_nr strength 1.35, sharpen natural 포함) |
| I-11 | 바꾼 것 없이 export | **Shipped defaults** 후 export | id `base`; overrides에 `# no keys changed: the shipped defaults`; `_isp_config.yaml` 없음; usage = 출하 usage 키 (luma_nr strength 1.35, radius 4; sharpen natural, 1.8) |
| I-12 | 잘못된 이름으로 export | 이름 `my test/1` | `my_test_1_*`로 저장된다 |
| I-13 | 캡처에 설정 유지 | 설정 하나를 바꾸고 캡처 | 캡처의 `isp_variant.json`에 그 키; `preview_L.jpg`에 반영 |
| I-14 | 멈춘 상태에서 고친 값 | Stop; sharpen strength 0.6; Start | 그 값으로 세션이 열린다: Live 패널 `session: <id>  sharpen.strength=0.6` (`base`가 아님); `out/live/live_<id>.yaml` 생성 |
| I-15 | export한 파일 불러오기 | I-10 다음: **Shipped defaults** → 불러올 파일 칸에 `out/office_v1_overrides.yaml` (또는 **Browse**) → **Load config file**. `_usage.yaml`, `_isp_config.yaml`도 각각 반복 | 로그 `[gui] loaded out/office_v1_overrides.yaml (overrides): <id>  luma_nr.radius=3, sharpen.strength=0.6  -- 2 panel value(s) changed`, id는 I-10 export 때와 같다; usage는 `(usage)`, isp_config는 `(isp-config)`로 같은 id; 패널이 I-10에서 export할 때와 같은 값(radius 3, sharpen 0.6, 나머지 출하값)이고 그림에 바로 적용 |

---

## 5. 테스트 후

캡처와 export 파일은 `out/`에 남는다. 필요 없으면 지운다.
