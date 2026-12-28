#pragma once

#include <stddef.h>
#include <stdint.h>

typedef struct tr_audio_pulse tr_audio_pulse_t;
/* 48 kHz stereo float, called from the reader thread. */
typedef void (*tr_audio_pulse_cb)(const float *pcm, size_t frames, void *userdata);

/* NULL when there is no PulseAudio server (or pipewire-pulse) to record from. */
tr_audio_pulse_t *tr_audio_pulse_start(tr_audio_pulse_cb on_pcm, void *userdata);
void tr_audio_pulse_stop(tr_audio_pulse_t *p);
