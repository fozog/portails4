#!/bin/sh
set -eu

program=$1
output=$(mktemp)
trap 'rm -f "$output"' EXIT

reject() {
	expected=$1
	shift
	if "$program" "$@" >"$output" 2>&1; then
		echo "Benchmark accepted invalid arguments: $*" >&2
		exit 1
	fi
	if ! grep -q "$expected" "$output"; then
		cat "$output" >&2
		exit 1
	fi
}

reject 'Usage:' 1 1000000
reject 'Usage:' 0 500
reject 'Usage:' 0 500 1 1
for count in 0 -1 invalid 1x 18446744073709551616; do
	reject 'Invalid total_messages' 0 500 "$count" 1 1/0
done
