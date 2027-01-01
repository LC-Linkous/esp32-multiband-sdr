#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
#
# Build the host program in a temporary directory and test it, no board
# required. Takes approx. two minutes, most of it in the sanitizer build:
#
#	tests/test.sh
#
# Optional tools: python3 for the simulated board, curl for the web server, node
# for the web page, shellcheck. PORT sets the port of the web server under test,
# PORT + 1 is used for rtl_tcp.

root=$(cd "$(dirname "$0")/.." && pwd)
here=$root/src
tests=$root/tests
port=${PORT:-28073}
url=http://127.0.0.1:$port
bad=0
windows=
case $(uname) in
MINGW* | MSYS* | CYGWIN*)
	windows=1
	: "${CC:=gcc}"
	;;
esac
server=
started=

tmp=$(mktemp -d) || exit 1

clean_up() {
	[ -z "$server" ] || kill "$server" 2>/dev/null
	rm -rf "$tmp"
}
trap clean_up EXIT
trap 'exit 1' HUP INT TERM

# Print the result of a command. On failure, also print its output.
check() {
	what=$1
	shift
	if "$@" >"$tmp/log" 2>&1; then
		echo "ok   $what"
	else
		echo "FAIL $what"
		sed 's/^/       /' "$tmp/log"
		bad=$((bad + 1))
	fi
}

skip() {
	echo "skip $1"
}

have() {
	command -v "$1" >/dev/null
}

