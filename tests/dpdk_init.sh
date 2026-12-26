#!/bin/sh
set -eu

cpu=$(awk '/^Cpus_allowed_list:/ { split($2, cpus, /[,-]/); print cpus[1]; found = 1 }
           END { if (!found) exit 1 }' /proc/self/status)

program=$1
shift
export PORTALS4_DPDK="--lcores 0@$cpu --no-huge --no-pci --no-shconf --no-telemetry $*"
exec "$program"
