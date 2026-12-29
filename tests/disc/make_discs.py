#!/usr/bin/env python3
"""The images disctest reads: made-up games' directories as their discs have
them, in the ways a disc is kept, and archives of the directory and of the disc.

    make_discs.py <directory> <core>       core: vitaquake3 or boom3

<directory>/list.txt says what is to be found in each: the image, a tab, the
directory with the same files, a tab, the directory of the game ("-": it is to
be refused).
"""
import hashlib
import io
import lzma
import os
import random
import struct
import sys
import zipfile
import zlib

SECTOR = 2048


def both32(n):
    return struct.pack('<I', n) + struct.pack('>I', n)


def both16(n):
    return struct.pack('<H', n) + struct.pack('>H', n)


def record(name, at, size, directory):
    n = 33 + len(name)
    r = both32(at) + both32(size) + bytes(7) + bytes([2 if directory else 0, 0, 0])
    r = bytes([n + n % 2, 0]) + r + both16(1) + bytes([len(name)]) + name
    return r + bytes(n % 2)


def iso(files, joliet=False):
    """ISO 9660. files: {'DIR/NAME.EXT': bytes}. joliet: a list of the names as
    they are; the other has none that is right then"""
    dirs = {'': []}
    for path in files:
        parts = path.split('/')
        for i in range(1, len(parts)):
            d = '/'.join(parts[:i])
            if d not in dirs:
                dirs[d] = []
                dirs['/'.join(parts[:i - 1])].append((parts[i - 1], d, True))
        dirs['/'.join(parts[:-1])].append((parts[-1], path, False))
    at, where = 20, {}
    for d in dirs:
        where[d] = at
        at += 4
    for path, data in files.items():
        where[path] = at
        at += (len(data) + SECTOR - 1) // SECTOR
    out = bytearray(at * SECTOR)
    for path, data in files.items():
        out[where[path] * SECTOR:where[path] * SECTOR + len(data)] = data
    for d, entries in dirs.items():
        up = where['/'.join(d.split('/')[:-1])]
        b = record(b'\0', where[d], 4 * SECTOR, True) + record(b'\1', up, 4 * SECTOR, True)
        for name, path, is_dir in sorted(entries):
            r = record((name if is_dir else name + ';1').encode('utf-16-be' if joliet else 'ascii'), where[path],
                       4 * SECTOR if is_dir else len(files[path]), is_dir)
            if len(b) // SECTOR != (len(b) + len(r) - 1) // SECTOR:
                b += bytes(SECTOR - len(b) % SECTOR)
            b += r
        assert len(b) <= 4 * SECTOR
        out[where[d] * SECTOR:where[d] * SECTOR + len(b)] = b
    pvd = bytearray(SECTOR)
    pvd[0:7] = b'\1CD001\1'
    pvd[80:88] = both32(at)
    pvd[128:132] = both16(SECTOR)
    pvd[156:190] = record(b'\0', where[''], 4 * SECTOR, True)
    out[16 * SECTOR:17 * SECTOR] = pvd
    if joliet:
        out[17 * SECTOR:18 * SECTOR] = pvd
        out[17 * SECTOR] = 2
        out[17 * SECTOR + 88:17 * SECTOR + 91] = b'%/E'
        nothing = record(b'\0', at - 1, SECTOR, True)
        out[16 * SECTOR + 156:16 * SECTOR + 156 + len(nothing)] = nothing
    end = 18 if joliet else 17
    out[end * SECTOR:end * SECTOR + 7] = b'\xffCD001\1'
    return bytes(out)


def raw(image, mode):
    """All 2352 bytes of each sector (2336: but for its first 16)"""
    out = []
    for i in range(0, len(image), SECTOR):
        if mode != 2336:
            out.append(b'\0' + b'\xff' * 10 + b'\0' + bytes([0, 2, 0, mode]))
        if mode == 1:
            out.append(image[i:i + SECTOR] + bytes(288))
        else:
            out.append(bytes(8) + image[i:i + SECTOR] + bytes(280))
    return b''.join(out)


def deflated(data):
    z = zlib.compressobj(6, zlib.DEFLATED, -15)
    return z.compress(data) + z.flush()


