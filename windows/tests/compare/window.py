"""The real target window on an X display, under Mono: does a click flip the
block, and does a screen capture of it decode? Needs xdotool and ImageMagick.

    python window.py <window.exe> <output directory>      (with DISPLAY set)
"""
import subprocess
import sys
import time
from pathlib import Path


def pixel(path, x, y):
    return subprocess.run(['convert', str(path), '-format', f'%[pixel:p{{{x},{y}}}]', 'info:'],
                          capture_output=True, text=True, check=True).stdout


def main():
    executable, out = sys.argv[1], Path(sys.argv[2])
    process = subprocess.Popen(['mono', executable], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)

    def ask():
        process.stdin.write('?\n')
        process.stdin.flush()
        return process.stdout.readline().strip()

    def capture(name):
        path = out / name
        subprocess.run(['import', '-window', 'root', str(path)], check=True)
        return path

    try:
        assert process.stdout.readline().strip() == 'open'
        time.sleep(1.5)
        before = capture('before.png')
        width, height = map(int, subprocess.run(['identify', '-format', '%w %h', str(before)],
                                                capture_output=True, text=True, check=True).stdout.split())
        sample = int(width * 0.765), int(height * 0.315)  # probe.js's patch.
        click = int(width * 0.9), int(height * 0.52)  # and its click.
        results = [pixel(before, *sample)]
        for i in range(2):
            subprocess.run(['xdotool', 'mousemove', str(click[0]), str(click[1]), 'click', '1'], check=True)
            time.sleep(0.6)
            results.append(pixel(capture(f'after{i}.png'), *sample))
        state = ask()
        print(f'{width}x{height}; block {results}; {state}')
        assert state == 'clicks 2 gone False', state
        assert results[0] == results[2] != results[1], results
        process.stdin.write('quit\n')
        process.stdin.flush()
        assert process.stdout.readline().strip() == 'closed True'
        assert process.wait(timeout=20) == 0
        print('PASS')
    finally:
        if process.poll() is None:
            process.kill()


if __name__ == '__main__':
    main()
