/**
 * @file raft_transport.c
 * @brief Raft UDP RPC transport loop, address resolution, and public node API.
 *
 * Extracted from raft_consensus.c.
 *
 * @copyright MIT License
 */

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "raft_internal.h"

int
_raft_parse_host_port(const char* addr_str, char* out_host, size_t host_cap, uint16_t* out_port)
{
    if (!addr_str || !out_host || host_cap == 0 || !out_port) {
        return -1;
    }

    const char* colon = strrchr(addr_str, ':');
    if (!colon || colon[1] == '\0') {
        return -1;
    }

    char*         endp = NULL;
    unsigned long p = strtoul(colon + 1, &endp, 10);
    if (!endp || *endp != '\0' || p > 65535UL) {
        return -1;
    }

    size_t hlen = (size_t)(colon - addr_str);
    if (hlen >= host_cap) {
        return -1;
    }
    if (hlen == 0) {
        out_host[0] = '\0';
    } else {
        memcpy(out_host, addr_str, hlen);
        out_host[hlen] = '\0';
    }
    *out_port = (uint16_t)p;
    return 0;
}

int
_raft_resolve_ipv4(const char* host, uint16_t port, int for_bind, struct sockaddr_in* out_addr)
{
    memset(out_addr, 0, sizeof(*out_addr));
    out_addr->sin_family = AF_INET;
    out_addr->sin_port = htons(port);

    if (!host || host[0] == '\0') {
        out_addr->sin_addr.s_addr = htonl(for_bind ? INADDR_ANY : INADDR_LOOPBACK);
        return 0;
    }

    if (strcmp(host, "localhost") == 0) {
        out_addr->sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        return 0;
    }

    if (inet_pton(AF_INET, host, &out_addr->sin_addr) == 1) {
        return 0;
    }

    struct addrinfo hints;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;

    struct addrinfo* res = NULL;
    if (getaddrinfo(host, NULL, &hints, &res) != 0 || !res) {
        return -1;
    }
    const struct sockaddr_in* sin = (const struct sockaddr_in*)res->ai_addr;
    out_addr->sin_addr = sin->sin_addr;
    freeaddrinfo(res);
    return 0;
}

static void
raft_transport_loop(void* arg)
{
    csilk_raft_node_t* node = (csilk_raft_node_t*)arg;
    uint8_t*           rx_buf = malloc(CSILK_RAFT_RPC_MAX_PACKET);
    uint8_t*           tx_buf = malloc(CSILK_RAFT_RPC_MAX_PACKET);
    if (!rx_buf || !tx_buf) {
        free(rx_buf);
        free(tx_buf);
        return;
    }

    for (;;) {
        csilk_mutex_lock(&node->mutex);
        int stop = node->transport_stop;
        int fd = node->listen_fd;
        csilk_mutex_unlock(&node->mutex);

        if (stop) {
            break;
        }

        if (fd >= 0) {
            struct pollfd pfd;
            pfd.fd = fd;
            pfd.events = POLLIN;
            pfd.revents = 0;
            int prc = poll(&pfd, 1, 10);
            if (prc > 0 && (pfd.revents & POLLIN)) {
                for (;;) {
                    struct sockaddr_in src_addr = {0};
                    socklen_t          slen = sizeof(src_addr);
                    ssize_t            n = recvfrom(fd,
                                         rx_buf,
                                         CSILK_RAFT_RPC_MAX_PACKET,
                                         0,
                                         (struct sockaddr*)&src_addr,
                                         &slen);
                    if (n < 0) {
                        if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) {
                            break;
                        }
                        break;
                    }
                    if (n > 0) {
                        size_t reply_len = 0;
                        if (_raft_handle_rpc_packet(node,
                                                    rx_buf,
                                                    (size_t)n,
                                                    &src_addr,
                                                    tx_buf,
                                                    CSILK_RAFT_RPC_MAX_PACKET,
                                                    &reply_len) == 0 &&
                            reply_len > 0) {
                            (void)sendto(
                                fd, tx_buf, reply_len, 0, (const struct sockaddr*)&src_addr, slen);
                        }
                    }
                }
            }
        } else {
            struct timespec req = {0, 10000000L};
            nanosleep(&req, NULL);
        }

        (void)csilk_raft_node_tick(node, 0);
    }

    free(rx_buf);
    free(tx_buf);
}

