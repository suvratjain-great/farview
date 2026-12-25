#!/usr/bin/env python3
"""Check cross-built PE files: only OS DLLs imported (static runtime), version and
manifest resources present, hardening flags set, and the setup payload embedded.

Needs llvm-readobj on PATH.
"""
import argparse
import re
import struct
import subprocess
import sys
from pathlib import Path

# DLLs that ship with Windows. api-ms-win-* covers the UCRT and WinRT API sets.
OS_DLLS = {name + '.dll' for name in (
    'advapi32 avrt bcrypt cfgmgr32 comctl32 crypt32 d2d1 d3d11 d3dcompiler_47 dwmapi dwrite '
    'dxgi gdi32 iphlpapi kernel32 mfplat newdev ole32 oleaut32 powrprof setupapi shcore '
    'shell32 shlwapi uiautomationcore user32 userenv version winhttp winmm wintrust '
    'ws2_32 wtsapi32').split()}


def readobj(path, option):
    return subprocess.run(['llvm-readobj', option, str(path)], check=True,
                          capture_output=True, text=True).stdout


def check(path, version):
    errors = []
    imports = re.findall(r'^\s*Name: (\S+)$', readobj(path, '--coff-imports'), re.M)
    if not imports:
        errors.append('no import table')
    foreign = [n for n in imports
               if n.lower() not in OS_DLLS and not n.lower().startswith('api-ms-win-')]
    if foreign:
        errors.append(f'imports non-OS DLLs: {foreign}')
    headers = readobj(path, '--file-headers')
    for flag in ('DYNAMIC_BASE', 'NX_COMPAT', 'HIGH_ENTROPY_VA'):
        if f'IMAGE_DLL_CHARACTERISTICS_{flag}' not in headers:
            errors.append(f'missing {flag}')
    resources = readobj(path, '--coff-resources')
    for kind in ('VERSIONINFO', 'MANIFEST'):
        if kind not in resources:
            errors.append(f'missing {kind} resource')
    data = path.read_bytes()
    at = data.find(struct.pack('<II', 0xFEEF04BD, 0x10000))  # VS_FIXEDFILEINFO
    numeric = re.match(r'[vV]?(\d+)\.(\d+)\.(\d+)', version)
    if at < 0:
        errors.append('no VS_FIXEDFILEINFO')
    elif numeric:
        ms, ls = struct.unpack_from('<II', data, at + 8)
        found = (ms >> 16, ms & 0xffff, ls >> 16)
        if found != tuple(map(int, numeric.groups())):
            errors.append(f'FileVersion {found} does not match {version}')
    return errors, data


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--version', required=True)
    parser.add_argument('--payload', type=Path, help='payload expected inside the last file')
    parser.add_argument('files', nargs='+', type=Path)
    args = parser.parse_args()
    failed = False
    for path in args.files:
        errors, data = check(path, args.version)
        if args.payload and path == args.files[-1] and args.payload.read_bytes() not in data:
            errors.append('setup payload is not embedded')
        for error in errors:
            print(f'{path.name}: {error}', file=sys.stderr)
        failed = failed or bool(errors)
    if failed:
        return 1
    print(f'Verified {len(args.files)} binaries.')
    return 0


if __name__ == '__main__':
    sys.exit(main())
