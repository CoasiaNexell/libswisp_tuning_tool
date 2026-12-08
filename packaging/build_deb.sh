#!/bin/bash
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 CoAsia Nexell Co., Ltd.
# build_deb.sh - builds libswisp_tuning_tool from this checkout and packs it as
# dist/libswisp-tuning-tool_<VERSION>_arm64.deb (installs to /opt/libswisp_tuning_tool).
#
#   packaging/build_deb.sh            version from VERSION
#   packaging/build_deb.sh 0.1.1      another version (VERSION is not changed)
#
# Built on the Jetson it is for (Orin, L4T R36.4, CUDA 12.6). The package does
# not carry what is not a Debian package here: libcndcam and OpenCV 4.10 in
# /usr/local and the depth models. postinst says when one of them is missing.
set -euo pipefail

SRC=$(cd "$(dirname "$0")/.." && pwd)
VER=${1:-$(tr -d '[:space:]' < "$SRC/VERSION")}
PREFIX=/opt/libswisp_tuning_tool
PKG=libswisp-tuning-tool
ARCH=arm64
BUILD=$SRC/build_pkg
STAGE=$BUILD/stage
OUT=$SRC/dist/${PKG}_${VER}_${ARCH}.deb

[[ $VER =~ ^[0-9][0-9A-Za-z.+~-]*$ ]] || { echo "bad version: $VER" >&2; exit 1; }
SWISP_VER=$(dpkg-query -W -f='${Version}' libnexell-swisp 2>/dev/null || true)
case "$SWISP_VER" in
    0.10.*) ;;
    *) echo "libnexell-swisp 0.10.x must be installed to build (found '${SWISP_VER:-none}')" >&2; exit 1 ;;
esac
GIT=$(git -C "$SRC" rev-parse --short HEAD 2>/dev/null || echo unknown)
DIRTY=$(git -C "$SRC" status --porcelain --untracked-files=no 2>/dev/null | head -1)
[ -n "$DIRTY" ] && GIT="$GIT+local changes"

echo "== libswisp_tuning_tool $VER ($GIT), Nexell SW ISP $SWISP_VER"
rm -rf "$BUILD"
cmake -S "$SRC/native" -B "$BUILD/cmake" -DCMAKE_BUILD_TYPE=Release -DSWISP_LIVE_ROOT=$PREFIX > "$BUILD.cmake.log" 2>&1 ||
    { cat "$BUILD.cmake.log" >&2; exit 1; }
mv "$BUILD.cmake.log" "$BUILD/cmake.log"
cmake --build "$BUILD/cmake" -j"$(nproc)" > "$BUILD/build.log" 2>&1 || { tail -40 "$BUILD/build.log" >&2; exit 1; }

R=$STAGE$PREFIX
install -d "$R/bin" "$R/swisp_live" "$R/config" "$R/docs/img" "$STAGE/usr/bin" "$STAGE/usr/share/applications" "$STAGE/DEBIAN"
install -m 755 "$BUILD/cmake/swisp_tuning_tool" "$BUILD/cmake/swisp_live_defaults" "$BUILD/cmake/swisp_live_bench" "$R/bin/"
install -m 644 "$SRC"/swisp_live/*.py "$R/swisp_live/"
install -m 644 "$SRC"/config/*.yaml "$R/config/"
install -d "$R/scripts"
install -m 755 "$SRC/scripts/cnscam_eject.sh" "$R/scripts/"
install -m 644 "$SRC/README.md" "$SRC/VERSION" "$SRC/LICENSE" "$SRC/NOTICE" "$R/"
install -m 644 "$SRC/docs/USER_GUIDE.md" "$R/docs/"
install -m 644 "$SRC"/docs/img/*.png "$R/docs/img/"
mkdir -p "$STAGE/usr/share/doc/$PKG"
cat > "$STAGE/usr/share/doc/$PKG/copyright" <<COPY
Format: https://www.debian.org/doc/packaging-manuals/copyright-format/1.0/
Upstream-Name: libswisp_tuning_tool
Source: https://github.com/CoasiaNexell/libswisp_tuning_tool

Files: *
Copyright: 2026 CoAsia Nexell Co., Ltd.
License: Apache-2.0
 On Debian systems, the full text is in /usr/share/common-licenses/Apache-2.0
 and in $PREFIX/LICENSE.
COPY
strip --strip-unneeded "$R"/bin/*
ln -s $PREFIX/bin/swisp_tuning_tool "$STAGE/usr/bin/swisp_tuning_tool"
cat > "$STAGE/usr/share/applications/libswisp_tuning_tool.desktop" <<DESK
[Desktop Entry]
Type=Application
Name=libswisp tuning tool
Comment=Nexell SW ISP live tuning with depth
Exec=swisp_tuning_tool
Terminal=false
Categories=Graphics;Development;
DESK

cat > "$STAGE/DEBIAN/control" <<CTRL
Package: $PKG
Version: $VER
Architecture: $ARCH
Maintainer: CoAsia Nexell Co.,LTD.
Section: graphics
Priority: optional
Conflicts: swisp-live-tuner
Replaces: swisp-live-tuner
Depends: libnexell-swisp (>= 0.10.0), libnexell-swisp (<< 0.11), libglfw3, libopengl0, cuda-cudart-12-6, python3, python3-yaml
Recommends: zenity
Installed-Size: $(du -sk "$STAGE" | cut -f1)
Description: Nexell SW ISP live tuner
 Tunes the Nexell SW ISP on the live S5K3LU stereo picture with depth, captures
 RAW scenes and plays them back, and exports the settings as nexell_swisp config
 files. Run swisp_tuning_tool; the user guide is in $PREFIX/docs.
 .
 Needs, outside this package: libcndcam (core, rectify, calibstore, calcdepth;
 built against SW ISP 0.10, which installs /usr/local/etc/cndcam/cndcam_config.yaml
 and the depth models in /usr/local/lib/cndcam/models) and OpenCV 4.10 in /usr/local.
 Another config: settings cndcam_config, per user in ~/.config/swisp_live/settings.yaml.
 Built from $GIT.
CTRL

cat > "$STAGE/DEBIAN/postinst" <<'POST'
#!/bin/sh
set -e
# Libraries this package cannot depend on (installed from source in /usr/local).
missing=$(ldd /opt/libswisp_tuning_tool/bin/swisp_tuning_tool 2>/dev/null | awk '/not found/{print $1}' | tr '\n' ' ')
if [ -n "$missing" ]; then
    echo "libswisp-tuning-tool: not found: $missing" >&2
    echo "  install libcndcam (built against Nexell SW ISP 0.10) and OpenCV 4.10 into /usr/local" >&2
fi
exit 0
POST
chmod 755 "$STAGE/DEBIAN/postinst"

mkdir -p "$SRC/dist"
dpkg-deb --root-owner-group --build "$STAGE" "$OUT" > /dev/null
echo "== $OUT"
dpkg-deb -c "$OUT" | awk '{print $6, $7, $8}' | sed 's|^\./||'