int
csilk_raft_node_add_peer(csilk_raft_node_t* node, const char* peer_id, const char* peer_addr)
{
    if (!node || !peer_id || !peer_addr) {
        return -1;
    }

    csilk_mutex_lock(&node->mutex);
    for (size_t i = 0; i < node->peer_count; i++) {
        if (strcmp(node->peers[i].peer_id, peer_id) == 0) {
            snprintf(node->peers[i].peer_addr, sizeof(node->peers[i].peer_addr), "%s", peer_addr);
            node->peers[i].addr_resolved = 0;
            if (node->membership.state == CSILK_RAFT_CONF_STABLE) {
                for (size_t m = 0; m < node->membership.old_count; m++) {
                    if (strcmp(node->membership.old_nodes[m].id, peer_id) == 0) {
                        snprintf(node->membership.old_nodes[m].addr,
                                 sizeof(node->membership.old_nodes[m].addr),
                                 "%s",
                                 peer_addr);
                        break;
                    }
                }
            }
            csilk_raft_topology_cb_t top_cb = node->topology_cb;
            void*                    top_ud = node->topology_user_data;
            csilk_mutex_unlock(&node->mutex);
            if (top_cb) {
                top_cb(node, CSILK_RAFT_TOPOLOGY_NODE_JOINED, peer_id, peer_addr, top_ud);
            }
            return 0;
        }
    }

    if (node->peer_count >= CSILK_RAFT_MAX_PEERS) {
        csilk_mutex_unlock(&node->mutex);
        return -1;
    }

    csilk_raft_peer_t* peer = &node->peers[node->peer_count++];
    memset(peer, 0, sizeof(*peer));
    snprintf(peer->peer_id, sizeof(peer->peer_id), "%s", peer_id);
    snprintf(peer->peer_addr, sizeof(peer->peer_addr), "%s", peer_addr);
    peer->next_index = node->last_log_index + 1ULL;
    peer->match_index = 0;

    if (node->membership.state == CSILK_RAFT_CONF_STABLE) {
        int found = 0;
        for (size_t m = 0; m < node->membership.old_count; m++) {
            if (strcmp(node->membership.old_nodes[m].id, peer_id) == 0) {
                found = 1;
                break;
            }
        }
        if (!found && node->membership.old_count < CSILK_RAFT_MAX_MEMBERS) {
            snprintf(node->membership.old_nodes[node->membership.old_count].id,
                     sizeof(node->membership.old_nodes[node->membership.old_count].id),
                     "%s",
                     peer_id);
            snprintf(node->membership.old_nodes[node->membership.old_count].addr,
                     sizeof(node->membership.old_nodes[node->membership.old_count].addr),
                     "%s",
                     peer_addr);
            node->membership.old_count++;
        }
    }

    csilk_raft_topology_cb_t top_cb = node->topology_cb;
    void*                    top_ud = node->topology_user_data;
    csilk_mutex_unlock(&node->mutex);
    if (top_cb) {
        top_cb(node, CSILK_RAFT_TOPOLOGY_NODE_JOINED, peer_id, peer_addr, top_ud);
    }
    return 0;
}

