# Remote desktop benchmark

Compares two (or more) builds of the Linux host, each with its own viewer files, as a real
browser sees them.

## What runs

    bench_app (paints a counter)  ->  headless sway  ->  host  ->  emulated link  ->  headless Chrome
                                          [network namespace fvb-h]    [fvb-v]

`linksim.c` is a small TUN link emulator (delay, jitter, random or bursty loss, rate limit and
drop-tail queue), so no `sch_netem` is needed. `probe.js` reads the counter out of every
presented video frame, so latency is measured on one machine's clock from the moment the app
commits a picture to the moment Chrome presents it. Builds are interleaved, their order
alternating from one repetition to the next, and get the same link random seed.

## Running it

Needs root (network namespaces), `sway`, `google-chrome`, a C compiler, `wayland-scanner`,
`wayland-protocols`, `libwayland-dev`, `wl-copy`, `curl`, `ip`, Node 22 and Python 3.
`--audio` also needs `pipewire`, `wireplumber` and `dbus-run-session`. No npm packages.

    cmake -S <tree>/linux -B /tmp/build-a -G Ninja -DCMAKE_BUILD_TYPE=Release
    cmake --build /tmp/build-a            # and the same for the other tree

    node scripts/bench/run.mjs \
      --build tailremote=/tmp/build-a/tailremote,<tailremote tree>/web \
      --build farview=/tmp/build-b/farview,web \
      --reps 6 --profiles lan,wan --scenarios idle,input,scroll --out results.jsonl
    scripts/bench/analyze.py results.jsonl

A web directory with `../scripts/minify-web.py` beside it is served the way that tree packages
it. Use `--audio` for a session that carries sound, which is what a real desktop with an audio
server does; it changes the latency a lot.

| profile | one-way delay | jitter | loss | rate |
|---|---|---|---|---|
| lan | 0.5 ms | 0 | 0 | unlimited |
| wifi | 3 ms | 6 ms | 0.3 % | 80 Mbit/s |
| wan | 25 ms | 3 ms | 0 | 50 Mbit/s |
| lossy | 15 ms | 2 ms | 1.5 % | 50 Mbit/s |
| bursty | 15 ms | 2 ms | 1.5 %, in runs of 4 | 50 Mbit/s |
| slow | 20 ms | 2 ms | 0 | 6 Mbit/s |

| scenario | what is measured (metric prefix) |
|---|---|
| (always) | time to first picture, cold and reloaded (`connect.`), peak host memory |
| idle | a small screen change twice a second: screen-to-viewer latency (`idle.`) |
| input | 40 key presses on a still screen: key to changed picture (`input.`) |
| scroll | full-screen scrolling: frame rate, gaps, stalls, latency, CPU (`scroll.`) |
| quality | luma PSNR of a still screen at source size (`quality.`) |
| files | upload and download throughput (`file.`) |
| blackout | the link drops for 3 s and 12 s: time to the next picture (`blackout.`) |
| restart | the host is stopped for 3 s and 20 s: picture after it is ready again (`restart.`) |

`--short` is a quicker pass (8 s idle, 24 key presses, 10 s scrolling, only the 12 s blackout
and the 3 s restart). `--scenarios userprobe` runs the two-computer script below in the bench.

`results/` holds raw runs. The last comparison (`--audio --short`, four runs per build):

    scripts/bench/analyze.py --new farview scripts/bench/results/final.jsonl

The other files there are the experiments behind individual choices: duplicated
retransmissions (`dup-rtx`), and viewer buffer floors that were tried and not kept
(`floor-*`, `bursty-*`). `loss-floor-*` compare the floor the host now asks for under random loss
(`--short`, no audio): bursty loss with seven runs per build, and lan, wan and slow with three.

## What the numbers do and do not say

- The host encodes in software (x264) here. Its latency, frame rate and CPU do not predict a
  hardware encoder's. What the viewer and the transport do (buffering, retransmission,
  reconnecting) is the same whatever encodes.
- Screen source, host and viewer share the machine's cores. Scrolling frame rate is limited by
  that, so compare builds, not absolute values, and do not run anything else meanwhile.
- Headless Chrome without a GPU offers H.264 level 3.1, so the stream is 1056x594 of a
  1280x720 screen for every build.
- Input is keyboard only. There is no real Wayland desktop and no Windows host here.

## Comparing on your own two computers

This measures what the viewer sees, against any host (Windows or Linux), over your real network.

1. On the **host**, open `user/pattern.html` in a browser and press F11. Leave it in front on
   the display you will stream (copy the one file over; it needs no network).
2. On the **viewer**, connect as usual in Chrome or Edge, open the developer console (F12),
   paste all of `user/viewer-probe.js` and press Enter. Chrome may first ask you to type
   `allow pasting`. Do not touch anything for about a minute.
3. Keep the printed line. Switch the host to the other program and repeat. Alternate the two
   a few times (A, B, B, A, A, B), keep the same resolution and network, and compare medians.

It reports input delay (median and 95th percentile), delivered and painted frame rate, frame
gaps, stalls and dropped frames. The console pane shrinks the video, which is the same for both
builds; undock the console into its own window to measure at full size. It does not measure
time to first picture or recovery after a restart.