# build OUTPUT [FLAG]...
build() {
	out=$1
	shift
	if [ "$(uname)" = Darwin ]; then
		set -- "$@" -framework AudioToolbox
	elif [ "$windows" ]; then
		set -- "$@" -D__USE_MINGW_ANSI_STDIO=1 -static -pthread \
			-lws2_32 -lwinmm -lsetupapi
	else
		set -- "$@" -lm -pthread
	fi
	${CC:-cc} -O2 -Wall -o "$out" "$here"/*.c "$@"
}

# The compiler can accept the option although the libraries are missing.
have_sanitizers() {
	echo 'int main(void) { return 0; }' >"$tmp/try.c"
	${CC:-cc} $sanitize -o "$tmp/try" "$tmp/try.c" 2>/dev/null &&
		"$tmp/try" 2>/dev/null
}

# exits STATUS COMMAND...: check the exit status
exits() {
	want=$1
	shift
	"$@" </dev/null
	got=$?
	[ $got = "$want" ] || { echo "exit status $got, not $want: $*"; false; }
}

# Decode 100 blocks of zero samples, 16 + 480 bytes each. The WAV file consists
# of the header only.
play_silence() {
	{ printf 'SDRREC1\n' && head -c 49600 /dev/zero; } >"$tmp/zero.rec"
	"$app" -R "$tmp/zero.rec" -w "$tmp/zero.wav" 2>&1 | grep '^0 packets$' &&
		[ "$(head -c 4 "$tmp/zero.wav")" = RIFF ] &&
		[ $(($(wc -c <"$tmp/zero.wav"))) = 44 ]
}

# answers STATUS PATH [CURL OPTION]...: check the HTTP status
answers() {
	want=$1
	path=$2
	shift 2
	got=$(curl -s --noproxy 127.0.0.1 -m 5 -o "$tmp/body" \
		-w '%{http_code}' "$@" "$url$path")
	[ "$got" = "$want" ] || { echo "$path: $got, not $want"; false; }
}

# /dev/null is not a serial port, the program thus runs without a board.
web_start() {
	cp "$here/index.html" "$here/bands.js" "$tmp"
	# macOS: do not open the browser.
	mkdir "$tmp/bin"
	printf '#!/bin/sh\n' >"$tmp/bin/open"
	chmod +x "$tmp/bin/open"
	PATH=$tmp/bin:$PATH "$app" -d /dev/null -w /dev/null -P "$port" \
		-T $((port + 1)) web 2440 cw </dev/null 2>"$tmp/server" &
	server=$!
	for _ in 1 2 3 4 5; do
		answers 200 /state && started=1 && return
		sleep 1
	done
	cat "$tmp/server"
	return 1
}

# same FILE FILE: cmp is not part of a basic MSYS2
same() {
	[ "$(cksum <"$1")" = "$(cksum <"$2")" ] || { echo "$2 differs"; false; }
}

web_page() {
	answers 200 / && same "$tmp/body" "$here/index.html" &&
		answers 200 /bands.js && same "$tmp/body" "$here/bands.js"
}

# Other web sites must not be able to change settings.
web_foreign() {
	answers 403 /state -H 'Host: example.com' &&
		answers 403 '/set?khz=446000' -X POST &&
		answers 405 '/set?khz=446000' -H 'X-Sdr: 1'
}

web_set() {
	answers 400 '/set?khz=nan' -X POST -H 'X-Sdr: 1' &&
		answers 400 '/set?khz=446000&gain=80' -X POST -H 'X-Sdr: 1' &&
		answers 200 '/set?khz=433450&mode=nfm' -X POST -H 'X-Sdr: 1' &&
		sleep 2 && answers 200 /state &&
		grep '"khz":433450.000,"mode":"NFM"' "$tmp/body"
}

web_json() {
	for path in /state /sweep /aircraft /nets /packets; do
		answers 200 $path || return
		node -e 'JSON.parse(require("fs").readFileSync(process.argv[1]))' \
			"$tmp/body" || return
	done
}

# Syntax of the script in index.html, it is not executed.
page_script() {
	node -e '
		const page = require("fs").readFileSync(process.argv[1], "utf8");
		const all = [...page.matchAll(/<script>([^]*?)<\/script>/g)];

		if (!all.length)
			throw new Error("no script found");
		all.forEach(m => new (require("vm").Script)(m[1]));
	' "$here/index.html"
}

# Limits of the band plan, and its size as given in README.md.
band_plan() {
	node -e '
		const fs = require("fs");
		const bands = require("vm").runInNewContext(
			fs.readFileSync(process.argv[1], "utf8") + ";BANDS");
		const n = bands.reduce((sum, b) => sum + b.ch.length, 0);
		const size = `${bands.length} bands and ${n} channels`;
		const wrong = bands.filter(b => !(b.from < b.to && b.step > 0) ||
			b.ch.some(([mhz]) => !(mhz >= b.from - 1e-6 &&
					       mhz <= b.to + 1e-6)));

		wrong.forEach(b => console.log("invalid:", b.name));
		if (!fs.readFileSync(process.argv[2], "utf8").includes(size))
			wrong.push(console.log("not in README.md:", size));
		process.exitCode = wrong.length ? 1 : 0;
	' "$here/bands.js" "$here/README.md"
}

for script in "$here/run" "$here/flash" "$tests"/*.sh "$root"/scripts/*.sh; do
	[ -f "$script" ] || continue
	name=${script#"$root"/}
	read -r first <"$script"
	case $first in
	*bash) check "syntax of $name" bash -n "$script" ;;
	*) check "syntax of $name" sh -n "$script" ;;
	esac
	if have shellcheck; then
		# ESP-IDF is not available here. Word splitting is intended in
		# this script, for the options of the compiler.
		check "shellcheck of $name" shellcheck -S warning \
			-e SC1090,SC1091,SC2086 "$script"
	fi
done

check "tuning table: build" ${CC:-cc} -Wall -o "$tmp/tuning" "$tests/tuning.c"
check "tuning table" "$tmp/tuning"

app=$tmp/sdr
check "build" build "$app"
if [ ! -x "$app" ]; then
	echo FAILED
	exit 1
fi
check "self-tests" "$app" --test

sanitize="-g -fsanitize=address,undefined -fno-sanitize-recover=all"
if have_sanitizers; then
	check "build with sanitizers" build "$tmp/checked" $sanitize
	check "self-tests with sanitizers" "$tmp/checked" --test
	# The smoke tests below use this build as well.
	[ ! -x "$tmp/checked" ] || app=$tmp/checked
else
	skip "sanitizers: not supported by the compiler"
fi

check "usage without arguments" exits 2 "$app"
check "usage for an invalid frequency" exits 2 "$app" 9999
check "file that is not a recording" exits 1 "$app" -R "$here/README.md"
check "recording without packets" play_silence

if have curl; then
	check "web server: start without a board" web_start
	if [ -n "$started" ]; then
		check "web server: files" web_page
		check "web server: foreign requests" web_foreign
		check "web server: settings" web_set
		if have node; then
			check "web server: JSON" web_json
		fi
	fi
	kill "$server" 2>/dev/null
	if [ "$windows" ]; then
		# There are no signals on Windows, kill ends it at once.
		wait "$server" 2>/dev/null
		skip "web server: exit, not possible on Windows"
	else
		check "web server: exit" wait "$server"
	fi
	server=
else
	skip "web server: requires curl"
fi

if python3 -c 'import pty' 2>/dev/null; then
	echo "with a simulated board:"
	PYTHONDONTWRITEBYTECODE=1 python3 "$tests/host.py" "$app" "$port" ||
		bad=$((bad + 1))
else
	skip "simulated board: requires python3, on macOS or Linux"
fi

if have node; then
	check "script of index.html" page_script
	check "band plan" band_plan
else
	skip "web page and band plan: require node"
fi

if [ $bad != 0 ]; then
	echo "$bad FAILED"
	exit 1
fi
echo "all passed"