int
csilk_raft_node_listen(csilk_raft_node_t* node, const char* bind_addr)
{
    if (!node || !bind_addr) {
        return -1;
    }

    char     host[128];
    uint16_t port = 0;
    if (_raft_parse_host_port(bind_addr, host, sizeof(host), &port) != 0) {
        return -1;
    }

    struct sockaddr_in sin = {0};
    if (_raft_resolve_ipv4(host, port, 1, &sin) != 0) {
        return -1;
    }

    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) {
        return -1;
    }

    int opt = 1;
    (void)setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0) {
        close(fd);
        return -1;
    }

    if (bind(fd, (const struct sockaddr*)&sin, sizeof(sin)) != 0) {
        close(fd);
        return -1;
    }

    struct sockaddr_in bound = {0};
    socklen_t          blen = sizeof(bound);
    if (getsockname(fd, (struct sockaddr*)&bound, &blen) != 0) {
        close(fd);
        return -1;
    }

    csilk_mutex_lock(&node->mutex);
    /* Re-binding closes the old listen fd. If the transport thread is running
     * and still holds a stale copy of that fd outside the lock, closing it
     * underneath would let it poll/recv/send on a number that the OS may
     * reuse. Stop and join the transport BEFORE closing or swapping listen_fd. */
    int rebind_transport_running = node->transport_running;
    if (rebind_transport_running) {
        node->transport_stop = 1;
        node->started = 0;
        csilk_cond_broadcast(&node->commit_cond);
        csilk_mutex_unlock(&node->mutex);
        (void)csilk_thread_join(&node->transport_thread);

        csilk_mutex_lock(&node->mutex);
        node->transport_running = 0;
        node->transport_stop = 0;
    }
    if (node->listen_fd >= 0) {
        close(node->listen_fd);
    }
    node->listen_fd = fd;
    node->listen_port = ntohs(bound.sin_port);
    snprintf(node->listen_addr, sizeof(node->listen_addr), "%s", bind_addr);
    if (rebind_transport_running && node->listen_fd >= 0 && !node->transport_running) {
        if (csilk_thread_create(&node->transport_thread, raft_transport_loop, node) == 0) {
            node->transport_running = 1;
        }
    }
    csilk_mutex_unlock(&node->mutex);
    return 0;
}

uint16_t
csilk_raft_node_get_port(const csilk_raft_node_t* node)
{
    if (!node) {
        return 0;
    }
    csilk_raft_node_t* mutable_node = (csilk_raft_node_t*)node;
    csilk_mutex_lock(&mutable_node->mutex);
    uint16_t port = node->listen_port;
    csilk_mutex_unlock(&mutable_node->mutex);
    return port;
}

int
csilk_raft_node_start(csilk_raft_node_t* node)
{
    if (!node) {
        return -1;
    }

    csilk_mutex_lock(&node->mutex);
    uint64_t now = _csilk_raft_now_ms();
    node->started = 1;
    node->last_heartbeat_time = now;
    node->election_timeout_ms = _raft_pick_timeout_locked(node);

    if (node->peer_count == 0) {
        node->role = CSILK_RAFT_ROLE_LEADER;
        node->current_term++;
        (void)_raft_wal_save_meta_locked(node);
    } else if (node->listen_fd >= 0 && !node->transport_running) {
        node->transport_stop = 0;
        if (csilk_thread_create(&node->transport_thread, raft_transport_loop, node) == 0) {
            node->transport_running = 1;
        } else {
            csilk_mutex_unlock(&node->mutex);
            return -1;
        }
    }
    csilk_mutex_unlock(&node->mutex);
    return 0;
}

int
csilk_raft_node_stop(csilk_raft_node_t* node)
{
    if (!node) {
        return -1;
    }

    csilk_mutex_lock(&node->mutex);
    int            was_running = node->transport_running;
    csilk_thread_t tid = node->transport_thread;
    node->transport_stop = 1;
    node->started = 0;
    csilk_cond_broadcast(&node->commit_cond);
    csilk_mutex_unlock(&node->mutex);

    if (was_running) {
        (void)csilk_thread_join(&tid);
    }

    csilk_mutex_lock(&node->mutex);
    node->transport_running = 0;
    if (node->listen_fd >= 0) {
        close(node->listen_fd);
        node->listen_fd = -1;
        node->listen_port = 0;
    }
    csilk_mutex_unlock(&node->mutex);
    return 0;
}