def cabinet(files, block=10240):
    """InstallShield 5's: data1.hdr and data1.cab. files: {'dir/name': bytes};
    each is in blocks that are deflated by themselves."""
    dirs = sorted({os.path.dirname(n) for n in files})
    cab, about = bytearray(512), []
    for name, data in files.items():
        packed = b''
        for i in range(0, len(data), block):
            b = deflated(data[i:i + block])
            packed += struct.pack('<H', len(b)) + b
        about.append((name, len(data), len(packed), len(cab)))
        cab += packed
    count = len(dirs) + len(about)
    table, strings = [0] * count, b''
    base = count * 4
    room = len(about) * 0x3a
    text = base + room
    for i, d in enumerate(dirs):
        table[i] = text + len(strings)
        strings += d.replace('/', '\\').encode() + b'\0'
    entries = b''
    for i, (name, size, stored, at) in enumerate(about):
        table[len(dirs) + i] = base + len(entries)
        e = struct.pack('<IIHII', text + len(strings), dirs.index(os.path.dirname(name)), 4, size, stored)
        e = e.ljust(38, b'\0') + struct.pack('<I', at)
        entries += e.ljust(0x3a, b'\0')
        strings += os.path.basename(name).encode() + b'\0'
    body = struct.pack('<%dI' % count, *table) + entries + strings
    start = struct.pack('<IIII', 0x28635349, 0x1005201, 0, 512)
    about_it = bytearray(256)
    struct.pack_into('<I', about_it, 12, 256)
    struct.pack_into('<III', about_it, 20, len(body), len(body), len(dirs))
    struct.pack_into('<I', about_it, 40, len(about))
    hdr = start.ljust(512, b'\0') + bytes(about_it) + body
    cab[0:len(start)] = start
    struct.pack_into('<IIII', cab, 20, 512, 0, 0, len(about) - 1)
    return {'DATA1.HDR': hdr, 'DATA1.CAB': bytes(cab)}


