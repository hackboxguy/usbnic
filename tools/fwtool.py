#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""usbnic firmware files, build-time only (standard library, no network).

  fwtool.py install --image app.uf2 --table pt.uf2 --slot-a OFF --slot-b OFF
                    --slot-size N[K] --flash-size N --out install.uf2
      RP2350 install UF2 for make flash and drag and drop: the partition
      table (picotool partition create), then the image in slot A with its
      "try before you buy" bit cleared, then slot B's first sector blanked.
      Every block has the "absolute" family, so the boot ROM writes it where
      it says whatever the board holds now (old single-image layout, A/B,
      blank) and then boots the image in A by the normal rules: B is not
      bootable, and A is not on trial.
      --records OFF,SIZE blanks the firmware-update record as well (a fresh
      install has no update history).
  fwtool.py fw --image app.uf2 --chip C --board B --app A --version V
               --date D --boot-kb N --slot-kb N --out app.fw
      The .fw update file for the web UI (core/app/fw_header.h): a 512-byte
      header naming chip, board, app, version and flash layout, then the
      image with its SHA-256. RP2350: the SDK's slot-targeted UF2, which
      must be "try before you buy" (the device runs it on trial).
  fwtool.py fwinfo FILE.fw    check a .fw file (header and payload hashes) and print it
  fwtool.py info FILE.uf2     blocks per family, address ranges, IMAGE_DEF flags
  fwtool.py --selftest

