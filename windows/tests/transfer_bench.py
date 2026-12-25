"""File transfer and request throughput of the production routes.

    python transfer_bench.py <command that starts transfer-bench-host> [--in-process]

The command may have several words (a Wine wrapper, then the .exe). Everything
is on loopback, so the figures are a ceiling on what the host can move, not what
a network will carry. Under Wine, pipe and socket calls cost far more than on
Windows; compare builds with each other only.
"""
import os
import queue
import socket
import statistics
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path

SIZE = int(os.environ.get('BENCH_MIB', '128')) * 1024 * 1024
RUNS = int(os.environ.get('BENCH_RUNS', '3'))


class Connection:
    def __init__(self, port):
        self.sock = socket.create_connection(('127.0.0.1', port), timeout=60)
        self.buffer = b''

    def head(self):
        while b'\r\n\r\n' not in self.buffer:
            data = self.sock.recv(65536)
            if not data:
                raise EOFError('connection closed')
            self.buffer += data
        head, self.buffer = self.buffer.split(b'\r\n\r\n', 1)
        lines = head.split(b'\r\n')
        headers = dict(line.lower().split(b': ', 1) for line in lines[1:])
        return int(lines[0].split()[1]), int(headers[b'content-length'])

    def skip(self, length):
        have = min(length, len(self.buffer))
        self.buffer = self.buffer[have:]
        length -= have
        scratch = bytearray(1 << 20)
        while length:
            n = self.sock.recv_into(scratch, min(length, len(scratch)))
            if not n:
                raise EOFError('body cut short')
            length -= n


def main():
    command = [a for a in sys.argv[1:] if a != '--in-process']
    flags = [a for a in sys.argv[1:] if a == '--in-process']
    if not command:
        sys.exit(__doc__)
    shm = '/dev/shm' if os.path.isdir('/dev/shm') else None
    with tempfile.TemporaryDirectory(prefix='farview-bench-', dir=shm) as temp:
        root = Path(temp)
        web, files, key_path = root / 'web', root / 'files', root / 'local.key'
        web.mkdir()
        files.mkdir()
        (web / 'index.html').write_bytes(b'<!doctype html><title>bench</title>')
        block = os.urandom(1 << 20)
        with open(files / '\u6587\u4ef6 caf\u00e9.png', 'wb') as known:  # The fixture's download.
            for _ in range(SIZE >> 20):
                known.write(block)
        log = open(root / 'host.log', 'w')
        process = subprocess.Popen([*command, str(web), str(files), str(key_path), *flags], stdin=subprocess.PIPE,
                                   stdout=subprocess.PIPE, stderr=log, text=True)
        try:
            ready = queue.Queue()
            threading.Thread(target=lambda: ready.put(process.stdout.readline()), daemon=True).start()
            port = int(ready.get(timeout=60).strip())
            local = key_path.read_text(encoding='utf-8').strip()

            def request(method, path, length=0, extra=''):
                return (f'{method} {path} HTTP/1.1\r\nHost: 127.0.0.1:{port}\r\nX-Farview-Local: {local}\r\n'
                        f'Origin: http://127.0.0.1:{port}\r\nContent-Length: {length}\r\n{extra}\r\n').encode()

            download, upload = [], []
            for run in range(RUNS):
                c = Connection(port)
                start = time.perf_counter()
                c.sock.sendall(request('GET', '/api/files/download?token=known'))
                status, length = c.head()
                assert status == 200 and length == SIZE, (status, length)
                c.skip(length)
                download.append(SIZE / (1 << 20) / (time.perf_counter() - start))

                c = Connection(port)
                start = time.perf_counter()
                c.sock.sendall(request('POST', '/api/files/upload', SIZE, f'X-Filename: up-{run}.bin\r\n'))
                for _ in range(SIZE >> 20):
                    c.sock.sendall(block)
                status, length = c.head()
                assert status == 200, status
                c.skip(length)
                upload.append(SIZE / (1 << 20) / (time.perf_counter() - start))
                uploaded = files / f'up-{run}.bin'
                assert uploaded.stat().st_size == SIZE
                with open(uploaded, 'rb') as check:
                    assert check.read(1 << 20) == block
                uploaded.unlink()

            # Small API replies that cost the routes next to nothing (a refused download),
            # one after another, each on the connection its error leaves open.
            c = Connection(port)
            latency = []
            for _ in range(400):
                start = time.perf_counter()
                c.sock.sendall(request('GET', '/api/files/download?token=unknown'))
                status, length = c.head()
                assert status == 404, status
                c.skip(length)
                latency.append((time.perf_counter() - start) * 1000)
            latency.sort()
            print(f'download {statistics.median(download):7.1f} MiB/s   upload {statistics.median(upload):7.1f} MiB/s   '
                  f'small reply median {latency[200]:.2f} ms, 95% {latency[380]:.2f} ms   '
                  f'({SIZE >> 20} MiB x {RUNS}, medians)')
        finally:
            try:
                process.stdin.write('stop\n')
                process.stdin.flush()
                process.wait(timeout=30)
            except (OSError, subprocess.TimeoutExpired):
                process.kill()
            log.close()


if __name__ == '__main__':
    main()