def cabinets(files, version=5, piece=32768, lengths=True, split=0, scramble=False, header=True):
    """The other ways there are: version 6, several cabinets of no more than
    "split" bytes, blocks that end with a mark and have no length, the cipher,
    and data1.cab with the list in it. (unshield reads them.)"""
    dirs = []
    packed = []
    for path, data in files.items():
        d = path.rpartition('\\')[0]
        if d not in dirs:
            dirs.append(d)
        stored, at = b'', 0
        while at < len(data):
            size = piece
            z = zlib.compressobj(9, zlib.DEFLATED, -15)
            part = z.compress(data[at:at + size])
            part += z.flush() if lengths else z.flush(zlib.Z_SYNC_FLUSH)
            stored += (struct.pack('<H', len(part)) if lengths else b'') + part
            at += size
        if scramble:
            out = bytearray(len(stored))
            for i, c in enumerate(stored):
                c = (c + i % 0x47) & 255
                out[i] = ((c << 2 | c >> 6) & 255) ^ 0xd5
            stored = bytes(out)
        packed.append((path, data, stored))
    # which bytes are in which cabinet
    head = 20 + (40 if version == 5 else 64)
    volumes = [[]]
    room = split or 1 << 40
    where = []
    used = head
    for i, (path, data, stored) in enumerate(packed):
        at, first = 0, True
        while at < len(stored):
            if used + 16 >= room:
                volumes.append([])
                used = head
            n = min(len(stored) - at, room - used)
            volumes[-1].append((i, used, stored[at:at + n]))
            if first:
                where.append((len(volumes), used))
                first = False
            used += n
            at += n
    count = len(packed)
    # the list
    table = 4 * (len(dirs) + (count if version == 5 else 0))
    strings, offsets = b'', {}
    records = 0x3a * count if version == 5 else 0x57 * count
    for s in dirs + [p[0].rpartition('\\')[2] for p in packed]:
        if s not in offsets:
            offsets[s] = table + records + len(strings)
            strings += s.encode() + b'\0'
    body = b''.join(struct.pack('<I', offsets[d]) for d in dirs)
    if version == 5:
        body += b''.join(struct.pack('<I', table + 0x3a * i) for i in range(count))
    for i, (path, data, stored) in enumerate(packed):
        d, _, name = path.rpartition('\\')
        pieces = [v for v in range(len(volumes)) if any(p[0] == i for p in volumes[v])]
        flags = 4 | (1 if len(pieces) > 1 and version > 5 else 0) | (2 if scramble else 0)
        if version == 5:
            body += (struct.pack('<IHHHII', offsets[name], dirs.index(d), 0, flags, len(data), len(stored))
                     + bytes(20) + struct.pack('<I', where[i][1]) + hashlib.md5(data).digest())
        else:
            body += (struct.pack('<HQQQ', flags, len(data), len(stored), where[i][1])
                     + hashlib.md5(data).digest() + bytes(16)
                     + struct.pack('<IH', offsets[name], dirs.index(d)) + bytes(12)
                     + struct.pack('<IIBH', 0, 0, 0, where[i][0]))
    body += strings
    descriptor = bytearray(0x276)
    struct.pack_into('<I', descriptor, 0x0c, 0x276)
    struct.pack_into('<II', descriptor, 0x14, len(body), len(body))       # (without the group)
    struct.pack_into('<I', descriptor, 0x1c, len(dirs))
    struct.pack_into('<II', descriptor, 0x28, count, table)
    # (a group with all of the files: unshield, which these were held against,
    # goes by those)
    group = 0x276 + len(body)
    struct.pack_into('<I', descriptor, 0x3e, group)
    skip = 0x48 if version == 5 else 0x12
    body += struct.pack('<III', group + 24 + skip, group + 12, 0)
    body += struct.pack('<I', group + 24 + skip) + bytes(skip) + struct.pack('<II', 0, count - 1) + b'All\0'
    descriptor = bytes(descriptor) + body
    number = 0x01005000 if version == 5 else 0x01006000
    hdr = struct.pack('<IIIII', 0x28635349, number, 0, 512, len(descriptor)) + bytes(492) + descriptor
    out = {}
    if header:
        out['data1.hdr'] = hdr
    for v, parts in enumerate(volumes):
        def of(k):
            i, at, data = parts[k]
            whole = packed[i]
            return at, len(whole[1]) if len(data) == len(whole[2]) else 0, len(data)
        first, last = of(0), of(-1)
        if version == 5:
            vol = struct.pack('<10I', head, 0, parts[0][0], parts[-1][0], *first, *last)
        else:
            vol = struct.pack('<IIII6Q', head, 0, parts[0][0], parts[-1][0], *first, *last)
        cab = struct.pack('<IIIII', 0x28635349, number, 0, 0, 0) + vol
        cab += b''.join(p[2] for p in parts)
        if not header:          # (its list is in it, behind the files here)
            assert len(volumes) == 1
            cab = struct.pack('<IIIII', 0x28635349, number, 0, len(cab), len(descriptor)) + cab[20:] + descriptor
        out['data%d.cab' % (v + 1)] = cab
    return out


def rar(files, parts=None):
    """RAR 5, its files stored; or its volumes, of so many bytes of data each"""
    def vint(n):
        out = b''
        while n > 127:
            out += bytes([n & 127 | 128])
            n >>= 7
        return out + bytes([n])

    def block(body):
        body = vint(len(body)) + body
        return struct.pack('<I', zlib.crc32(body)) + body

    def start(n):
        return b'Rar!\x1a\7\1\0' + (block(vint(1) + vint(0) + (vint(0) if parts is None else vint(1) if not n
                                                              else vint(3) + vint(n))))

    out, now, room = [], start(0), parts
    for name, data in files.items():
        name, at, first = name.encode(), 0, True
        while first or at < len(data):
            if parts is not None and not room:
                out.append(now + block(vint(5) + vint(0) + vint(1)))
                now, room = start(len(out)), parts
            piece = data[at:] if parts is None else data[at:at + room]
            at += len(piece)
            if parts is not None:
                room -= len(piece)
            flags = 2 | (0 if first else 8) | (16 if at < len(data) else 0)
            now += block(vint(2) + vint(flags) + vint(len(piece)) + vint(4) + vint(len(data)) + vint(0)
                         + struct.pack('<I', zlib.crc32(data if at == len(data) else piece))
                         + vint(0) + vint(0) + vint(len(name)) + name) + piece
            first = False
    out.append(now + block(vint(5) + vint(0) + vint(0)))
    return out[0] if parts is None else out


