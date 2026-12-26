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
On Ubuntu 26.04, install `dpdk`, `dpdk-dev`, `pkg-config`, Meson, Ninja, and a
C compiler. Meson discovers DPDK through `pkg-config` (`libdpdk`).

Run the following commands to build the library :
```
$ meson setup build
$ cd build
$ ninja
```
The VS Code C/C++ configuration uses `build/compile_commands.json` generated
by Meson, including the DPDK compiler and include flags.

`build/examples/dpdk_init` initializes DPDK EAL from its command-line
arguments, then initializes and finalizes Portals before cleaning up EAL.
For example, to run without huge pages or PCI devices, select an allowed CPU:
```
$ ./build/examples/dpdk_init --lcores '0@<allowed-cpu>' --no-huge --no-pci --no-shconf --no-telemetry
```
Replace `<allowed-cpu>` with a CPU in the process's allowed CPU set. For normal
DPDK operation, supply appropriate EAL options and configure huge pages and
devices as needed. This is an initialization check only: Portals still uses
the existing UDP transport. The hello client and server also initialize EAL;
see the [examples README](./examples/README.md) for their arguments.

EQ and MD objects always use DPDK mempools, so initialize EAL before calling
`PtlInit`. Each pool holds 1024 objects per library context, shared by its
interfaces; allocation returns `PTL_NO_SPACE` when exhausted. Release Portals
resources and call `PtlFini` before cleaning up EAL. The hello client and server
initialize EAL before `PtlInit`.

## How to test
Single-interface UDP progress with a zero timeout tries nonblocking receives
and sends directly, avoiding a readiness `poll`. Blocking waits and other
transports retain polling. This may increase empty receive attempts; compare
throughput to assess the tradeoff.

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
