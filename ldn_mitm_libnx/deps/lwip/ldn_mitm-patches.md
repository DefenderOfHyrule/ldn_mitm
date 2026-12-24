# Local changes to lwIP 2.2.1

lwIP is vendored unmodified (tag STABLE-2_2_1, `src/core` without IPv6,
`src/api`, `src/include`) except for:

1. `src/api/sockets.c`, `free_socket_locked()`: reset `select_waiting` when a
   socket slot is finally freed. With `LWIP_NETCONN_FULLDUPLEX`, a thread
   waiting in `poll()` on a socket that another thread closes cannot decrement
   the counter afterwards (the socket is already pending free), and the next
   `alloc_socket()` asserts on the stale count. Games close sockets from one
   thread while another waits on them, so ldn_mitm hits this.

Configuration lives outside this directory: `src/net/lwipopts.h` and
`src/net/arch/`.