def sevenzip(files):
    """7z, its files one after another in one LZMA stream"""
    def num(n):
        return bytes([n]) if n < 128 else b'\xff' + struct.pack('<Q', n)

    names = b''.join(n.encode('utf-16-le') + b'\0\0' for n in files)
    whole = b''.join(files.values())
    how = {'id': lzma.FILTER_LZMA1, 'preset': 0, 'dict_size': 1 << 20, 'lc': 3, 'lp': 0, 'pb': 2}
    packed = lzma.compress(whole, lzma.FORMAT_RAW, filters=[how])
    header = (b'\1\4' + b'\6\0\1\x09' + num(len(packed)) + b'\0'
              + b'\7\x0b\1\0\1\x23\3\1\1\5\x5d' + struct.pack('<I', 1 << 20)
              + b'\x0c' + num(len(whole)) + b'\0'
              + b'\x08\x0d' + num(len(files)) + b'\x09'
              + b''.join(num(len(d)) for d in list(files.values())[:-1])
              + b'\x0a\1' + b''.join(struct.pack('<I', zlib.crc32(d)) for d in files.values()) + b'\0\0'
              + b'\5' + num(len(files)) + b'\x11' + num(len(names) + 1) + b'\0' + names + b'\0\0')
    start = struct.pack('<QQI', len(packed), len(header), zlib.crc32(header))
    return (b'7z\xbc\xaf\x27\x1c\0\4' + struct.pack('<I', zlib.crc32(start)) + start + packed + header)


def inno(files, how='lzma', wide=False, more=0, split=None, parts=None):
    """An installer of Inno Setup's: a program, the files as one, and what is
    known of them in two blocks. more: how much longer an entry is. split: the
    data is in slices of this length, and those are given too. parts: each file
    is in ones of this length, as GOG has them"""
    def string(s):
        s = s.encode('utf-16-le' if wide else 'latin-1')
        return struct.pack('<I', len(s)) + s

    def pack(data, how):
        if how == 'stored':
            return data
        two = how == 'lzma2'
        size = 1 << 20
        way = {'id': lzma.FILTER_LZMA2 if two else lzma.FILTER_LZMA1, 'preset': 0, 'dict_size': size}
        return (bytes([16]) if two else b'\x5d' + struct.pack('<I', size)) + lzma.compress(data, lzma.FORMAT_RAW, filters=[way])

    def block(data):
        data = pack(data, 'lzma')
        data = b''.join(struct.pack('<I', zlib.crc32(data[i:i + 4096])) + data[i:i + 4096] for i in range(0, len(data), 4096))
        return struct.pack('<IIB', 0, len(data), 1) + data

    files = {'readme.exe': bytes(range(256)) * 12, **files}
    calls = {}
    if parts:
        cut = {}
        for name, data in files.items():
            pieces = [data[i:i + parts] for i in range(0, len(data), parts)] or [b'']
            for n, piece in enumerate(pieces):
                part = '{tmp}/%s/%d' % (name, n)
                cut[part] = zlib.compress(piece, 1)
                calls[part] = ("after_install('%032x', '%d', '%d')" % (n, len(cut[part]), len(piece)),
                               '' if n else "before_install('%032x', '%s', %d)" % (n, name.replace('/', '\\'), len(pieces)))
        files = cut
    whole = b''.join(files.values())
    packed = pack(whole, how)
    slices = [b'']
    if split:
        data = b'zlb\x1a' + packed
        slices = [b'idska32\x1a' + struct.pack('<I', 0) + data[i:i + split] for i in range(0, len(data), split)]
    last = len(slices) - 1
    entries = places = b''
    at = 0
    for n, (name, data) in enumerate(files.items()):
        entries += (string('') + string(('' if parts else '{app}\\') + name.replace('/', '\\')) + string('') * 6
                    + b''.join(string(call) for call in calls.get(name, ('', '')))
                    + struct.pack('<IIHIIH', 0, 0x4000000, 0, 0, 0, 0) + struct.pack('<I', n) + bytes(12) + b'\xff\xff' + bytes(5 + more))
        places += struct.pack('<IIIQQQ', 0, last, 12 if split else 0, at, len(data), len(packed)) + bytes(38 + more)
        at += len(data)
    first = string('A Game') * 9 + bytes(77) + string('{app}\\saves') + entries + string('') + string('{app}\\readme.exe') + bytes(99)
    program = b'MZ' + bytes(range(256)) * 20
    start = len(program) + 44
    chunk = b'' if split else b'zlb\x1a' + packed
    table = b'rDlPtS\xcd\xe6\xd7\x7b\x0b\x2a' + struct.pack('<8I', 1, 0, 0, 0, 0, start + len(chunk), 0 if split else start, 0)
    program = program + table + chunk + b'Inno Setup Setup Data (5.4.2)'.ljust(64, b'\0') + block(first) + block(places)
    return [program] + slices if split else program


