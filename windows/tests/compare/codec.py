"""Does probe.js read what CompareCode.cs and CompareTarget.cs draw?

    python codec.py <directory of render.cs output> [browser]

Each picture is decoded as drawn, then scaled down and saved as a poor JPEG, as
a stand-in for a video codec's damage.
"""
import base64
import html
import subprocess
import sys
import tempfile
from pathlib import Path

FIELDS = ['variant', 'phase', 'round', 'switchState', 'lastValid', 'lastVariant', 'lastRound', 'cpuTenths',
          'memoryMb', 'gpuEncodePct', 'gpu3dPct']

PAGE = """<!doctype html><pre id=out>running</pre><script>%s</script><script>
(async () => {
  const cases = %s;
  const failures = [];
  const load = (url) => new Promise((done, fail) => { const i = new Image(); i.onload = () => done(i); i.onerror = fail; i.src = url; });
  for (const c of cases) {
    const image = await load(c.url);
    const small = document.createElement('canvas');
    small.width = 960;
    small.height = Math.round(image.height * 960 / image.width);
    small.getContext('2d').drawImage(image, 0, 0, small.width, small.height);
    const damaged = await load(small.toDataURL('image/jpeg', 0.2));
    for (const [how, picture] of [['as drawn', image], ['damaged', damaged]]) {
      const code = window.__compare.readCode(picture, picture.width, picture.height);
      const white = window.__compare.readWhite(picture, picture.width, picture.height);
      const got = code ? %s.map((f) => code[f]).join(',') : 'nothing';
      if (got !== c.values || white !== c.white) failures.push(`${c.name} ${how}: ${got} ${white}, not ${c.values} ${c.white}`);
    }
  }
  // Anything that is not the block must read as nothing.
  const grey = document.createElement('canvas');
  grey.width = 1280; grey.height = 720;
  const fill = grey.getContext('2d');
  fill.fillStyle = '#606060';
  fill.fillRect(0, 0, 1280, 720);
  if (window.__compare.readCode(grey, 1280, 720)) failures.push('a blank picture was read');
  document.getElementById('out').textContent = failures.length ? 'FAIL\\n' + failures.join('\\n')
    : `PASS ${cases.length} pictures`;
})().catch((e) => { document.getElementById('out').textContent = 'FAIL ' + e; });
</script>"""


def main():
    pictures = Path(sys.argv[1])
    browser = sys.argv[2] if len(sys.argv) > 2 else 'google-chrome'
    probe = (Path(__file__).parent / '../../diag/probe.js').read_text(encoding='utf-8')
    cases = []
    for line in (pictures / 'expected.txt').read_text().split('\n'):
        if not line:
            continue
        name, white, values = line.split()
        url = 'data:image/png;base64,' + base64.b64encode((pictures / name).read_bytes()).decode()
        cases.append(f"{{name:'{name}',white:{'true' if white == '1' else 'false'},values:'{values}',url:'{url}'}}")
    with tempfile.TemporaryDirectory() as temp:
        page = Path(temp) / 'codec.html'
        page.write_text(PAGE % (probe, '[' + ','.join(cases) + ']', FIELDS), encoding='utf-8')
        dom = subprocess.run([browser, '--headless=new', '--no-sandbox', f'--user-data-dir={temp}/profile',
                              '--disable-component-update', '--disable-background-networking',
                              '--virtual-time-budget=60000', '--dump-dom', page.as_uri()],
                             capture_output=True, text=True, timeout=240).stdout
    result = html.unescape(dom.split('<pre id="out">', 1)[-1].split('</pre>', 1)[0])
    print(result)
    sys.exit(0 if result.startswith('PASS') else 1)


if __name__ == '__main__':
    main()
