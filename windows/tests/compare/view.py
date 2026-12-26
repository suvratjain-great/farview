"""Compare-Farview.ps1 View, unchanged, against the stand-in host (host.html):
it must report the delays that were put in, the dropped clicks, and the host
figures against the right variant, across a host that goes away and comes back.

    python view.py <pwsh> [browser]
"""
import functools
import http.server
import json
import os
import statistics
import subprocess
import sys
import tempfile
import threading
from pathlib import Path

HERE = Path(__file__).resolve().parent


class Quiet(http.server.SimpleHTTPRequestHandler):
    def log_message(self, *args):
        pass


def main():
    pwsh = sys.argv[1]
    browser = sys.argv[2] if len(sys.argv) > 2 else '/usr/bin/google-chrome'
    server = http.server.ThreadingHTTPServer(('127.0.0.1', 0), functools.partial(Quiet, directory=str(HERE)))
    threading.Thread(target=server.serve_forever, daemon=True).start()
    with tempfile.TemporaryDirectory() as temp:
        results = Path(temp) / 'results.json'
        arguments = ('--headless=new,--no-sandbox,--allow-loopback-in-peer-connection,'
                     '--disable-features=WebRtcHideLocalIpsWithMdns,--disable-component-update,'
                     '--disable-background-networking').split(',')
        command = (f"& '{HERE}/../../diag/Compare-Farview.ps1' View -Url http://127.0.0.1:{server.server_port}/host.html "
                   f"-Browser '{browser}' -Results '{results}' -BrowserArguments "
                   + ','.join(f"'{a}'" for a in arguments))
        run = subprocess.run([pwsh, '-NoProfile', '-Command', command], timeout=400)
        server.shutdown()
        assert run.returncode == 0, run.returncode
        totals = json.loads(results.read_text(encoding='utf-8-sig'))

    def of(variant, field):
        return [totals[f'{variant}:{r}'][field] for r in (1, 2)]

    failures = []

    def check(what, ok, detail):
        print(('ok   ' if ok else 'FAIL ') + what, detail)
        if not ok:
            failures.append(what)

    median = {v: statistics.median(sum(of(v, 'Latency'), [])) for v in (0, 1, 2)}
    # The added delays were 130, 80 and 20 ms.
    check('TailRemote stand-in minus default, 50 ms', abs(median[0] - median[1] - 50) < 15, round(median[0] - median[1], 1))
    check('default minus faster variant, 60 ms', abs(median[1] - median[2] - 60) < 15, round(median[1] - median[2], 1))
    for v in (0, 1, 2):
        check(f'variant {v} has enough clicks in both rounds', min(map(len, of(v, 'Latency'))) >= 10, list(map(len, of(v, 'Latency'))))
        check(f'variant {v} decoded frames', min(of(v, 'Frames')) > 100, of(v, 'Frames'))
    check('dropped clicks are counted', sum(of(0, 'Misses')) >= 2 and sum(of(1, 'Misses')) == 0 and sum(of(2, 'Misses')) == 0,
          [sum(of(v, 'Misses')) for v in (0, 1, 2)])
    cpu = {v: [h['Cpu'] for h in of(v, 'Host') if h] for v in (0, 1, 2)}
    check('host figures land on their variant', cpu[0] and set(cpu[0]) == {25} and set(cpu[1] + cpu[2]) == {12}, cpu)
    check('switch confirmation is recorded', of(1, 'Switch') == [1, 1] and of(0, 'Switch') == [0, 0], (of(0, 'Switch'), of(1, 'Switch')))
    print('FAIL' if failures else 'PASS')
    sys.exit(1 if failures else 0)


if __name__ == '__main__':
    main()
