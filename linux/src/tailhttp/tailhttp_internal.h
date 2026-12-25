#pragma once

#include "tailhttp.h"

#include <pthread.h>
#include <stdatomic.h>

struct tailhttp_conn {
    int fd;
    char peer_ip[64];
    uint16_t peer_port;
    uint8_t *rx_buf;
    size_t rx_len;
    size_t rx_pos;
    size_t rx_cap;
    int64_t content_length;
    bool chunked;
    bool response_sent;
    bool keep_alive;
    bool body_complete;
    bool send_failed;
    bool is_head;
    tailhttp_server_t *srv;
    /* Slot bookkeeping, guarded by srv->conns_mu (peer_ip is set before insert). */
    uint64_t seq;
    bool authed;
    bool evicted;
    /* Owned by the connection thread: monotonic ms, 0 = none. */
    int64_t deadline_ms;
};

/* Connection limits. Loopback (the local Tailscale proxy) has no per-source cap. */
#define TAILHTTP_MAX_CONNS          64
#define TAILHTTP_EVICT_SLACK        16
#define TAILHTTP_MAX_CONNS_PER_PEER 16
#define TAILHTTP_TRUSTED_PEERS      16

struct tailhttp_server {
    char bind_addr[64];
    uint16_t port;
    int listen_fd;
    int wake_pipe[2];
    tailhttp_handler_cb on_request;
    tailhttp_is_streaming_cb is_streaming;
    void *userdata;
    pthread_t accept_thread;
    bool started;
    atomic_bool running;
    atomic_int active_conns;
    bool private_peers_only;
    pthread_mutex_t conns_mu;
    tailhttp_conn_t *conns[TAILHTTP_MAX_CONNS + TAILHTTP_EVICT_SLACK];
    char trusted[TAILHTTP_TRUSTED_PEERS][64];
    unsigned trusted_next;
    uint64_t next_seq;
};
