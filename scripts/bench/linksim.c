/*
 * A small userspace link emulator, for kernels without sch_netem.
 *
 * Creates two TUN interfaces (fvh0 for the host side, fvv0 for the viewer side)
 * and forwards IP packets between them with one-way delay, jitter, random or
 * bursty loss, a rate limit and a drop-tail queue. The rate limit and queue apply to each
 * direction separately.
 *
 *   stdin   "set <delay_ms> <jitter_ms> <loss_pct> <rate_mbit> <queue_ms> <seed> [burst]"
 *           rate 0 means unlimited; burst is the mean number of packets lost in
 *           a row (default 1: each packet is lost independently)
 *           "stats"
 *   stdout  "ready", "ok", "stats <h2v pkts> <lost> <overflow> <v2h pkts> <lost> <overflow>"
 *
 * Packets keep their order: jitter varies the delay but never reorders.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/if.h>
#include <linux/if_tun.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/resource.h>
#include <time.h>
#include <unistd.h>

#define SLOTS 8192
#define MTU 2048

struct pkt {
    int64_t due_us;
    int len;
    uint8_t data[MTU];
};

struct dir {
    int in, out;
    struct pkt *q;
    unsigned head, tail;
    int64_t link_free_us, last_due_us;
    uint64_t rng;
    unsigned long pkts, lost, overflow;
    int in_burst;
};

static double delay_ms = 0.5, jitter_ms, loss_pct, rate_mbit, queue_ms = 100, burst = 1;

static int64_t now_us(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}

static double frand(uint64_t *s) {
    *s ^= *s << 13;
    *s ^= *s >> 7;
    *s ^= *s << 17;
    return (double)(*s % 1000000u) / 1000000.0;
}

/* Independent loss, or the two-state Gilbert model with the same average rate. */
static int drop(struct dir *d) {
    if (loss_pct <= 0) return 0;
    if (burst <= 1 || loss_pct >= 100) return frand(&d->rng) * 100.0 < loss_pct;
    double p = loss_pct / 100.0;
    if (d->in_burst)
        d->in_burst = frand(&d->rng) >= 1.0 / burst;
    else
        d->in_burst = frand(&d->rng) < p / (burst * (1.0 - p));
    return d->in_burst;
}

static int tun_open(const char *name) {
    int fd = open("/dev/net/tun", O_RDWR | O_NONBLOCK);
    if (fd < 0) { perror("/dev/net/tun"); exit(1); }
    struct ifreq ifr;
    memset(&ifr, 0, sizeof(ifr));
    ifr.ifr_flags = IFF_TUN | IFF_NO_PI;
    snprintf(ifr.ifr_name, IFNAMSIZ, "%s", name);
    if (ioctl(fd, TUNSETIFF, &ifr) != 0) { perror("TUNSETIFF"); exit(1); }
    return fd;
}

static void ingest(struct dir *d) {
    for (;;) {
        uint8_t buf[MTU];
        ssize_t n = read(d->in, buf, sizeof(buf));
        if (n <= 0) return;
        if ((buf[0] >> 4) != 4) continue; /* IPv4 only */
        d->pkts++;
        if (drop(d)) { d->lost++; continue; }
        int64_t t = now_us();
        int64_t start = d->link_free_us > t ? d->link_free_us : t;
        if (rate_mbit > 0 && (double)(start - t) > queue_ms * 1000.0) { d->overflow++; continue; }
        if (d->head - d->tail >= SLOTS) { d->overflow++; continue; }
        if (rate_mbit > 0) start += (int64_t)((double)n * 8.0 / rate_mbit);
        d->link_free_us = start;
        int64_t due = start + (int64_t)((delay_ms + jitter_ms * frand(&d->rng)) * 1000.0);
        if (due < d->last_due_us) due = d->last_due_us;
        d->last_due_us = due;
        struct pkt *p = &d->q[d->head % SLOTS];
        p->due_us = due;
        p->len = (int)n;
        memcpy(p->data, buf, (size_t)n);
        d->head++;
    }
}

static void emit(struct dir *d) {
    int64_t t = now_us();
    while (d->tail != d->head) {
        struct pkt *p = &d->q[d->tail % SLOTS];
        if (p->due_us > t) return;
        if (write(d->out, p->data, (size_t)p->len) < 0 && errno == EAGAIN) return;
        d->tail++;
    }
}

int main(void) {
    int h = tun_open("fvh0"), v = tun_open("fvv0");
    struct dir d[2] = {{.in = h, .out = v, .rng = 1}, {.in = v, .out = h, .rng = 2}};
    for (int i = 0; i < 2; i++) d[i].q = calloc(SLOTS, sizeof(struct pkt));
    setpriority(PRIO_PROCESS, 0, -15); /* the link must not be what runs late */
    setvbuf(stdout, NULL, _IOLBF, 0);
    puts("ready");
    char line[256];
    size_t have = 0;
    for (;;) {
        int64_t t = now_us(), next = t + 100000;
        for (int i = 0; i < 2; i++)
            if (d[i].tail != d[i].head && d[i].q[d[i].tail % SLOTS].due_us < next)
                next = d[i].q[d[i].tail % SLOTS].due_us;
        int64_t wait = next > t ? next - t : 0;
        struct timespec ts = {wait / 1000000, (wait % 1000000) * 1000};
        struct pollfd p[3] = {{h, POLLIN, 0}, {v, POLLIN, 0}, {0, POLLIN, 0}};
        if (ppoll(p, 3, &ts, NULL) < 0 && errno != EINTR) break;
        if (p[0].revents & POLLIN) ingest(&d[0]);
        if (p[1].revents & POLLIN) ingest(&d[1]);
        if (p[2].revents & (POLLIN | POLLHUP)) {
            ssize_t n = read(0, line + have, sizeof(line) - 1 - have);
            if (n <= 0) break;
            have += (size_t)n;
            line[have] = 0;
            char *nl;
            while ((nl = strchr(line, '\n'))) {
                *nl = 0;
                unsigned long seed;
                burst = 1;
                if (sscanf(line, "set %lf %lf %lf %lf %lf %lu %lf", &delay_ms, &jitter_ms, &loss_pct,
                           &rate_mbit, &queue_ms, &seed, &burst) >= 6) {
                    for (int i = 0; i < 2; i++) {
                        d[i].rng = 0x9e3779b97f4a7c15ull * (seed * 2 + (unsigned)i + 1);
                        d[i].head = d[i].tail = 0;
                        d[i].link_free_us = d[i].last_due_us = 0;
                        d[i].pkts = d[i].lost = d[i].overflow = 0;
                        d[i].in_burst = 0;
                    }
                    puts("ok");
                } else if (!strcmp(line, "stats")) {
                    printf("stats %lu %lu %lu %lu %lu %lu\n", d[0].pkts, d[0].lost, d[0].overflow,
                           d[1].pkts, d[1].lost, d[1].overflow);
                }
                have -= (size_t)(nl + 1 - line);
                memmove(line, nl + 1, have + 1);
            }
        }
        for (int i = 0; i < 2; i++) emit(&d[i]);
    }
    return 0;
}
