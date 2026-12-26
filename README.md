# Portails4

Portals4 is a Network Programming Interface which allows high-performance network communication.
This implementation uses UDP as a transport layer, other transports can be implemented easily.

Set `PORTALS4_NET` to an IPv4 address with an optional CIDR prefix to select a
local interface, for example `192.168.0.187/32` for a specific address or
`192.168.0.0/16` for a subnet. Without a prefix, the classful IPv4 prefix is
used: /8 for class A, /16 for class B, and /24 for class C. Addresses outside
these classes default to /32. The selected interface's own netmask determines
UDP node IDs and peer addressing. If `PORTALS4_NET` is unset, it defaults to
`127.0.0.0/24`.


This repository has been created following the Sandia specification for Portals 4.3.
All the documentation about Portals functions can be found [on Sandia's website](https://www.sandia.gov/app/uploads/sites/144/2023/03/portals43.pdf).

## How to build
EQ and MD allocation is centralized behind object-specific accessors, backed
by DPDK mempools of 1024 objects each per library context, shared by its
interfaces. Exhaustion returns `PTL_NO_SPACE` and clears the output handle;
releasing objects returns them to the pool. Generic
`xmalloc`/`xcalloc`/`xreallocarray`/`xfree` use DPDK allocation, including
polling device arrays and their growth. Array allocation helpers check size
multiplication for overflow and abort with a diagnostic on failure.
Device, library-context, and timer-queue mutex operations use accessors defined
in their owning source files. Device and timer-queue locks use dynamically
initialized DPDK ticket locks; their destroy accessors are no-ops because
ticket locks require no cleanup. The library-context lock remains a pthread
mutex.

`PtlInit` initializes DPDK EAL using whitespace-separated arguments from
`PORTALS4_DPDK` (shell quoting is not interpreted). Without this variable, EAL
uses its defaults. Do not call `rte_eal_init` separately before `PtlInit`.
For example:
```
export PORTALS4_DPDK="--lcores 0@<allowed-cpu> --no-huge --no-pci --no-shconf --no-telemetry"
./build/examples/dpdk_init
```
The initialization example calls `PtlFini` and then `rte_eal_cleanup`.
Release all Portals resources and call `PtlFini` before `rte_eal_cleanup`.
Meson requires `libdpdk` via `pkg-config`.

Run the following commands to build the library :
```
$ meson setup build
$ cd build
$ ninja
```
## How to test
A DPDK PUT benchmark is built as `build/examples/dpdk_core_bench`. Set
`PORTALS4_DPDK` to select one main lcore and one or more worker lcores, and
`PORTALS4_NET` to select the network on each host. Start the target with:
```
./build/examples/dpdk_core_bench 1
```
Once ready, it prints its node ID and one `pid/pt_index` endpoint per worker.
Start an initiator with the same number of workers:
```
./build/examples/dpdk_core_bench 0 500 1000000 <target_nid> <pid_0>/<pt_index_0> ...
```
The target runs until Ctrl-C, then stops its workers and releases resources.
The initiator requires a positive 64-bit total message count immediately
after the payload size. The count is divided across
workers, including any remainder. The benchmark uses a shared payload mempool
and one pre-bound MD per worker. Payload sizes are 1 to 2048 bytes. Each worker
uses a 1024-PUT queue; the transport permits 1024 unacknowledged packets per
connection. PUTs requiring multiple packets may consume multiple window slots.

A [examples](./examples) folder is present on the root of the project.

Some examples using Portals functions can be found. To execute them:
```
$ cd build
$ ./examples/<name of the example>
```

To execute all tests :
```
$ cd build
$ ninja
$ meson test
```

## Architecture

The project is divided in 4 layers :
- The **Portals** layer which is the front-end exposing the Portals API,
- The **swptl** layer which makes the link between the back-end and the front-end layer. It implements the logic of Portals (as the events generation, triggered operation management, reception matching, ...),
- The **bximsg** layer which is used for retransmission and packetization,
- The **bxipkt layer** which is the transport layer.

The current version of Portails4 implements UDP transport communication.

## About

This repository is named Portails4 which means Portals4 in French.