Output is a function of the inputs only (same inputs, same bytes).
"""
import argparse
import hashlib
import struct
import sys

UF2_MAGIC0, UF2_MAGIC1, UF2_MAGIC_END = 0x0A324655, 0x9E5D5157, 0x0AB16F30
UF2_FLAG_FAMILY = 0x00002000
UF2_FLAG_EXTENSIONS = 0x00008000
FAMILY_ABSOLUTE = 0xE48BFF57
FAMILY_RP2040 = 0xE48BFF56
FAMILY_RP2350_ARM_S = 0xE48BFF59
FAMILY_NAMES = {FAMILY_ABSOLUTE: 'absolute', FAMILY_RP2040: 'rp2040', 0xE48BFF58: 'data',
                FAMILY_RP2350_ARM_S: 'rp2350-arm-s', 0xE48BFF5A: 'rp2350-riscv', 0xE48BFF5B: 'rp2350-arm-ns'}
XIP_BASE = 0x10000000
PAGE = 256
SECTOR = 4096

# picobin (pico-sdk src/common/boot_picobin_headers/include/boot/picobin.h)
BLOCK_MARKER_START, BLOCK_MARKER_END = 0xFFFFDED3, 0xAB123579
ITEM_IMAGE_TYPE = 0x42
ITEM_LAST = 0xFF
IMAGE_TYPE_EXE = 0x1
IMAGE_TYPE_TBYB = 0x8000


class FwError(Exception):
    pass


# ---------------------------------------------------------------- UF2
def uf2_read(data):
    """[(family, addr, payload, flags)] from a UF2 file's bytes."""
    if len(data) % 512:
        raise FwError('UF2 length %d is not a multiple of 512' % len(data))
    out = []
    for i in range(0, len(data), 512):
        m0, m1, flags, addr, size, _bno, _n, fam = struct.unpack_from('<8I', data, i)
        (mend,) = struct.unpack_from('<I', data, i + 508)
        if (m0, m1, mend) != (UF2_MAGIC0, UF2_MAGIC1, UF2_MAGIC_END):
            raise FwError('bad UF2 magic in block %d' % (i // 512))
        if size > 476:
            raise FwError('bad UF2 payload size %d in block %d' % (size, i // 512))
        if not flags & UF2_FLAG_FAMILY:
            fam = None
        out.append((fam, addr, bytes(data[i + 32:i + 32 + size]), flags))
    return out


def uf2_write(pages, family):
    """pages: [(addr, 256 bytes)] in order -> UF2 bytes, one family."""
    out = bytearray()
    for n, (addr, payload) in enumerate(pages):
        if len(payload) != PAGE or addr % PAGE:
            raise FwError('page at 0x%08x is not one aligned 256-byte page' % addr)
        hdr = struct.pack('<8I', UF2_MAGIC0, UF2_MAGIC1, UF2_FLAG_FAMILY, addr, PAGE, n, len(pages), family)
        out += hdr + payload + bytes(476 - PAGE) + struct.pack('<I', UF2_MAGIC_END)
    return bytes(out)


def image_pages(blocks, family):
    """The pages of one family as {addr: bytearray(256)}; other families
    (pico-sdk's RP2350-E10 workaround block is "absolute") are left out."""
    pages = {}
    for fam, addr, payload, _flags in blocks:
        if fam != family:
            continue
        if len(payload) != PAGE or addr % PAGE:
            raise FwError('image block at 0x%08x is not one aligned 256-byte page' % addr)
        if addr in pages:
            raise FwError('two image blocks for 0x%08x' % addr)
        pages[addr] = bytearray(payload)
    if not pages:
        raise FwError('no blocks of family %s' % FAMILY_NAMES.get(family, hex(family)))
    return pages


# ---------------------------------------------------------------- picobin
class Flat:
    """Word access to sparse pages {addr: bytearray(256)}."""

    def __init__(self, pages):
        self.pages = pages

    def word(self, addr):
        p = self.pages.get(addr & ~(PAGE - 1))
        if p is None or addr % 4:
            raise FwError('picobin: no image data at 0x%08x' % addr)
        return struct.unpack_from('<I', p, addr % PAGE)[0]

    def set_word(self, addr, value):
        struct.pack_into('<I', self.pages[addr & ~(PAGE - 1)], addr % PAGE, value)


def block_loop(flat, base):
    """Blocks of the image's block loop (it starts in the first 4 KB) as
    [(block_addr, [(item_addr, header_word)])]."""
    first = None
    for a in range(base, base + SECTOR, 4):
        if (a & ~(PAGE - 1)) in flat.pages and flat.word(a) == BLOCK_MARKER_START:
            first = a
            break
    if first is None:
        raise FwError('picobin: no block in the first 4 KB of the image')
    blocks, b = [], first
    for _ in range(16):
        items, p = [], b + 4
        while True:
            h = flat.word(p)
            t = h & 0xFF
            if t == ITEM_LAST:
                link = struct.unpack('<i', struct.pack('<I', flat.word(p + 4)))[0]
                if flat.word(p + 8) != BLOCK_MARKER_END:
                    raise FwError('picobin: block at 0x%08x has no end marker' % b)
                break
            size = (h >> 8) & (0xFFFF if t & 0x80 else 0xFF)
            if size == 0:
                raise FwError('picobin: item of size 0 at 0x%08x' % p)
            items.append((p, h))
            p += 4 * size
        blocks.append((b, items))
        b += link
        if b == first:
            return blocks
        if flat.word(b) != BLOCK_MARKER_START:
            raise FwError('picobin: block loop link to 0x%08x is not a block' % b)
    raise FwError('picobin: block loop does not close')


def image_defs(flat, base):
    """[(item_addr, flags)] of the executable IMAGE_TYPE items in the loop."""
    out = []
    for _b, items in block_loop(flat, base):
        for p, h in items:
            if h & 0xFF == ITEM_IMAGE_TYPE and ((h >> 16) & 0xF) == IMAGE_TYPE_EXE:
                out.append((p, h >> 16))
    return out


def clear_tbyb(pages, base):
    """Clear the TBYB flag of the IMAGE_DEF the boot ROM boots (the last
    executable one in the block loop), as the ROM's explicit_buy does in
    flash (a 1 -> 0 bit). Only that one: an earlier IMAGE_DEF (the SDK's
    start block) lies inside the hashed image data, and the ROM leaves it
    alone too. Returns 1 if the flag was set, 0 if not."""
    flat = Flat(pages)
    defs = image_defs(flat, base)
    if not defs:
        raise FwError('picobin: no executable IMAGE_DEF')
    p, flags = defs[-1]
    if not flags & IMAGE_TYPE_TBYB:
        return 0
    flat.set_word(p, flat.word(p) & ~(IMAGE_TYPE_TBYB << 16))
    return 1


# ---------------------------------------------------------------- install
def parse_size(s):
    s = s.strip().upper()
    mul = 1024 if s.endswith('K') else 1
    return int(s.rstrip('K'), 0) * mul


def make_install(image_uf2, table_uf2, slot_a, slot_b, slot_size, flash_size, records=None):
    if slot_a % SECTOR or slot_b % SECTOR or slot_b < slot_a + slot_size or slot_b + slot_size > flash_size:
        raise FwError('bad layout: A 0x%x, B 0x%x, slot %d, flash %d' % (slot_a, slot_b, slot_size, flash_size))
    table = uf2_read(table_uf2)
    if not table or any(fam != FAMILY_ABSOLUTE or addr + len(pl) > XIP_BASE + slot_a
                        for fam, addr, pl, _f in table):
        raise FwError('partition table UF2 must be "absolute" blocks below slot A')
    pages = image_pages(uf2_read(image_uf2), FAMILY_RP2350_ARM_S)
    lo, hi = min(pages), max(pages) + PAGE
    if lo != XIP_BASE or hi - XIP_BASE > slot_size:
        raise FwError('image 0x%08x..0x%08x does not fit slot A (%d bytes, linked at 0x%08x)'
                      % (lo, hi, slot_size, XIP_BASE))
    cleared = clear_tbyb(pages, XIP_BASE)
    out = [(addr, bytes(pl)) for _fam, addr, pl, _f in table]
    out += [(XIP_BASE + slot_a + (a - XIP_BASE), bytes(pages[a])) for a in sorted(pages)]
    out += [(XIP_BASE + slot_b + o, b'\xff' * PAGE) for o in range(0, SECTOR, PAGE)]
    if records:
        r_off, r_size = records
        if r_off % SECTOR or r_size % SECTOR or r_off < slot_b + slot_size or r_off + r_size > flash_size:
            raise FwError('bad update-record region 0x%x+%d' % (r_off, r_size))
        out += [(XIP_BASE + r_off + o, b'\xff' * PAGE) for o in range(0, r_size, PAGE)]
    return uf2_write(out, FAMILY_ABSOLUTE), cleared, hi - lo


def cmd_install(a):
    with open(a.image, 'rb') as f:
        img = f.read()
    with open(a.table, 'rb') as f:
        pt = f.read()
    records = tuple(int(x, 0) for x in a.records.split(',')) if a.records else None
    data, cleared, size = make_install(img, pt, a.slot_a, a.slot_b, parse_size(a.slot_size), a.flash_size,
                                       records)
    with open(a.out, 'wb') as f:
        f.write(data)
    print('fwtool: %s: table + %d-byte image at 0x%x (TBYB bit cleared: %s) + B blank at 0x%x'
          % (a.out, size, a.slot_a, 'yes' if cleared else 'was not set', a.slot_b))


def cmd_info(a):
    with open(a.file, 'rb') as f:
        blocks = uf2_read(f.read())
    fams = {}
    for fam, addr, pl, _fl in blocks:
        lo, hi, n = fams.get(fam, (addr, addr + len(pl), 0))
        fams[fam] = (min(lo, addr), max(hi, addr + len(pl)), n + 1)
    for fam, (lo, hi, n) in sorted(fams.items(), key=lambda x: x[1][0]):
        print('%-13s %4d blocks  0x%08x..0x%08x' % (FAMILY_NAMES.get(fam, fam and hex(fam)), n, lo, hi))
    for fam in (FAMILY_RP2350_ARM_S, FAMILY_ABSOLUTE):
        if fam not in fams:
            continue
        pages, found = image_pages(blocks, fam), set()
        for base in sorted({a & ~(SECTOR - 1) for a in pages}):   # an image starts in some sector
            try:
                found.update(image_defs(Flat(pages), base))
            except FwError:
                pass
        for p, flags in sorted(found):
            print('IMAGE_DEF at 0x%08x: flags 0x%04x, tbyb %s' % (p, flags, 'set' if flags & IMAGE_TYPE_TBYB else 'clear'))


# ---------------------------------------------------------------- .fw
FW_MAGIC = b'USBNICFW'
FW_HEADER = 512
KIND_RP2350_IMAGE = 1
KIND_NAMES = {1: 'rp2350 image (A or B)', 2: 'rp2040 image, slot A', 3: 'rp2040 image, slot B'}
FW_TEXT = (('chip', 24, 16), ('board', 40, 32), ('app', 72, 32), ('version', 104, 48), ('date', 152, 24))


def rp2350_payload(image_uf2, slot_size):
    """The slot image from the SDK's UF2: its rp2350-arm-s pages from
    0x10000000 (gaps 0xff), checked to be TBYB."""
    pages = image_pages(uf2_read(image_uf2), FAMILY_RP2350_ARM_S)
    lo, hi = min(pages), max(pages) + PAGE
    if lo != XIP_BASE or hi - XIP_BASE > slot_size:
        raise FwError('image 0x%08x..0x%08x does not fit a %d-byte slot linked at 0x%08x'
                      % (lo, hi, slot_size, XIP_BASE))
    defs = image_defs(Flat(pages), XIP_BASE)
    if not defs or not defs[-1][1] & IMAGE_TYPE_TBYB:
        raise FwError('image is not "try before you buy": the device could not run it on trial')
    img = bytearray(b'\xff' * (hi - lo))
    for a, p in pages.items():
        img[a - lo:a - lo + PAGE] = p
    return bytes(img)


def make_fw(meta, payloads):
    """meta: dict chip/board/app/version/date (str), boot_kb, slot_kb (int);
    payloads: [(kind, bytes)] -> .fw bytes."""
    if not 1 <= len(payloads) <= 4:
        raise FwError('1 to 4 payloads')
    h = bytearray(FW_HEADER)
    h[0:8] = FW_MAGIC
    body, table, off = b'', [], FW_HEADER
    for kind, data in payloads:
        table.append(struct.pack('<4I', kind, off, len(data), 0) + hashlib.sha256(data).digest())
        body += data
        off += len(data)
    struct.pack_into('<4I', h, 8, 1, FW_HEADER, off, 0)
    for name, o, n in FW_TEXT:
        v = meta[name].encode('ascii')
        if not 0 < len(v) < n or any(c < 0x20 or c > 0x7e or c in b'"\\' for c in v):
            raise FwError('%s %r: 1..%d printable characters, no quotes' % (name, meta[name], n - 1))
        h[o:o + len(v)] = v
    struct.pack_into('<4I', h, 176, meta['boot_kb'], meta['slot_kb'], len(payloads), 0)
    h[192:192 + 48 * len(table)] = b''.join(table)
    h[480:512] = hashlib.sha256(bytes(h[:480])).digest()
    return bytes(h) + body


def read_fw(data):
    """Check a .fw file like the device does (header) plus every payload
    hash -> (meta, [(kind, offset, size)])."""
    if len(data) < FW_HEADER or data[:8] != FW_MAGIC:
        raise FwError('not a usbnic .fw file')
    h = data[:FW_HEADER]
    fmt, hsize, fsize, flags = struct.unpack_from('<4I', h, 8)
    if (fmt, hsize, flags) != (1, FW_HEADER, 0) or struct.unpack_from('<I', h, 384)[0] != 0:
        raise FwError('unsupported .fw format/flags/signature')
    if hashlib.sha256(h[:480]).digest() != h[480:512]:
        raise FwError('.fw header hash mismatch')
    if fsize != len(data):
        raise FwError('.fw size %d, header says %d' % (len(data), fsize))
    meta = {name: h[o:o + n].split(b'\0')[0].decode('ascii') for name, o, n in FW_TEXT}
    meta['boot_kb'], meta['slot_kb'], n = struct.unpack_from('<3I', h, 176)
    if not 1 <= n <= 4:
        raise FwError('bad payload count')
    out, end = [], FW_HEADER
    for i in range(n):
        kind, off, size, _z = struct.unpack_from('<4I', h, 192 + 48 * i)
        if not kind or not size or off < end or off + size > fsize:
            raise FwError('bad payload table')
        if hashlib.sha256(data[off:off + size]).digest() != h[192 + 48 * i + 16:192 + 48 * i + 48]:
            raise FwError('payload %d hash mismatch' % i)
        out.append((kind, off, size))
        end = off + size
    if end != fsize:
        raise FwError('payloads do not end at the end of the file')
    return meta, out


def cmd_fw(a):
    with open(a.image, 'rb') as f:
        img = f.read()
    if a.chip != 'rp2350':
        raise FwError('fw: only rp2350 so far')
    meta = {'chip': a.chip, 'board': a.board, 'app': a.app, 'version': a.version, 'date': a.date,
            'boot_kb': a.boot_kb, 'slot_kb': a.slot_kb}
    payload = rp2350_payload(img, a.slot_kb * 1024)
    data = make_fw(meta, [(KIND_RP2350_IMAGE, payload)])
    read_fw(data)
    with open(a.out, 'wb') as f:
        f.write(data)
    print('fwtool: %s: %s %s %s for %s, %d-byte image' % (a.out, a.app, a.version, a.chip, a.board, len(payload)))


def cmd_fwinfo(a):
    with open(a.file, 'rb') as f:
        meta, payloads = read_fw(f.read())
    for k in ('chip', 'board', 'app', 'version', 'date'):
        print('%-8s %s' % (k, meta[k]))
    print('layout   %d KB before the slots, %d KB slots' % (meta['boot_kb'], meta['slot_kb']))
    for kind, off, size in payloads:
        print('payload  %s: %d bytes at %d, sha256 ok' % (KIND_NAMES.get(kind, 'kind %d' % kind), size, off))


# ---------------------------------------------------------------- self-test
def _test_image(tbyb=True):
    """A minimal two-block loop like a sealed SDK image: an IMAGE_DEF at
    0x100, a second block with an IMAGE_DEF and a hash item near the end."""
    img = bytearray(b'\xa5' * 3 * PAGE)

    def put(off, words):
        for i, w in enumerate(words):
            struct.pack_into('<I', img, off + 4 * i, w)
    flags = IMAGE_TYPE_EXE | (IMAGE_TYPE_TBYB if tbyb else 0) | 0x1020
    b1, b2 = 0x100, 0x200
    put(b1, [BLOCK_MARKER_START, ITEM_IMAGE_TYPE | 1 << 8 | flags << 16,
             ITEM_LAST | 1 << 8, (b2 - b1) & 0xFFFFFFFF, BLOCK_MARKER_END])
    put(b2, [BLOCK_MARKER_START, ITEM_IMAGE_TYPE | 1 << 8 | flags << 16, 0x4B | 3 << 8, 0x11111111, 0x22222222,
             ITEM_LAST | 4 << 8, (b1 - b2) & 0xFFFFFFFF, BLOCK_MARKER_END])
    pages = [(XIP_BASE + o, bytes(img[o:o + PAGE])) for o in range(0, len(img), PAGE)]
    e10 = struct.pack('<8I', UF2_MAGIC0, UF2_MAGIC1, UF2_FLAG_FAMILY | UF2_FLAG_EXTENSIONS, 0x10FFFF00,
                      PAGE, 0, 2, FAMILY_ABSOLUTE) + bytes(476) + struct.pack('<I', UF2_MAGIC_END)
    return e10 + uf2_write(pages, FAMILY_RP2350_ARM_S), img


def selftest():
    ok = True

    def check(name, cond):
        nonlocal ok
        print('%s  %s' % ('PASS' if cond else 'FAIL', name))
        ok = ok and cond
    uf2, img = _test_image()
    pt = uf2_write([(XIP_BASE, b'\x5a' * PAGE)], FAMILY_ABSOLUTE)
    out, cleared, size = make_install(uf2, pt, 0x2000, 0x1F1000, 1980 * 1024, 4 << 20)
    blocks = uf2_read(out)
    check('every block is "absolute", numbered 0..n-1 of n',
          all(f == FAMILY_ABSOLUTE for f, _a, _p, _fl in blocks) and
          [struct.unpack_from('<2I', out, i * 512 + 20) for i in range(len(blocks))] ==
          [(i, len(blocks)) for i in range(len(blocks))])
    check('table first, at 0x10000000', blocks[0][1] == XIP_BASE and blocks[0][2] == b'\x5a' * PAGE)
    check('E10 workaround block of the image UF2 not copied', all(a != 0x10FFFF00 for _f, a, _p, _fl in blocks))
    a_pages = {a: bytearray(p) for _f, a, p, _fl in blocks if XIP_BASE + 0x2000 <= a < XIP_BASE + 0x1F1000}
    check('image moved to slot A, %d bytes' % size, sorted(a_pages) == [XIP_BASE + 0x2000 + o for o in (0, 256, 512)])
    defs = image_defs(Flat({a - 0x2000: p for a, p in a_pages.items()}), XIP_BASE)
    check('TBYB cleared in the last IMAGE_DEF only (the one the ROM boots), nothing else changed',
          cleared == 1 and len(defs) == 2 and defs[0][1] & IMAGE_TYPE_TBYB and not defs[1][1] & IMAGE_TYPE_TBYB and
          defs[1][0] == XIP_BASE + 0x204 and
          sum(bin(x ^ y).count('1') for x, y in zip(b''.join(bytes(a_pages[a]) for a in sorted(a_pages)), img)) == 1)
    b_pages = [(a, p) for _f, a, p, _fl in blocks if a >= XIP_BASE + 0x1F1000]
    check('slot B first sector blanked (16 pages of 0xff)',
          [a for a, _p in b_pages] == [XIP_BASE + 0x1F1000 + o for o in range(0, SECTOR, PAGE)] and
          all(p == b'\xff' * PAGE for _a, p in b_pages))
    check('reproducible', make_install(uf2, pt, 0x2000, 0x1F1000, 1980 * 1024, 4 << 20)[0] == out)
    uf2_clear, _ = _test_image(tbyb=False)
    check('an image without TBYB passes unchanged',
          make_install(uf2_clear, pt, 0x2000, 0x1F1000, 1980 * 1024, 4 << 20)[1] == 0)
    for name, args in (('image larger than the slot', (uf2, pt, 0x2000, 0x1F1000, 512, 4 << 20)),
                       ('table not "absolute"', (uf2, uf2_write([(XIP_BASE, bytes(PAGE))], FAMILY_RP2350_ARM_S),
                                                 0x2000, 0x1F1000, 1980 * 1024, 4 << 20)),
                       ('slots overlap', (uf2, pt, 0x2000, 0x3000, 1980 * 1024, 4 << 20)),
                       ('no rp2350 image', (pt, pt, 0x2000, 0x1F1000, 1980 * 1024, 4 << 20)),
                       ('truncated UF2', (uf2[:-1], pt, 0x2000, 0x1F1000, 1980 * 1024, 4 << 20))):
        try:
            make_install(*args)
            check('refuses: ' + name, False)
        except FwError:
            check('refuses: ' + name, True)
    broken = bytearray(uf2)
    struct.pack_into('<I', broken, 2 * 512 + 32 + 12, 0x40)  # block at 0x100 (UF2 block 2): link -> 0x140
    try:
        make_install(bytes(broken), pt, 0x2000, 0x1F1000, 1980 * 1024, 4 << 20)
        check('refuses: broken block loop', False)
    except FwError:
        check('refuses: broken block loop', True)
    out_r = make_install(uf2, pt, 0x2000, 0x1F1000, 1980 * 1024, 4 << 20, (0x3E0000, 0x2000))[0]
    r_pages = [(a, p) for _f, a, p, _fl in uf2_read(out_r) if a >= XIP_BASE + 0x3E0000]
    check('install --records blanks the update record (8 KB of 0xff)',
          [a for a, _p in r_pages] == [XIP_BASE + 0x3E0000 + o for o in range(0, 0x2000, PAGE)] and
          all(p == b'\xff' * PAGE for _a, p in r_pages))
    meta = {'chip': 'rp2350', 'board': 'rp2350-nologo-usb', 'app': 'probe', 'version': '1.2.3-4-gabcdef0',
            'date': '2026-12-05T00:00:00Z', 'boot_kb': 8, 'slot_kb': 1980}
    payload = rp2350_payload(uf2, 1980 * 1024)
    check('fw payload = the image bytes from 0x10000000', payload == bytes(img))
    fw = make_fw(meta, [(KIND_RP2350_IMAGE, payload)])
    m2, pl = read_fw(fw)
    check('fw: header round trip, payload right after the header',
          m2 == meta and pl == [(1, 512, len(img))] and fw[512:] == bytes(img) and
          fw[:8] == FW_MAGIC and hashlib.sha256(fw[:480]).digest() == fw[480:512])
    check('fw: reproducible', make_fw(meta, [(KIND_RP2350_IMAGE, payload)]) == fw)
    for name, f in (('flipped payload byte', fw[:600] + bytes([fw[600] ^ 1]) + fw[601:]),
                    ('flipped header byte', fw[:30] + bytes([fw[30] ^ 1]) + fw[31:]),
                    ('truncated', fw[:-1])):
        try:
            read_fw(f)
            check('fwinfo refuses: ' + name, False)
        except FwError:
            check('fwinfo refuses: ' + name, True)
    try:
        rp2350_payload(uf2_clear, 1980 * 1024)
        check('fw refuses an image that is not TBYB', False)
    except FwError:
        check('fw refuses an image that is not TBYB', True)
    return ok


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--selftest', action='store_true')
    sub = ap.add_subparsers(dest='cmd')
    p = sub.add_parser('install', help='RP2350 install UF2')
    p.add_argument('--image', required=True)
    p.add_argument('--table', required=True)
    p.add_argument('--slot-a', required=True, type=lambda s: int(s, 0))
    p.add_argument('--slot-b', required=True, type=lambda s: int(s, 0))
    p.add_argument('--slot-size', required=True)
    p.add_argument('--flash-size', required=True, type=lambda s: int(s, 0))
    p.add_argument('--records', help='OFF,SIZE of the update record to blank')
    p.add_argument('--out', required=True)
    p = sub.add_parser('fw', help='.fw update file')
    p.add_argument('--image', required=True)
    for k in ('chip', 'board', 'app', 'version', 'date', 'out'):
        p.add_argument('--' + k, required=True)
    p.add_argument('--boot-kb', required=True, type=int)
    p.add_argument('--slot-kb', required=True, type=int)
    p = sub.add_parser('fwinfo', help='check and print a .fw file')
    p.add_argument('file')
    p = sub.add_parser('testfw', help='write a small valid .fw (unit tests)')
    p.add_argument('out')
    p = sub.add_parser('info', help='what a UF2 holds')
    p.add_argument('file')
    a = ap.parse_args(argv)
    try:
        if a.selftest:
            return 0 if selftest() else 1
        if a.cmd == 'install':
            cmd_install(a)
        elif a.cmd == 'fw':
            cmd_fw(a)
        elif a.cmd == 'fwinfo':
            cmd_fwinfo(a)
        elif a.cmd == 'testfw':
            uf2, _img = _test_image()
            meta = {'chip': 'rp2350', 'board': 'rp2350-nologo-usb', 'app': 'probe', 'version': '1.2.3',
                    'date': '2026-12-05T00:00:00Z', 'boot_kb': 8, 'slot_kb': 1980}
            with open(a.out, 'wb') as f:
                f.write(make_fw(meta, [(KIND_RP2350_IMAGE, rp2350_payload(uf2, 1980 * 1024))]))
        elif a.cmd == 'info':
            cmd_info(a)
        else:
            ap.print_help()
            return 2
    except (FwError, OSError) as e:
        print('fwtool: error: %s' % e, file=sys.stderr)
        return 1
    return 0


if __name__ == '__main__':
    sys.exit(main())
