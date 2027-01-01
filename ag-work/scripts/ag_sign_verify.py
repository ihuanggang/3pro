#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Strict verifier for ad-hoc arm64e Mach-O executables, dylibs, bundles, and .app bundles (4 KiB page size)."""
import hashlib
import json
import plistlib
import struct
import sys
from pathlib import Path


def check(cond, msg):
    if not cond:
        raise ValueError(msg)


def sha256_bytes(raw: bytes) -> bytes:
    return hashlib.sha256(raw).digest()


def verify_macho(path: Path, expected_id: str, expected_filetype: int | None = None,
                 is_bundle: bool = False, bundle_root: Path | None = None,
                 expected_entitlements: list[str] | None = None) -> dict:
    raw = path.read_bytes()
    magic, cpu, sub, filetype, ncmds, sizeofcmds = struct.unpack_from('<6I', raw, 0)
    check(magic == 0xfeedfacf, f'{path.name}: not 64-bit Mach-O')
    check(cpu == 0x100000c, f'{path.name}: not ARM64')
    check((sub & 0xffffff) == 2, f'{path.name}: not arm64e (sub=0x{sub:x})')
    if expected_filetype is not None:
        check(filetype == expected_filetype, f'{path.name}: unexpected Mach-O filetype {filetype} != {expected_filetype}')

    at = 32
    sig_ranges = []
    for _ in range(ncmds):
        cmd, cmdsize = struct.unpack_from('<II', raw, at)
        check(cmdsize >= 8 and cmdsize % 8 == 0, f'{path.name}: malformed load command')
        if cmd == 0x1d:  # LC_CODE_SIGNATURE
            sig_ranges.append(struct.unpack_from('<II', raw, at + 8))
        at += cmdsize
    check(at == 32 + sizeofcmds, f'{path.name}: load command table size mismatch')
    check(len(sig_ranges) == 1, f'{path.name}: expected 1 LC_CODE_SIGNATURE, got {len(sig_ranges)}')
    off, length = sig_ranges[0]
    check(off + length == len(raw), f'{path.name}: signature does not reach EOF')

    sig = raw[off:]
    smagic, ssize, scount = struct.unpack_from('>III', sig, 0)
    check(smagic == 0xfade0cc0 and 12 + 8 * scount <= ssize <= len(sig), f'{path.name}: invalid SuperBlob')
    slots = {}
    for i in range(scount):
        slot, pos = struct.unpack_from('>II', sig, 12 + 8 * i)
        blob_len = struct.unpack_from('>I', sig, pos + 4)[0]
        check(slot not in slots and 8 <= blob_len <= ssize - pos and pos >= 12 + 8 * scount,
              f'{path.name}: invalid slot {slot}')
        slots[slot] = sig[pos:pos + blob_len]

    check(0 in slots, f'{path.name}: missing CodeDirectory slot 0')
    cd = slots[0]
    cd_magic, _, version, flags, hashoff, idoff, nspecial, ncode, codelimit, hsize, htype, _, page_exp = \
        struct.unpack_from('>9I4B', cd, 0)
    check(cd_magic == 0xfade0c02, f'{path.name}: invalid CodeDirectory magic')
    check((hsize, htype, page_exp) == (32, 2, 12),
          f'{path.name}: expected SHA-256 / 4096B page size (got hsize={hsize} htype={htype} exp={page_exp})')
    check((flags & 2) != 0, f'{path.name}: missing ad-hoc flag')
    ident = cd[idoff:].split(b'\0', 1)[0].decode('utf-8')
    check(ident == expected_id, f'{path.name}: identifier {ident!r} != {expected_id!r}')
    check(codelimit == off, f'{path.name}: codeLimit {codelimit} != {off}')
    expected_pages = (off + 4095) // 4096
    check(ncode == expected_pages, f'{path.name}: nCodeSlots {ncode} != {expected_pages}')
    check(hashoff + 32 * ncode <= len(cd), f'{path.name}: CodeDirectory truncated')

    for idx in range(ncode):
        start = idx * 4096
        page_digest = sha256_bytes(raw[start:min(start + 4096, off)])
        recorded = cd[hashoff + 32 * idx:hashoff + 32 * (idx + 1)]
        check(page_digest == recorded, f'{path.name}: page {idx} digest mismatch')

    ent_keys = []
    if expected_entitlements is not None:
        check(5 in slots, f'{path.name}: missing entitlements XML slot 5')
        ent_blob = slots[5]
        emagic = struct.unpack_from('>I', ent_blob, 0)[0]
        check(emagic == 0xfade7171, f'{path.name}: bad entitlements magic 0x{emagic:x}')
        ent_xml = plistlib.loads(ent_blob[8:])
        ent_keys = sorted(ent_xml.keys())
        check(ent_keys == sorted(expected_entitlements),
              f'{path.name}: entitlements {ent_keys} != {sorted(expected_entitlements)}')
        check(all(bool(ent_xml[k]) for k in ent_keys), f'{path.name}: empty/false entitlement value')
        check(nspecial >= 5, f'{path.name}: nSpecialSlots {nspecial} < 5')
        check(sha256_bytes(ent_blob) == cd[hashoff - 32 * 5:hashoff - 32 * 4],
              f'{path.name}: special slot 5 (entitlements) hash mismatch')

    if is_bundle:
        check(bundle_root is not None, 'bundle_root required')
        contents = bundle_root / 'Contents'
        info_raw = (contents / 'Info.plist').read_bytes()
        info = plistlib.loads(info_raw)
        check(info['CFBundleIdentifier'] == expected_id, f'{bundle_root.name}: Info.plist identifier mismatch')
        resources_raw = (contents / '_CodeSignature/CodeResources').read_bytes()
        for slot_idx, data in [(1, info_raw), (2, slots.get(2)), (3, resources_raw)]:
            want = sha256_bytes(data) if data else bytes(32)
            got = cd[hashoff - 32 * slot_idx:hashoff - 32 * (slot_idx - 1)]
            check(want == got, f'{bundle_root.name}: special slot {slot_idx} hash mismatch')
        sealed = plistlib.loads(resources_raw).get('files2', {})
        actual_files = {
            str(p.relative_to(contents)): p
            for p in contents.rglob('*')
            if p.is_file() and p not in (path, contents / 'Info.plist', contents / '_CodeSignature/CodeResources')
        }
        check(set(sealed.keys()) == set(actual_files.keys()),
              f'{bundle_root.name}: CodeResources mismatch {set(sealed.keys())} vs {set(actual_files.keys())}')
        for rel, fp in actual_files.items():
            check(not fp.is_symlink(), f'{bundle_root.name}: symlink not allowed ({rel})')
            check(sealed[rel]['hash2'] == sha256_bytes(fp.read_bytes()), f'{bundle_root.name}: resource hash mismatch ({rel})')

    cdhash = sha256_bytes(cd)[:20].hex()
    return {
        'path': str(path),
        'identifier': ident,
        'filetype': filetype,
        'bytes': len(raw),
        'sha256': sha256_bytes(raw).hex(),
        'page_size': 1 << page_exp,
        'code_pages': ncode,
        'cdhash': cdhash,
        'entitlements': ent_keys,
    }


