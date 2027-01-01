#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-only
#
# Search the oscillator of the board for further ranges, on macOS and Linux. See
# docs/register-search.md. It takes hours, Ctrl+C ends it with a report:
#
#	scripts/register-search.sh
#
# The report is written to the current folder. Options as for src/run.

set -e

root=$(cd "$(dirname "$0")/.." && pwd)
exec "$root/src/run" "$@" registers
