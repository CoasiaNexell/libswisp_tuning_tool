#!/bin/bash
# Camera PoC on/off for the S5K3LU stereo board, run ON the Jetson.
#
#   cnscam_eject.sh off        stop the driver (rmmod), check PoC is really off, wait for the line to discharge
#   cnscam_eject.sh on         load the installed driver (insmod; its serdes init turns PoC on),
#                              check both cameras came up. KO=path.ko loads another build.
#   cnscam_eject.sh status     show the DES address, PoC pin, GMSL lock state and loaded driver
#
# The camera board (ES / CS) is chosen by the installed package (cndcam-camera_..._ES|CS),
# which brings the matching .ko and overlay; this script does not care which one it is.
#   ES build: DES stays at its strap address 0x48.
#   CS build: moves the DES to 0x4A (the CS camera has an LM75-like part at 0x48 that corrupts
#             DES reads there) and returns it to 0x48 on rmmod / reboot.
# A DES left at 0x4A (crash, or an older CS .ko without the return) makes an ES build fail
# ("write dev 0x40 reg 0x0000 failed (-5)"), so "on" resets it to 0x48 first for an ES build.
#
# PoC enable is MAX9296A (bus 2, 0x48) MFP4 GPIO_A 0x02BC, active low:
#   0x80 = output LOW = PoC ON;  0x90 = output HIGH = OFF;  0x81 = HiZ = OFF.
# The board LOCK LED only shows GMSL lock: it also goes dark with PoC still on
# (no camera, failed probe), so "off" is decided from 0x02BC, never from the LED.
# After PoC goes off the line drops to ~3.5 V at once and takes ~10 s to reach
# 0 V, hence the wait before "safe to unplug" (POC_WAIT seconds, default 15).

set -u

BUS=2
# MAX9296A straps to 0x48; the driver moves it to 0x4A (a revised camera board
# has its own part at 0x48, which corrupts DES reads there). Find it each time.
DES_MOVED=0x4a DES_STRAP=0x48 DES_DEV_ID=0x94
des_addr() {
	local v
	v=$(i2ctransfer -y -f $BUS w2@$DES_MOVED 0x00 0x0d r1 2>/dev/null)
	if [ "$v" = "$DES_DEV_ID" ]; then echo $DES_MOVED; else echo $DES_STRAP; fi
}
POC_REG_HI=0x02 POC_REG_LO=0xbc
LOCK_REG_HI=0x00 LOCK_REG_LO=0x13
POC_OFF_VAL=0x90
POC_WAIT=${POC_WAIT:-15}
USER_HOME=$(getent passwd "${SUDO_USER:-$(id -un)}" | cut -d: -f6)
KO=${KO:-/lib/modules/$(uname -r)/updates/drivers/media/i2c/nv_s5k3lu.ko}
NODES="/dev/video100 /dev/video101"

[ "$(id -u)" -eq 0 ] || exec sudo KO="$KO" POC_WAIT="$POC_WAIT" -- "$0" "$@"

die() { echo "ERROR: $*" >&2; exit 1; }

# des_read HI LO -> prints the byte, 3 tries; empty on failure
des_read() {
	local v try
	for try in 1 2 3; do
		v=$(i2ctransfer -y -f $BUS w2@$(des_addr) "$1" "$2" r1 2>/dev/null) && { echo "$v"; return 0; }
		sleep 0.05
	done
	return 1
}

# poc_state VALUE -> on | off  (GPIO_A bit0 OUT_DIS = HiZ, bit4 GPIO_OUT = high; either is off)
poc_state() {
	if (( $1 & 0x01 )) || (( $1 & 0x10 )); then echo off; else echo on; fi
}

lock_state() {
	local v
	v=$(des_read $LOCK_REG_HI $LOCK_REG_LO) || { echo "unknown (read failed)"; return; }
	if (( v & 0x08 )); then echo "locked ($v)"; else echo "unlocked ($v)"; fi
}

driver_loaded() { [ -d /sys/module/nv_s5k3lu ]; }

# ko_moves_des KO -> true if that .ko moves the DES to 0x4A (CS build)
ko_moves_des() { grep -q "deserializer moved" <(strings "$1"); }