def cue(name, tracks):
    """tracks: (kind, minute's 75ths it begins at)"""
    return ('FILE "%s" BINARY\r\n' % name + ''.join(
        '  TRACK %02d %s\r\n    INDEX 01 %02d:%02d:%02d\r\n' % (n + 1, kind, at // 4500, at // 75 % 60, at % 75)
        for n, (kind, at) in enumerate(tracks))).encode()


def tone(seconds, step):
    """What an audio track has: sixteen bits, two channels"""
    return b''.join(struct.pack('<hh', (i * step) % 20000 - 10000, 10000 - (i * step) % 20000)
                    for i in range(588 * 75 * seconds))


class Out:
    def __init__(self, path):
        self.path, self.list = path, []
        os.makedirs(path, exist_ok=True)

    def put(self, name, data):
        path = os.path.join(self.path, name)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, 'wb') as f:
            f.write(data)

    def game(self, name, files):
        """the same files as they are: what an image is held against"""
        for path, data in files.items():
            self.put('as/%s/%s' % (name, path.lower()), data)

    def image(self, name, game, pack):
        self.list.append('%s\t%s\t%s' % (name, game, pack))

    def end(self):
        self.put('list.txt', ('\n'.join(self.list) + '\n').encode())


def zipped(files, how, method=zipfile.ZIP_DEFLATED, extra=True):
    with zipfile.ZipFile(how, 'w', method) as z:
        if extra:
            z.writestr('readme.txt', b'')
        for path, data in files.items():
            z.writestr(path, data)
        z.comment = b'PK\5\6 is not it'


CORES = {
    # a game; another, that is on two discs, and what the second has; what adds
    # to the first; and the first's packs known by what is in them
    'vitaquake3': ('.pk3', 'baseq3', ('pak0', 'pak1'), 'main', ('sp_pak1', 'pak0'), 'missionpack', 'maps/q3dm1.bsp'),
    'boom3': ('.pk4', 'base', ('pak000', 'pak001'), 'q4base', ('pak002', 'pak001'), 'd3xp', 'maps/game/mars_city1.map'),
}


