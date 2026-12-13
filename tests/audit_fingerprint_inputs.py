#!/usr/bin/env python3
"""Offline packaging checks. Only read the two GitHub build inputs."""
import hashlib
import json
import pathlib
import struct
import subprocess
import sys
import tempfile

Path = pathlib.Path


def fingerprint(path):
    with path.open('rb') as fp:
        return hashlib.file_digest(fp, 'sha256').hexdigest()


def check(value, reason):
    if not value:
        raise ValueError(reason)


def module_note(path):
    with tempfile.TemporaryDirectory() as root:
        tmp = Path(root)
        raw = tmp / 'input.ko'
        if path.suffix == '.ko':
            raw = path
        else:
            tool = {'.gz': 'gzip', '.xz': 'xz', '.zst': 'zstd'}[path.suffix]
            with raw.open('wb') as out:
                subprocess.run([tool, '-dc', path], stdout=out, check=True)
        note = tmp / 'note'
        subprocess.run(['llvm-objcopy', '--dump-section', '.note.gnu.build-id='+str(note),
                        raw, tmp / 'copy'], check=True)
        return fingerprint(note) if note.exists() else None


def inspect(base, spec, require_goodix):
    m = json.loads((base / 'kernel-build-manifest.json').read_text())
    release = spec['release']
    check((base / '.source-sha256').read_text().strip() == spec['sha256'], 'wrong archive')
    check((base / 'kernel-release').read_text().strip() == release, 'wrong release')
    data = {'release': release, 'archive': spec['sha256'],
            'kernel_notes': m.get('kernel_notes_sha256'), 'module_notes': {}}
    for name in ('mi_fp', 'smcinvoke', 'qcomtee'):
        paths = list((base / 'modules' / 'lib' / 'modules' / release).rglob(name + '.ko*'))
        check(len(paths) <= 1, 'duplicate '+name)
        data['module_notes'][name] = None
        if not paths:
            check(not require_goodix, 'missing '+name)
            continue
        mod = paths[0]
        if require_goodix:
            check(fingerprint(mod) == m['fingerprint_modules'][str(mod.relative_to(base))],
                  'incorrect '+name)
        data['module_notes'][name] = module_note(mod)
    if require_goodix:
        check(m['kernel_release'] == release, 'wrong kernel ABI')
        check(fingerprint(base / 'kernel.notes') == data['kernel_notes'], 'wrong notes')
        for name in ('Image', 'config', 'sm8750-piano.dtb'):
            check(fingerprint(base / name) == m['sha256'][name], 'wrong '+name)
        subprocess.run([sys.executable, 'tools/check-piano-fingerprint.py',
                        base / 'sm8750-piano.dtb'], check=True)
    return data


def inspect_payload():
    # Read only the known-good vendor_boot DTB, never rewrite the payload.
    payload = Path('kernel/vendor_boot/piano-vendor-boot-1.0.payload')
    check(fingerprint(payload) ==
          '7ccf0cd268c5807427b755660a0e5f5c85982f053638cfe84adc3f4534eadc7f',
          'unexpected payload')
    raw = payload.read_bytes()
    magic, version, page, _, _, ramdisk = struct.unpack_from('<8s5I', raw)
    header, size = struct.unpack_from('<II', raw, 2096)
    check(magic == b'VNDRBOOT' and version == 4 and page == 4096, 'header mismatch')
    offset = ((header+page-1)//page + (ramdisk+page-1)//page)*page
    dtb = raw[offset:offset+size]
    check(len(dtb) == size and dtb[:4].hex() == 'd00dfeed', 'invalid bundled DTB')
    with tempfile.TemporaryDirectory() as root:
        path = Path(root) / 'boot.dtb'
        path.write_bytes(dtb)
        def contains(node):
            p = subprocess.run(['fdtget', '-p', path, node], capture_output=True)
            return p.returncode == 0
        check(contains('/'), 'DTB read failed')
        return {'dtb_sha256': fingerprint(path),
                'sensor': contains('/soc@0/xiaomi_fingerprint'),
                'l9b': contains('/soc@0/rsc@16500000/regulators-0/ldo9'),
                'pins': contains('/soc@0/pinctrl@f100000/fingerprint-default-state')}


if __name__ == '__main__':
    root = Path(sys.argv[1])
    output = {'hardware': 'NOT_PERFORMED'}
    specs = [json.loads(Path('configs/piano.json').read_text())['kernel'],
             json.loads(Path('configs/fingerprint-candidate.json').read_text())]
    for label, spec in zip(('image', 'candidate'), specs):
        tar = root / spec['asset']
        args = ['bash', 'scripts/stage-kernel.sh', tar, spec['sha256'], spec['release'], root]
        subprocess.run(args, check=True)
        output[label] = inspect(root / 'kernel', spec, label == 'candidate')
    # A bad replacement must leave the staged candidate unchanged.
    bad = args.copy()
    bad[3] = '0'*64
    check(subprocess.run(bad).returncode != 0, 'accepted a bad digest')
    check(inspect(root / 'kernel', specs[1], True) == output['candidate'], 'lost candidate')
    output['vendor_boot'] = inspect_payload()
    Path(sys.argv[2]).write_text(json.dumps(output, indent=2)+'\n')