# des_to_strap: RESET_ALL a DES sitting at 0x4A so it is back at 0x48 for an ES build.
# RESET_ALL also turns PoC off, so the SERs restart at 0x40 too.
des_to_strap() {
	local v
	[ "$(des_addr)" = "$DES_MOVED" ] || return 0
	echo "DES is at $DES_MOVED (left by a CS driver) -- RESET_ALL to return it to $DES_STRAP"
	i2ctransfer -y -f $BUS w3@$DES_MOVED 0x00 0x10 0x80 2>/dev/null
	sleep 0.3
	[ "$(des_addr)" = "$DES_STRAP" ] || die "DES still answers at $DES_MOVED after RESET_ALL"
	v=$(i2ctransfer -y -f $BUS w2@$DES_STRAP 0x00 0x0d r1 2>/dev/null)
	[ "$v" = "$DES_DEV_ID" ] || echo "WARNING: DEV_ID at $DES_STRAP reads '$v', not $DES_DEV_ID -- a CS camera on the link corrupts 0x48; install the CS package"
}

status() {
	local v
	echo "DES addr   : $(des_addr)"
	v=$(des_read $POC_REG_HI $POC_REG_LO) || die "cannot read DES 0x02BC; PoC state UNKNOWN"
	echo "PoC 0x02BC = $v -> $(poc_state "$v")"
	echo "GMSL link  : $(lock_state)"
	if driver_loaded; then
		echo "driver     : loaded v$(cat /sys/module/nv_s5k3lu/version 2>/dev/null) (refcnt $(cat /sys/module/nv_s5k3lu/refcnt))"
	else
		echo "driver     : not loaded"
	fi
}

poc_off() {
	local v i

	if fuser $NODES >/dev/null 2>&1; then
		echo "camera nodes are in use:" >&2
		fuser -v $NODES >&2
		die "stop the capture application first; PoC NOT changed"
	fi

	if driver_loaded; then
		rmmod nv_s5k3lu || die "rmmod failed; PoC NOT changed"
		echo "driver removed"
	else
		echo "driver was not loaded"
	fi

	v=$(des_read $POC_REG_HI $POC_REG_LO) || die "cannot read DES 0x02BC; PoC state UNKNOWN -- do NOT unplug"
	echo "PoC 0x02BC = $v -> $(poc_state "$v")"

	# Safety net: the driver did not switch it off (old .ko, failed probe, no driver).
	if [ "$(poc_state "$v")" = on ]; then
		echo "PoC still on -- forcing it off"
		i2ctransfer -y -f $BUS w3@$(des_addr) $POC_REG_HI $POC_REG_LO $POC_OFF_VAL 2>/dev/null
		v=$(des_read $POC_REG_HI $POC_REG_LO) || die "cannot read DES 0x02BC back; PoC state UNKNOWN -- do NOT unplug"
		echo "PoC 0x02BC = $v -> $(poc_state "$v")"
		[ "$(poc_state "$v")" = off ] || die "PoC is STILL ON -- do NOT unplug"
	fi

	echo "GMSL link  : $(lock_state)"
	echo "waiting ${POC_WAIT} s for the PoC line to discharge..."
	for ((i = POC_WAIT; i > 0; i--)); do printf '\r  %2d s ' "$i"; sleep 1; done
	printf '\r'

	# Re-check: nothing may have turned it back on while we waited.
	v=$(des_read $POC_REG_HI $POC_REG_LO) || die "cannot re-read DES 0x02BC; PoC state UNKNOWN -- do NOT unplug"
	[ "$(poc_state "$v")" = off ] || die "PoC came back ON ($v) during the wait -- do NOT unplug"
	echo "PoC OFF ($v). Safe to unplug the cameras."
}

poc_on() {
	local v n ko=$KO board

	driver_loaded && die "driver already loaded; run '$0 off' first"
	[ -f "$ko" ] || die "$ko not found"
	if ko_moves_des "$ko"; then
		board=CS
	else
		board=ES
		des_to_strap
	fi
	echo "driver     : $ko (v$(modinfo -F version "$ko"), $board build)"

	dmesg -C
	insmod "$ko" || die "insmod failed"
	sleep 3

	v=$(des_read $POC_REG_HI $POC_REG_LO) || die "cannot read DES 0x02BC"
	echo "PoC 0x02BC = $v -> $(poc_state "$v")"
	echo "GMSL link  : $(lock_state)"
	n=$(dmesg | grep -c "Detected s5k3lu sensor")
	echo "sensors    : $n of 2 detected"
	dmesg | grep -E "s5k3lu.*(fail|error|not locked)" | head -5

	[ "$(poc_state "$v")" = on ] || die "PoC did not come on"
	[ "$n" -eq 2 ] || die "not every camera probed -- PoC is on with no driver for it; run '$0 off' before touching the cables"
	echo "PoC ON, both cameras up."
}

case "${1:-}" in
off)    poc_off ;;
on)     poc_on ;;
status) status ;;
*)      echo "usage: $0 off | on | status   (on loads the installed driver; KO=path.ko for another build)"; exit 1 ;;
esac