def made_up(out, core):
    ext, game, (first, second), other, (part, need), more, mark = CORES[core]
    rnd = random.Random(3)

    def stuff(size):    # (it packs, and not to nothing)
        return b''.join(bytes([rnd.randrange(256)] * rnd.randrange(1, 9)) for _ in range(size // 5))

    base = {game + '/' + first + ext: stuff(60000), game + '/' + second + ext: stuff(1900000),
            game + '/players/grunt.txt': b'a file of its own\n', game + '/empty.txt': b''}
    add = {more + '/' + first + ext: stuff(30000)}
    out.game('base', base)
    out.game('add', {**add, **base})

    def on_disc(files, top):
        return {top + n.upper(): d for n, d in files.items()}

    # in the open on its disc, with more in its directory than a sector has
    # room for
    lot = {game + '/f%d.txt' % n: b'%d' % n for n in range(90)}
    cd = {**base, **lot}
    out.game('cd', cd)
    disc = {'AUTORUN.INF': b'[autorun]', **on_disc(cd, 'SETUP/DATA/'), 'DOCS/README.TXT': b'text' * 900}
    plain = iso(disc)
    out.put('plain.iso', plain)
    out.put('long.iso', iso({'Setup/Data/' + n: d for n, d in cd.items()}, True))
    out.put('mode1.bin', raw(plain, 1))
    # (its own name for the file is one it had elsewhere)
    out.put('mode1.cue', cue('D:\\Discs\\Some Name.bin', [('MODE1/2352', 0)]))
    out.put('mode 2 (data).bin', raw(plain, 2))
    out.put('mode2.cue', b'\xef\xbb\xbfCATALOG 0000000000000\n' + cue('mode 2 (data).bin', [('MODE2/2352', 0)]))
    out.put('cooked.img', plain)
    out.put('cooked.cue', cue('cooked.img', [('MODE1/2048', 0)]))
    out.put('xa.img', raw(plain, 2336))
    out.put('xa.cue', cue('xa.img', [('MODE2/2336', 0)]))
    out.put('clone.ccd', b'[CloneCD]\nVersion=3\n')
    out.put('clone.img', raw(plain, 1))
    long = len(plain) // SECTOR
    out.put('music.bin', raw(plain, 1) + tone(1, 300) + tone(2, 700))
    out.put('music.cue', cue('music.bin', [('MODE1/2352', 0), ('AUDIO', long), ('AUDIO', long + 75)]))
    for name in ('plain.iso', 'long.iso', 'mode1.bin', 'mode1.cue', 'mode2.cue', 'cooked.cue', 'xa.cue', 'clone.ccd', 'music.cue'):
        out.image(name, 'cd', game)

    # what adds to a game, by itself on a disc and beside the game
    out.put('two.iso', iso({**on_disc(add, ''), **on_disc(base, 'DATA/')}))
    out.image('two.iso', 'base', game)
    out.image('two.iso#' + more, 'add', more)

    # A game that is on several discs: the one that is asked for is any of
    # them, in the ways they are called
    pieces = {other + '/' + part + ext: stuff(200000), other + '/video/a.roq': stuff(3000)}
    rest = {other + '/' + need + ext: stuff(90000), other + '/' + part + ext: b'one that there is already'}
    out.game('set', {**rest, **pieces})
    ones, twos = iso(on_disc(pieces, 'SETUP/DATA/')), iso(on_disc(rest, 'SETUP/DATA/'))
    for a, b in (('set_1.iso', 'set_2.iso'), ('Set (Disc 1) [v1.3].iso', 'Set (Disc 2) [v1.3].iso')):
        out.put(a, ones)
        out.put(b, twos)
        out.image(a, 'set', other)
        out.image(b, 'set', other)
    for n, data in enumerate((ones, twos)):
        for i, volume in enumerate(rar({'x.iso': data}, 90000)):
            out.put('vol_%d_part%d.rar' % (n + 1, i + 1), volume)
        zipped({'x.iso': data}, os.path.join(out.path, 'zip%d.zip' % (n + 1)))
        out.put('seven%d.7z' % (n + 1), sevenzip({'x.iso': data}))
    out.put('sub/last.iso', twos)
    out.put('sub/before.iso', ones)
    out.put('list.m3u', b'#EXTM3U\r\nsub/before.iso\r\n\r\nsub/last.iso\r\n')
    for name in ('vol_1_part1.rar', 'vol_2_part1.rar', 'zip1.zip', 'seven2.7z', 'list.m3u'):
        out.image(name, 'set', other)
    out.put('lone.iso', ones)       # (without the pack it starts with)
    out.image('lone.iso', '-', '-')
    # (a number that is no disc's: there is no first)
    out.put('game3.iso', plain)
    out.put('game2.iso', twos)
    out.image('game3.iso', 'cd', game)

    # In its setup program's cabinet; another by it; and all there are of them
    # (the last file is in several cabinets as well)
    pack = {game + '/' + first + ext: stuff(900000), game + '/' + second + ext: stuff(10240 * 3), game + '/x.txt': b'x'}
    out.game('pack', pack)
    setup = {'SETUP/' + n: d for n, d in cabinet(pack).items()}
    setup.update({'EXTRAS/' + n: d for n, d in cabinet({'lib/eax.dll': b'eax' * 99}).items()})
    cab = iso(setup)
    out.put('cab.bin', raw(cab, 1))
    out.put('cab64.iso', iso({'SETUP/' + n: d for n, d in cabinet(pack, 32768).items()}))
    out.image('cab.bin', 'pack', game)
    out.image('cab64.iso', 'pack', game)
    backslash = {n.replace('/', '\\'): d for n, d in pack.items()}
    turned = dict(reversed(list(backslash.items())))
    for name, how in (('split', {'split': 300000}), ('last', {'split': 300000, 'files': turned}),
                      ('marked', {'lengths': False}), ('alone', {'header': False}), ('six', {'version': 6}),
                      ('sixsplit', {'version': 6, 'split': 300000, 'scramble': True})):
        how = {'files': backslash, **how}
        out.put('cab%s.iso' % name, iso({'SETUP/' + n.upper(): d for n, d in cabinets(**how).items()}))
        out.image('cab%s.iso' % name, 'pack', game)

    # a demo's packs on a disc beside the game's; and packs that are known by
    # what is in them alone
    out.put('demo.iso', iso({'A/DEMO/%s/%s%s' % (game.upper(), first.upper(), ext.upper()): b'demo' * 99, **on_disc(pack, 'FULL/')}))
    out.image('demo.iso', 'pack', game)
    known = io.BytesIO()
    zipped({'a.txt': stuff(9000), mark: stuff(90000)}, known)
    known = {game + '/' + first + ext: known.getvalue(), game + '/' + second + ext: stuff(5000)}
    out.game('known', known)
    out.put('bare.rar', rar({n.split('/')[1]: d for n, d in known.items()}))
    zipped({n.split('/')[1]: d for n, d in known.items()}, os.path.join(out.path, 'bare.zip'), extra=False)
    out.image('bare.rar', 'known', game)
    out.image('bare.zip', 'known', game)

    # Archives: of a game's directory, and of a disc
    there = {'Some Game/' + n: d for n, d in pack.items()}
    zipped(there, os.path.join(out.path, 'dir.zip'))
    zipped(there, os.path.join(out.path, 'stored.zip'), zipfile.ZIP_STORED)
    zipped(base, os.path.join(out.path, 'top.zip'))
    out.put('dir.rar', rar(there))
    out.put('dir.7z', sevenzip(there))
    out.put('setup.exe', inno(pack))
    out.put('setup2.exe', inno(pack, 'lzma2', True))
    out.put('setup0.exe', inno(pack, 'stored', False, 3))
    out.put('parts.exe', inno(pack, 'lzma2', True, 0, None, 100000))
    for name, how, parts in (('sliced', 'lzma', None), ('slices', 'stored', 70000), ('lacking', 'lzma', None)):
        for n, data in enumerate(inno(pack, how, True, 0, 200000, parts)):
            if not (n == 2 and name == 'lacking'):
                out.put('%s-%d.bin' % (name, n) if n else name + '.exe', data)
    for name in ('dir.zip', 'stored.zip', 'dir.rar', 'dir.7z', 'setup.exe', 'setup2.exe', 'setup0.exe', 'sliced.exe', 'slices.exe', 'parts.exe'):
        out.image(name, 'pack', game)
    out.image('top.zip', 'base', game)
    image = {'The Disc.cue': cue('The Disc.bin', [('MODE1/2352', 0)]), 'The Disc.bin': raw(cab, 1)}
    zipped(image, os.path.join(out.path, 'disc.zip'))
    out.put('disc.rar', rar(image))
    out.put('disc.7z', sevenzip({'sub/' + n: d for n, d in image.items()}))
    zipped({'game.iso': cab}, os.path.join(out.path, 'iso.zip'))
    for name in ('disc.zip', 'disc.rar', 'disc.7z', 'iso.zip'):
        out.image(name, 'pack', game)
    for name, size in (('split.part%d.rar', 400000), ('split__part%02d.rar', 90000)):
        for n, data in enumerate(rar(image, size)):
            out.put(name % (n + 1), data)
        out.image(name % 1, 'pack', game)

    # What there is no game in, or not all of
    out.put('none.iso', iso({'GAME/PAK0.PAK': b'PACK' * 9}))
    # (a directory that has itself in it, twenty times)
    ring = bytearray(iso({'A/B.TXT': b'x'}))
    root, = struct.unpack_from('<I', ring, 16 * SECTOR + 156 + 2)
    ways = b''.join(record(name, root, 2048, True) for name in [b'\0', b'\1'] + [bytes([65 + n]) for n in range(20)])
    ring[root * SECTOR:root * SECTOR + len(ways)] = ways
    out.put('ring.iso', bytes(ring))
    out.put('none.cue', cue('nowhere.bin', [('MODE1/2352', 0)]))
    out.put('gone.part1.rar', rar(image, 400000)[0])
    out.put('text.zip', b'this is none')
    out.put('other.exe', b'MZ' + bytes(5000))
    out.put('empty.m3u', b'#EXTM3U\nnowhere.iso\n')
    for name in ('none.iso', 'ring.iso', 'none.cue', 'gone.part1.rar', 'text.zip', 'other.exe', 'lacking.exe', 'empty.m3u'):
        out.image(name, '-', '-')


def main():
    out = Out(sys.argv[1])
    made_up(out, sys.argv[2])
    out.end()


main()
