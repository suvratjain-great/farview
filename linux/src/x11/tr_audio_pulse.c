/* Desktop sound on PulseAudio, which Ubuntu 22.04 still uses: record the monitor
 * of the default output. libpulse-simple is loaded at run time, and its ABI is
 * declared here, so building needs no PulseAudio headers. */

#include "tr_audio_pulse.h"

#include <dlfcn.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>

typedef struct pa_simple pa_simple;
typedef struct { int format; uint32_t rate; uint8_t channels; } pa_sample_spec;
typedef struct { uint32_t maxlength, tlength, prebuf, minreq, fragsize; } pa_buffer_attr;
enum { PA_SAMPLE_FLOAT32LE = 5, PA_STREAM_RECORD = 2 };

typedef pa_simple *(*pfn_new)(const char *, const char *, int, const char *, const char *,
                              const pa_sample_spec *, const void *, const pa_buffer_attr *, int *);
typedef int (*pfn_read)(pa_simple *, void *, size_t, int *);
typedef void (*pfn_free)(pa_simple *);

#define FRAMES 480 /* 10 ms at 48 kHz */

struct tr_audio_pulse {
    void *lib;
    pa_simple *stream;
    pfn_read read;
    pfn_free free;
    tr_audio_pulse_cb on_pcm;
    void *userdata;
    atomic_bool stop;
    pthread_t thread;
};

static void *reader(void *arg) {
    tr_audio_pulse_t *p = arg;
    float pcm[FRAMES * 2];
    while (!atomic_load(&p->stop)) {
        int error = 0;
        if (p->read(p->stream, pcm, sizeof(pcm), &error) < 0) {
            fprintf(stderr, "[audio] PulseAudio read failed (%d)\n", error);
            break;
        }
        p->on_pcm(pcm, FRAMES, p->userdata);
    }
    return NULL;
}

tr_audio_pulse_t *tr_audio_pulse_start(tr_audio_pulse_cb on_pcm, void *userdata) {
    void *lib = dlopen("libpulse-simple.so.0", RTLD_NOW | RTLD_LOCAL);
    if (!lib) return NULL;
    pfn_new create = (pfn_new)dlsym(lib, "pa_simple_new");
    tr_audio_pulse_t *p = calloc(1, sizeof(*p));
    if (p) {
        p->lib = lib;
        p->read = (pfn_read)dlsym(lib, "pa_simple_read");
        p->free = (pfn_free)dlsym(lib, "pa_simple_free");
        p->on_pcm = on_pcm;
        p->userdata = userdata;
    }
    if (p && create && p->read && p->free) {
        const pa_sample_spec spec = {PA_SAMPLE_FLOAT32LE, 48000, 2};
        const pa_buffer_attr attr = {UINT32_MAX, UINT32_MAX, UINT32_MAX, UINT32_MAX,
                                     FRAMES * 2 * sizeof(float)};
        int error = 0;
        p->stream = create(NULL, "Farview", PA_STREAM_RECORD, "@DEFAULT_MONITOR@",
                           "desktop sound", &spec, NULL, &attr, &error);
        if (p->stream && pthread_create(&p->thread, NULL, reader, p) == 0) return p;
        if (p->stream) p->free(p->stream);
    }
    free(p);
    dlclose(lib);
    return NULL;
}

void tr_audio_pulse_stop(tr_audio_pulse_t *p) {
    if (!p) return;
    atomic_store(&p->stop, true);
    pthread_join(p->thread, NULL);
    p->free(p->stream);
    dlclose(p->lib);
    free(p);
}
