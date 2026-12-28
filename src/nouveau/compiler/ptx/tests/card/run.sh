#!/bin/sh
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 REVYTECH, Inc.
#
# Make the card programs, run them on a device, compare.
#
# usage: sh run.sh --libcuda PATH --compiler PATH --runner PATH --out DIR [--device N] [NAME...]
#
#   --libcuda   the libcuda of the driver (opened by path)
#   --compiler  nvptx-compile (the driver runs it on the PTX; the programs are also built with it first)
#   --runner    the nvptx_card_runner of the build
#   --out       an empty directory: the programs, the inputs, the answers, the report
#
# The report is OUT/report.txt (the lines the comparison prints), the measured error of the unit is
# OUT/unit_error.txt, the machine readable summary is OUT/report.json.  Exit status: 0 all passed, 1 a program
# failed or ran in part, 3 none failed and some did not run, 2 a wrong command line.

here=$(cd "$(dirname "$0")" && pwd)
libcuda= compiler= runner= out= device=0
while [ $# -gt 0 ]; do
	case $1 in
	--libcuda|--compiler|--runner|--out|--device)
		case ${2-} in
		''|--*) echo "run.sh: no value for $1" >&2; exit 2 ;;
		esac
		case $1 in
		--libcuda) libcuda=$2 ;;
		--compiler) compiler=$2 ;;
		--runner) runner=$2 ;;
		--out) out=$2 ;;
		--device) device=$2 ;;
		esac
		shift 2 ;;
	--*) echo "run.sh: unknown option $1" >&2; exit 2 ;;
	*) break ;;
	esac
done
if [ -z "$libcuda" ] || [ -z "$compiler" ] || [ -z "$runner" ] || [ -z "$out" ]; then
	sed -n '/^# usage/,/^$/p' "$0" | sed 's/^# \{0,1\}//' >&2
	exit 2
fi
mkdir -p "$out" || exit 2
python3 "$here/card_gen.py" "$out" "$compiler" "$@"
status=$?
if [ $status -ge 2 ]; then
	echo "run.sh: the programs were not made (status $status)" >&2
	exit $status
fi
[ $status -eq 1 ] && echo "run.sh: some programs were refused by the compiler; they will be reported NOT RUN"
"$runner" --libcuda "$libcuda" --compiler "$compiler" --device "$device" "$out" "$@"
status=$?
if [ $status -ge 2 ]; then
	echo "run.sh: the runner did not start (status $status)" >&2
	exit $status
fi
python3 "$here/card_compare.py" "$out" --json "$out/report.json" "$@" > "$out/report.txt"
status=$?
cat "$out/report.txt"
echo "report: $out/report.txt  unit error: $out/unit_error.txt  summary: $out/report.json"
exit $status
