"""Pack or inspect the unsigned, single-executable Pocket IPA without extraction."""
import argparse
from pathlib import Path
import plistlib
import stat
import struct
import subprocess
import zipfile


def require(condition, reason):
    if not condition:
        raise ValueError(reason)


def check_binary(data):
    # A thin arm64 executable. LC_BUILD_VERSION distinguishes iOS (2) from
    # iOS Simulator (7), even on Apple silicon where both use the same CPU.
    magic, cpu, _, kind, count, size, _, _ = struct.unpack_from('<8I', data)
    require((magic, cpu, kind) == (0xfeedfacf, 0x0100000c, 2), 'Expected arm64 Mach-O executable')
    pos = 32
    limit = pos + size
    require(limit <= len(data) and count <= size // 8, 'Invalid load commands')
    builds = []
    for _ in range(count):
        command, length = struct.unpack_from('<II', data, pos)
        require(length >= 8 and pos + length <= limit, 'Invalid command length')
        require(command != 0x1d, 'Unexpected LC_CODE_SIGNATURE')
        if command == 0x32:
            require(length >= 24, 'Missing build version fields')
            builds.append(struct.unpack_from('<II', data, pos + 8))
        pos += length
    require(pos == limit and builds == [(2, 16 << 16)], 'Expected an iOS device build targeting iOS 16.0')
    require(b'PASS stereo import and missing file' not in data, 'Simulator test code present')


def verify(path):
    with zipfile.ZipFile(path) as archive:
        files = archive.infolist()
        names = {f.filename for f in files}
        require(len(files) == len(names) and len(files) < 2000, 'Duplicate or excessive entries')
        require(sum(f.file_size for f in files) <= 256 * 1024**2, 'IPA too large')
        roots = {n.split('/')[1] for n in names if n.startswith('Payload/') and n != 'Payload/'}
        require(len(roots) == 1, 'Expected one bundle')
        root = roots.pop()
        require(root.endswith('.app'), 'Missing .app')
        prefix = 'Payload/' + root + '/'
        for f in files:
            parts = f.filename.rstrip('/').split('/')
            require(f.filename.startswith(prefix) or f.filename == 'Payload/', 'Unexpected path')
            require(not {'', '.', '..', '_CodeSignature', '.DS_Store', 'embedded.mobileprovision'}.intersection(parts)
                    and '\\' not in f.filename and not stat.S_ISLNK(f.external_attr >> 16),
                    'Unsafe entry or unexpected signing files')
            require(not f.filename.endswith(('.entitlements', '.mobileprovision', '.p12', '.wav')), 'Unexpected file')
        require(archive.testzip() is None, 'Corrupt IPA')
        info = plistlib.loads(archive.read(prefix + 'Info.plist'))
        require(info['CFBundleIdentifier'] == 'org.cotostudio.pocket.studio', 'Wrong bundle')
        require(info['CFBundlePackageType'] == 'APPL' and info['DTPlatformName'] == 'iphoneos', 'Wrong SDK')
        require(info['MinimumOSVersion'] == '16.0' and 1 in info['UIDeviceFamily'], 'Wrong target')
        require(info.get('LSRequiresIPhoneOS') and info.get('UIFileSharingEnabled'), 'Missing file sharing or iOS flag')
        require(info.get('NSMicrophoneUsageDescription', '').strip() and not info.get('UIBackgroundModes'),
                'Unexpected audio permissions')
        require(prefix + 'Assets.car' in names, 'Missing asset catalog')
        exe = archive.getinfo(prefix + info['CFBundleExecutable'])
        require(exe.external_attr >> 16 & 0o111, 'Executable bit missing')
        check_binary(archive.read(exe))
        print('PASS', info['CFBundleIdentifier'], info['CFBundleShortVersionString'],
              'iphoneos arm64, iOS 16.0+, unsigned, microphone + file sharing,', len(files), 'files')


def package(products, target):
    apps = list(products.glob('Release*/*.app'))
    require(len(apps) == 1, 'Expected one Release .app')
    app = apps[0]
    repo = Path(__file__).resolve().parents[2]
    commit = subprocess.check_output(['git', 'rev-parse', 'HEAD'], cwd=repo, text=True).strip()
    prefix = 'Payload/' + app.name + '/'
    with zipfile.ZipFile(target, 'x', zipfile.ZIP_DEFLATED) as archive:
        for f in sorted(app.rglob('*')):
            require(not f.is_symlink(), 'Unexpected link in standalone application')
            if f.is_file():
                archive.write(f, prefix + f.relative_to(app).as_posix())
        archive.write(repo / 'LICENSE', prefix + 'LICENSE-AGPL.txt')
        archive.write(repo / 'external/tracktion_engine/modules/juce/LICENSE.md', prefix + 'LICENSE-JUCE.md')
        archive.writestr(prefix + 'SOURCE.txt', 'CotoStudio Pocket (AGPLv3)\n'
                         'https://github.com/999mmartinn/COTOSTUDIO/tree/' + commit + '\n')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--build', type=Path, help='Fresh CMake artefacts directory on macOS')
    parser.add_argument('ipa', type=Path)
    args = parser.parse_args()
    if args.build:
        package(args.build, args.ipa)
    verify(args.ipa)