int
csilk_raft_node_tick(csilk_raft_node_t* node, uint64_t now_ms)
{
    if (!node) {
        return -1;
    }

    uint64_t now = (now_ms > 0) ? now_ms : _csilk_raft_wal_now_ms();

    csilk_mutex_lock(&node->mutex);
    if (node->config.sync_policy == CSILK_RAFT_SYNC_INTERVAL_MS &&
        node->wal_store.pending_sync_entries > 0) {
        (void)_csilk_raft_wal_maybe_sync(&node->wal_store, now);
    }

    if (node->role == CSILK_RAFT_ROLE_LEADER) {
        if (now >= node->last_broadcast_time &&
            (now - node->last_broadcast_time) >= node->config.heartbeat_interval_ms) {
            _raft_broadcast_append_entries_locked(node);
        }
    } else if ((node->started || now_ms > 0) && node->peer_count > 0) {
        if (now >= node->last_heartbeat_time &&
            (now - node->last_heartbeat_time) >= node->election_timeout_ms) {
            _raft_start_election_locked(node, now);
        }
    }
    csilk_mutex_unlock(&node->mutex);
    return 0;
}

int
csilk_raft_replicate_wait(csilk_raft_node_t* node,
                          const uint8_t*     data,
                          size_t             len,
                          uint32_t           timeout_ms,
                          uint64_t*          out_index)
{
    if (!node || !data || len == 0) {
        return -1;
    }

    csilk_mutex_lock(&node->mutex);
    if (node->role != CSILK_RAFT_ROLE_LEADER) {
        csilk_mutex_unlock(&node->mutex);
        return -1;
    }

    uint64_t target_idx = 0;
    if (_raft_wal_append_locked(node, node->current_term, data, len, &target_idx) != 0) {
        csilk_mutex_unlock(&node->mutex);
        return -1;
    }

    if (_raft_membership_is_log_committed_locked(node, target_idx)) {
        if (node->commit_index < target_idx) {
            node->commit_index = target_idx;
            _raft_apply_committed_locked(node);
            _raft_membership_on_commit_locked(node);
            csilk_cond_broadcast(&node->commit_cond);
        }
        if (out_index) {
            *out_index = target_idx;
        }
        csilk_mutex_unlock(&node->mutex);
        _raft_flush_apply_callbacks(node);
        return 0;
    }

    _raft_broadcast_append_entries_locked(node);

    uint64_t deadline = _csilk_raft_now_ms() + (uint64_t)timeout_ms;
    while (node->commit_index < target_idx && node->role == CSILK_RAFT_ROLE_LEADER &&
           !node->transport_stop) {
        uint64_t now = _csilk_raft_now_ms();
        if (now >= deadline) {
            break;
        }
        uint64_t remain_ms = deadline - now;
        uint64_t slice_ms = remain_ms > 20ULL ? 20ULL : remain_ms;
        (void)csilk_cond_timedwait(&node->commit_cond, &node->mutex, slice_ms * 1000000ULL);
        if (node->commit_index < target_idx && node->role == CSILK_RAFT_ROLE_LEADER &&
            _csilk_raft_now_ms() - node->last_broadcast_time >=
                node->config.heartbeat_interval_ms) {
            _raft_broadcast_append_entries_locked(node);
        }
    }

    int ok = (node->commit_index >= target_idx) ? 0 : -1;
    if (ok == 0 && out_index) {
        *out_index = target_idx;
    }
    csilk_mutex_unlock(&node->mutex);
    _raft_flush_apply_callbacks(node);
    return ok;
}

int
csilk_raft_set_apply_cb(csilk_raft_node_t*             node,
                        csilk_raft_apply_cb_t          on_entry,
                        csilk_raft_snapshot_apply_cb_t on_snapshot,
                        void*                          user_data)
{
    if (!node) {
        return -1;
    }
    csilk_mutex_lock(&node->mutex);
    node->apply_cb = on_entry;
    node->snapshot_apply_cb = on_snapshot;
    node->apply_user_data = user_data;
    csilk_mutex_unlock(&node->mutex);
    return 0;
}

int
csilk_raft_replay_committed(csilk_raft_node_t* node)
{
    if (!node) {
        return -1;
    }
    csilk_mutex_lock(&node->mutex);
    if (node->snapshot_data && node->snapshot_len > 0 &&
        node->last_applied < node->snapshot_last_index) {
        node->last_applied = node->snapshot_last_index;
        if (node->snapshot_apply_cb) {
            node->snapshot_apply_cb_pending = 1;
        }
    }
    _raft_apply_committed_locked(node);
    csilk_mutex_unlock(&node->mutex);
    _raft_flush_apply_callbacks(node);
    return 0;
}
