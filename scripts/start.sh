#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
#
# Start the program and open its page in the browser, on macOS and Linux.
# Options are passed on, see src/README.md:
#
#	scripts/start.sh
#	scripts/start.sh 433.45 nfm
#	scripts/start.sh -P 8080
#
# On Windows, use start.bat.

root=$(cd "$(dirname "$0")/.." && pwd)

# The program opens the browser itself on macOS, but not on Linux.
port=8073
previous=
for arg; do
	[ "$previous" != -P ] || port=$arg
	previous=$arg
done

open_page() {
	# The first start compiles the program: wait for up to two minutes.
	i=0
	while [ $i -lt 240 ]; do
		kill -0 $$ 2>/dev/null || return
		if curl -s -o /dev/null --noproxy localhost \
			"http://localhost:$port/state"; then
			xdg-open "http://localhost:$port" >/dev/null 2>&1
			return
		fi
		sleep .5
		i=$((i + 1))
	done
}

if [ "$(uname)" = Linux ] && command -v xdg-open >/dev/null &&
	command -v curl >/dev/null; then
	open_page &
fi

exec "$root/src/run" web "$@"
