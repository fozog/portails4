#!/usr/bin/bash
set -eu

dpdk_test_script=$1
server=$2
client=$3
tmpdir=$(mktemp -d)
server_pid=

cleanup() {
	status=$?
	if [ -n "$server_pid" ]; then
		kill "$server_pid" 2>/dev/null || true
		wait "$server_pid" 2>/dev/null || true
	fi
	if [ "$status" -ne 0 ]; then
		cat "$tmpdir/server.log" "$tmpdir/client.log" 2>/dev/null || true
	fi
	rm -f "$tmpdir/server.log" "$tmpdir/client.log"
	rmdir "$tmpdir"
}
trap cleanup EXIT

if sh "$dpdk_test_script" "$client" -- 1 invalid >"$tmpdir/client.log" 2>&1; then
	echo "Client accepted an invalid message count" >&2
	exit 1
fi
grep -q "Invalid number of messages: invalid" "$tmpdir/client.log"

if sh "$dpdk_test_script" "$server" -- invalid >"$tmpdir/server.log" 2>&1; then
	echo "Server accepted an invalid message count" >&2
	exit 1
fi
grep -q "An invalid character was found" "$tmpdir/server.log"

sh "$dpdk_test_script" "$server" -- 2 >"$tmpdir/server.log" 2>&1 &
server_pid=$!
attempt=0
until grep -q "Server is ready" "$tmpdir/server.log"; do
	if ! kill -0 "$server_pid" 2>/dev/null || [ "$attempt" -ge 100 ]; then
		echo "Server failed to become ready" >&2
		exit 1
	fi
	sleep 0.1
	attempt=$((attempt + 1))
done

timeout 15s sh "$dpdk_test_script" "$client" -- 1 2 >"$tmpdir/client.log" 2>&1
grep -q "Completed messages: 2" "$tmpdir/client.log"
attempt=0
while kill -0 "$server_pid" 2>/dev/null; do
	if [ "$attempt" -ge 100 ]; then
		echo "Server failed to exit" >&2
		exit 1
	fi
	sleep 0.1
	attempt=$((attempt + 1))
done
wait "$server_pid"
server_pid=
