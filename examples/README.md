## Examples

In this folder, you can find examples where the Portals functions are used.

#

* **dpdk_init** : initialize DPDK EAL and Portals, then clean up both. See the
  root README for build requirements and an example invocation.

* **dpdk_core_bench** : the target prints the initiator arguments, including one
  `<pid>/<pt_index>` pair per worker. Pass those pairs unchanged after
  `0 <msg_size> <target_nid>`, for example `0 500 1 1/0 2/3`. Run both
  processes with the same number of worker lcores. The main lcore only launches
  and monitors workers, reporting completed messages and interval throughput
  every five seconds. Initiator buffers come from a shared DPDK mempool, with
  one pre-bound memory descriptor per worker.

* **get_id** : example to get our different id depending of the logical/physical interface.

* **init_queue** : show the initalization of the interface, setup a buffer for incoming messages and get an event into the event queue.

* **put_to_self** : show the sending of a message to oneself and handle completion events.

* **put_to_self_logical** : desmonstrate the sending of a message and its ack using a logical interface. 

* **hello** : send messages from a client to a server (physical addressing).
  Both programs initialize DPDK EAL and select the DPDK EQ and MD allocators,
  overriding `PORTALS4_DPDK`; put EAL options before `--` and application
  arguments after it. Use suitable separate DPDK configurations when running
  both processes. For example, without huge pages or PCI devices, and with an
  allowed CPU number substituted for `<cpu>`:
    - server: `server --lcores '0@<cpu>' --no-pci -- [number of messages]`
    - client: `client --lcores '0@<cpu>' --no-pci -- <server nid> <number of messages>`
  The client binds its reusable send buffer once; the server posts its persistent
  receive buffer once, and both registrations are reused for the message loop.

  On x86, the client reports per-completed-message minimum, maximum and average
  TSC ticks for send, send-event wait, acknowledgement wait, and total
  round trip. Ctrl-C prints statistics for completed messages; an interrupted
  in-flight operation is excluded. TSC ticks are not necessarily CPU clock cycles.

* **search** : example to use PtlMESearch.
    
* **get_matching** : perform a get operation from a client to a server. This example uses PTL_ME_MANAGE_LOCAL to enable local offset and send messages.
    - client : try to `get` a message from the specified server. Usage: `client <server nid> [number of messages we want to get]`
    - server : expose a buffer with messages in the priority list. Usage: `server [number of possible messages to get]`

* **ping_pong** : logical addressing example. We initalize two logical interfaces which communicate through put events. 
    Usage: `ping_pong [number of ping pong]`

* **reduce** : example to use atomic and triggered operation used to reduce operation.
