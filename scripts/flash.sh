#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-only
#
# Build the firmware and write it to the board, on macOS and Linux. Finds the
# port, or asks for it:
#
#	scripts/flash.sh
#	scripts/flash.sh /dev/ttyUSB0
#	scripts/flash.sh --xiao [PORT]
#	scripts/flash.sh --xiao-external [PORT]
#
# --xiao: Seeed XIAO ESP32-C6, antenna on the board. --xiao-external: the same
# board, antenna on the connector.
#
# On Windows, use flash.bat.

set -e

root=$(cd "$(dirname "$0")/.." && pwd)

board=
case ${1-} in
--xiao | --xiao-external)
	board=${1#--}
	shift
	;;
esac

if [ $# -gt 1 ] || [ "${1#-}" != "${1-}" ]; then
	echo "usage: scripts/flash.sh [--xiao | --xiao-external] [PORT]" >&2
	exit 2
fi

# The built-in USB port of the chip. Boards with two ports are flashed through
# the other one. The XIAO has only this one.
is_native() {
	local usb=${SYS_TTY:-/sys/class/tty}/${1##*/}/device/..

	[ "$(cat "$usb/idVendor" "$usb/idProduct" 2>/dev/null)" = "303a
1001" ]
}

ports=()
find_ports() {
	local p

	ports=()
	for p in ${PORTS:-/dev/ttyUSB* /dev/ttyACM* /dev/cu.usb* /dev/cu.wch* \
		/dev/cu.SLAB*}; do
		[ -e "$p" ] || continue
		if [ -n "$board" ] || ! is_native "$p"; then
			ports+=("$p")
		fi
	done
}

choose_port() {
	local i n

	find_ports
	if [ ${#ports[@]} = 0 ]; then
		echo "No port found. Connect the UART port of the board with a" \
			"cable that carries data." >&2
		exit 1
	fi
	if [ ${#ports[@]} = 1 ]; then
		port=${ports[0]}
		return
	fi
	echo "Several ports. To find the right one, unplug the UART cable of" \
		"the board and see which one disappears:"
	for i in "${!ports[@]}"; do
		echo "  $((i + 1))) ${ports[i]}"
	done
	read -r -p "Number: " n
	if ! [[ $n =~ ^[0-9]+$ ]] || [ "$n" -lt 1 ] ||
		[ "$n" -gt ${#ports[@]} ]; then
		echo "Not a number from 1 to ${#ports[@]}" >&2
		exit 1
	fi
	port=${ports[n - 1]}
}

port=${1-}
[ -n "$port" ] || choose_port
if [ ! -e "$port" ]; then
	echo "$port does not exist" >&2
	exit 1
fi
if [ ! -w "$port" ]; then
	echo "No permission for $port. On Linux, run this, then log out and" \
		"in again:" >&2
	echo "  sudo usermod -aG dialout \$USER" >&2
	exit 1
fi

echo "Flashing the board on $port. This replaces what is on it."
if ! "$root/src/flash" -DSDR_BOARD="$board" -p "$port"; then
	[ -z "$board" ] || echo "If this firmware is already on the XIAO: hold B," \
		"press R, release B, then try again." >&2
	exit 1
fi
echo
if [ -n "$board" ]; then
	echo "Next: unplug the board, plug it in again and run scripts/start.sh"
else
	echo "Next: connect the native USB port as well and run scripts/start.sh"
fi