def main():
    if len(sys.argv) < 4:
        raise SystemExit(
            'usage: ag_sign_verify.py <exe|dylib|bundle|app> <path> <identifier> [entitlement ...]')
    mode = sys.argv[1]
    target = Path(sys.argv[2])
    ident = sys.argv[3]
    ents = sys.argv[4:] if len(sys.argv) > 4 else None
    if mode == 'exe':
        res = verify_macho(target, ident, expected_filetype=2, is_bundle=False, expected_entitlements=ents)
    elif mode == 'dylib':
        res = verify_macho(target, ident, expected_filetype=6, is_bundle=False, expected_entitlements=ents)
    elif mode == 'app':
        info = plistlib.loads((target / 'Contents/Info.plist').read_bytes())
        exe = target / 'Contents/MacOS' / info['CFBundleExecutable']
        res = verify_macho(exe, ident, expected_filetype=2, is_bundle=True, bundle_root=target, expected_entitlements=ents)
    elif mode == 'bundle':
        info = plistlib.loads((target / 'Contents/Info.plist').read_bytes())
        exe = target / 'Contents/MacOS' / info['CFBundleExecutable']
        res = verify_macho(exe, ident, expected_filetype=8, is_bundle=True, bundle_root=target, expected_entitlements=ents)
    else:
        raise SystemExit(f'unknown mode: {mode}')
    print(json.dumps(res, indent=2))


if __name__ == '__main__':
    main()
