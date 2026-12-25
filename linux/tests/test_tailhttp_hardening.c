/* Connection slots cannot be used up to lock people out, and public sources
 * are dropped when the listener asks for private ones only. */
#include "tailhttp/tailhttp.h"
#include "util/tr_netaddr.h"

#undef NDEBUG
#include <assert.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

static void handler(tailhttp_conn_t *conn, const tailhttp_req_t *req, void *ud) {
    (void)ud;
    if (strcmp(req->path, "/login") == 0) tailhttp_mark_authenticated(conn);
    tailhttp_send_json(conn, 200, "{}", 2, NULL);
}

static tailhttp_server_t *serve(const char *bind_addr, bool private_only) {
    tailhttp_config_t cfg = {0};
    cfg.bind_addr = bind_addr;
    cfg.on_request = handler;
    cfg.private_peers_only = private_only;
    tailhttp_server_t *srv = tailhttp_create(&cfg);
    assert(srv != NULL && tailhttp_start(srv) == 0);
    return srv;
}

static int dial(const char *ip, uint16_t port) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    assert(fd >= 0);
    struct timeval tv = { .tv_sec = 5, .tv_usec = 0 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    struct sockaddr_in addr = { .sin_family = AF_INET, .sin_port = htons(port) };
    assert(inet_pton(AF_INET, ip, &addr.sin_addr) == 1);
    assert(connect(fd, (struct sockaddr *)&addr, sizeof(addr)) == 0);
    return fd;
}

/* Status of one request on an open connection, or -1 if it was closed. */
static int ask(int fd, const char *path) {
    char req[256];
    int n = snprintf(req, sizeof(req), "GET %s HTTP/1.1\r\nHost: x\r\n\r\n", path);
    if (send(fd, req, (size_t)n, MSG_NOSIGNAL) != n) return -1;
    char resp[2048];
    size_t total = 0;
    while (total + 1 < sizeof(resp)) {
        ssize_t got = recv(fd, resp + total, sizeof(resp) - 1 - total, 0);
        if (got <= 0) return -1;
        total += (size_t)got;
        resp[total] = '\0';
        if (strstr(resp, "\r\n\r\n{}")) return atoi(resp + 9);
    }
    return -1;
}

#define FLOOD 120

static void open_flood(const char *ip, uint16_t port, int fds[FLOOD]) {
    for (int i = 0; i < FLOOD; ++i) {
        fds[i] = dial(ip, port);
        /* Half of them trickle an unfinished request. */
        if (i % 2) (void)send(fds[i], "GET /", 5, MSG_NOSIGNAL);
        usleep(1000);
    }
    usleep(100000);
}

static void close_flood(int fds[FLOOD]) {
    for (int i = 0; i < FLOOD; ++i) close(fds[i]);
}

static void test_flood_does_not_lock_out(void) {
    tailhttp_server_t *srv = serve("127.0.0.1", true);
    uint16_t port = tailhttp_port(srv);
    int user = dial("127.0.0.1", port);
    assert(ask(user, "/login") == 200);

    int fds[FLOOD];
    open_flood("127.0.0.1", port, fds);

    int fresh = dial("127.0.0.1", port);
    assert(ask(fresh, "/") == 200);
    assert(ask(user, "/") == 200); /* the signed-in connection was not evicted */

    close(fresh);
    close(user);
    close_flood(fds);
    tailhttp_stop(srv);
    tailhttp_destroy(srv);
}

static bool interface_ipv4(char *out, size_t cap) {
    struct ifaddrs *list = NULL;
    if (getifaddrs(&list) != 0) return false;
    bool found = false;
    for (struct ifaddrs *i = list; i && !found; i = i->ifa_next) {
        if (!i->ifa_addr || i->ifa_addr->sa_family != AF_INET) continue;
        if (!(i->ifa_flags & IFF_UP) || (i->ifa_flags & IFF_LOOPBACK)) continue;
        struct sockaddr_in *s = (struct sockaddr_in *)i->ifa_addr;
        found = inet_ntop(AF_INET, &s->sin_addr, out, (socklen_t)cap) != NULL;
    }
    freeifaddrs(list);
    return found;
}

static void test_private_sources_and_per_peer_cap(void) {
    char ip[64];
    if (!interface_ipv4(ip, sizeof(ip))) {
        printf("test_tailhttp_hardening: no network interface, per-source checks skipped\n");
        return;
    }

    tailhttp_server_t *srv = serve("0.0.0.0", true);
    int fd = dial(ip, tailhttp_port(srv));
    int status = ask(fd, "/");
    assert(status == (tr_ip_is_private(ip) ? 200 : -1));
    close(fd);
    tailhttp_stop(srv);
    tailhttp_destroy(srv);

    /* One remote source gets a limited share of the slots. */
    srv = serve("0.0.0.0", false);
    uint16_t port = tailhttp_port(srv);
    int fds[FLOOD];
    open_flood(ip, port, fds);
    int extra = dial(ip, port);
    assert(ask(extra, "/") == -1);
    close(extra);
    int other = dial("127.0.0.1", port);
    assert(ask(other, "/") == 200);
    close(other);
    close_flood(fds);
    tailhttp_stop(srv);
    tailhttp_destroy(srv);
}

static void test_address_classes(void) {
    static const char *const yes[] = { "127.0.0.1", "10.1.2.3", "172.16.0.1", "172.31.255.255",
                                       "192.168.0.1", "100.64.0.1", "100.127.255.254",
                                       "169.254.1.1", "::1", "fe80::1", "fd7a:115c:a1e0::1",
                                       "::ffff:192.168.1.1" };
    static const char *const no[] = { "8.8.8.8", "172.32.0.1", "172.15.0.1", "100.128.0.1",
                                      "100.63.255.255", "192.0.2.2", "2001:db8::1",
                                      "::ffff:8.8.8.8", "0.0.0.0", "", "localhost" };
    for (size_t i = 0; i < sizeof(yes) / sizeof(yes[0]); ++i) assert(tr_ip_is_private(yes[i]));
    for (size_t i = 0; i < sizeof(no) / sizeof(no[0]); ++i) assert(!tr_ip_is_private(no[i]));
}

int main(void) {
    alarm(60);
    test_address_classes();
    test_flood_does_not_lock_out();
    test_private_sources_and_per_peer_cap();
    printf("test_tailhttp_hardening: PASS\n");
    return 0;
}
