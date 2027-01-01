#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-only
#
# Check the board and write a report to send, on macOS and Linux:
#
#	scripts/diagnose.sh
#
# The report is written to the current folder. Options as for src/run.

set -e

root=$(cd "$(dirname "$0")/.." && pwd)
exec "$root/src/run" "$@" diagnose
