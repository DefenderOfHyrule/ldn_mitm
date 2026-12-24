#pragma once

#define NO_SYS                          0
#define SYS_LIGHTWEIGHT_PROT            1
#define LWIP_TCPIP_CORE_LOCKING         1
#define LWIP_TCPIP_CORE_LOCKING_INPUT   0
#define LWIP_NETCONN_SEM_PER_THREAD     1
#define LWIP_NETCONN_FULLDUPLEX         1
#define LWIP_ERRNO_STDINCLUDE           1
#define LWIP_TIMEVAL_PRIVATE            0
#define LWIP_SOCKET_EXTERNAL_HEADERS    0

#define TCPIP_THREAD_NAME               "lwip_tcpip"
#define TCPIP_THREAD_STACKSIZE          0x4000
#define TCPIP_THREAD_PRIO               38
#define TCPIP_MBOX_SIZE                 256
#define DEFAULT_THREAD_STACKSIZE        0x4000
#define DEFAULT_THREAD_PRIO             38

#define MEM_LIBC_MALLOC                 0
#define MEM_CUSTOM_ALLOCATOR            1
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif
void *ldn_lwip_malloc(size_t size);
void *ldn_lwip_calloc(size_t count, size_t size);
void ldn_lwip_free(void *pointer);
#ifdef __cplusplus
}
#endif
#define MEM_CUSTOM_MALLOC               ldn_lwip_malloc
#define MEM_CUSTOM_CALLOC               ldn_lwip_calloc
#define MEM_CUSTOM_FREE                 ldn_lwip_free
#define MEMP_MEM_MALLOC                 1
#define MEM_ALIGNMENT                   8
#define MEMP_NUM_NETCONN                64

#define LWIP_IPV4                       1
#define LWIP_IPV6                       0
#define LWIP_ARP                        0
#define LWIP_ETHERNET                   0
#define LWIP_ICMP                       1
#define LWIP_RAW                        0
#define LWIP_UDP                        1
#define LWIP_TCP                        1
#define LWIP_DHCP                       0
#define LWIP_AUTOIP                     0
#define LWIP_ACD                        0
#define LWIP_IGMP                       0
#define LWIP_DNS                        0
#define IP_FORWARD                      0
#define IP_REASSEMBLY                   1
#define IP_FRAG                         1
#define IP_REASS_MAX_PBUFS              64
#define IP_SOF_BROADCAST                0
#define IP_SOF_BROADCAST_RECV           0

#define LWIP_NETIF_LOOPBACK             1
#define LWIP_LOOPBACK_MAX_PBUFS         64
#define LWIP_HAVE_LOOPIF                0
#define LWIP_NETIF_API                  1
#define LWIP_NETIF_STATUS_CALLBACK      0
#define LWIP_NETIF_LINK_CALLBACK        0

#define TCP_MSS                         1360
#define TCP_WND                         (8 * TCP_MSS)
#define TCP_SND_BUF                     (8 * TCP_MSS)
#define TCP_SND_QUEUELEN                ((4 * TCP_SND_BUF) / TCP_MSS)
#define TCP_QUEUE_OOSEQ                 1
#define TCP_LISTEN_BACKLOG              1
#define LWIP_TCP_KEEPALIVE              1
#define LWIP_TCP_TIMESTAMPS             0

#define LWIP_NETCONN                    1
#define LWIP_SOCKET                     1
#define LWIP_COMPAT_SOCKETS             0
#define LWIP_POSIX_SOCKETS_IO_NAMES     0
#define LWIP_SOCKET_OFFSET              0
#define LWIP_SOCKET_SELECT              1
#define LWIP_SOCKET_POLL                1
#define LWIP_SO_SNDTIMEO                1
#define LWIP_SO_RCVTIMEO                1
#define LWIP_SO_RCVBUF                  1
#define LWIP_SO_LINGER                  0
#define SO_REUSE                        1
#define SO_REUSE_RXTOALL                1
#define RECV_BUFSIZE_DEFAULT            (64 * 1024)
#define DEFAULT_UDP_RECVMBOX_SIZE       128
#define DEFAULT_TCP_RECVMBOX_SIZE       64
#define DEFAULT_ACCEPTMBOX_SIZE         16
#define DEFAULT_RAW_RECVMBOX_SIZE       16
#define LWIP_FIONREAD_LINUXMODE         0

#define CHECKSUM_GEN_IP                 1
#define CHECKSUM_GEN_UDP                1
#define CHECKSUM_GEN_TCP                1
#define CHECKSUM_GEN_ICMP               1
#define CHECKSUM_CHECK_IP               1
#define CHECKSUM_CHECK_UDP              1
#define CHECKSUM_CHECK_TCP              1
#define CHECKSUM_CHECK_ICMP             1

#define LWIP_STATS                      0
#define LWIP_STATS_DISPLAY              0
#define LWIP_PERF                       0
