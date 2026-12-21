## Examples

In this folder, you can find examples where the Portals functions are used.

#

* **get_id** : example to get our different id depending of the logical/physical interface.

* **init_queue** : show the initalization of the interface, setup a buffer for incoming messages and get an event into the event queue.

* **put_to_self** : show the sending of a message to oneself and handle completion events.

* **put_to_self_logical** : desmonstrate the sending of a message and its ack using a logical interface. 

* **hello** : send messages from a client to a server (physical addressing). See the source files for a detailed usage.
    - client : send messages and receive their acknowledgements. Usage: `client <server nid> <number of messages>`. On x86, it reports per-completed-message minimum, maximum and average TSC ticks for setup and send, send-event wait, acknowledgement wait, and total round trip. Ctrl-C prints statistics for completed messages; an interrupted in-flight operation is excluded. TSC ticks are not necessarily CPU clock cycles.
    - server : receive the message and read it. Usage `server [number of messages to wait]`

* **search** : example to use PtlMESearch.
    
* **get_matching** : perform a get operation from a client to a server. This example uses PTL_ME_MANAGE_LOCAL to enable local offset and send messages.
    - client : try to `get` a message from the specified server. Usage: `client <server nid> [number of messages we want to get]`
    - server : expose a buffer with messages in the priority list. Usage: `server [number of possible messages to get]`

* **ping_pong** : logical addressing example. We initalize two logical interfaces which communicate through put events. 
    Usage: `ping_pong [number of ping pong]`

* **reduce** : example to use atomic and triggered operation used to reduce operation.
