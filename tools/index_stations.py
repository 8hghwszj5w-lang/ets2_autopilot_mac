#!/usr/bin/env python3
"""Build a local RoutePilot index from the player's unmodified ETS2 base map.

Read-only HashFS v2, sectors 907 and prefab descriptors 25. Unknown layouts,
incomplete junctions and inaccessible stops are skipped, not extrapolated.
"""
import argparse
import collections
import math
from pathlib import Path
import re
import struct
import tempfile
import zlib

SUPPORT = Path.home() / 'Library/Application Support'
GAME = SUPPORT / 'Steam/steamapps/common/Euro Truck Simulator 2'
OUTPUT = SUPPORT / 'ETS2RoutePilot/map.rps'
TOLL, FUEL, REST = 2, 3, 4


def token(text):
    alphabet = '\0' + '0123456789abcdefghijklmnopqrstuvwxyz_'
    return sum(alphabet.index(c) * 38**i for i, c in enumerate(text))


# Legacy CityHash64, limited to the path lengths used here.
# Copyright (c) 2011 Google, Inc.
# Permission is hereby granted, free of charge, to any person obtaining a copy
# of this software and associated documentation files (the "Software"), to deal
# in the Software without restriction, including without limitation the rights
# to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
# copies of the Software, and to permit persons to whom the Software is
# furnished to do so, subject to the following conditions:
# The above copyright notice and this permission notice shall be included in
# all copies or substantial portions of the Software.
# THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
# IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
# FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
# AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
# LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
# OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
# SOFTWARE.
def path_hash(name):
    data = name.encode('ascii')
    n, mask = len(data), (1 << 64) - 1
    k0, k2 = 0xc3a5c85c97cb3127, 0x9ae16a3b2f90404f

    def rotate(x, bits):
        x &= mask
        return (x >> bits) | ((x << (64 - bits)) & mask)

    def mix(x):
        x &= mask
        return x ^ (x >> 47)

    def fold(start, seed):
        a, b, c, d = struct.unpack_from('<4Q', data, start)
        a += seed
        b += a
        c += b
        return c + d, rotate(a + d, 52) + rotate(a, 37) + rotate(b, 7) + rotate(c, 31)

    if not 32 < n <= 64:
        return None
    x, y = fold(0, (n + u64(data, n - 16)) * k0)
    v, w = fold(n - 32, u64(data, 16))
    return mix(mix((x + w) * k2 + (v + y) * k0) * k0 + y) * k2 & mask


def u32(b, p):
    return struct.unpack_from('<I', b, p)[0]


def u64(b, p):
    return struct.unpack_from('<Q', b, p)[0]


def inflate(b, limit):
    stream = zlib.decompressobj()
    result = stream.decompress(b, limit + 1)
    if len(result) > limit or not stream.eof:
        raise ValueError('invalid compressed entry')
    return result


def entries(archive, wanted=None):
    with archive.open('rb') as f:
        header = struct.unpack('<4sHH4s4I3QB', f.read(53))
        if header[:4] != (b'SCS#', 2, 0, b'CITY') or max(header[4:8]) > 32 << 20:
            raise ValueError('unsupported archive: ' + archive.name)
        f.seek(header[8]); table = inflate(f.read(header[5]), 32 << 20)
        f.seek(header[9]); meta = inflate(f.read(header[7]), 32 << 20)
        blocks = []
        for key, index, count, flags in struct.iter_unpack('<QIHH', table):
            if count != 1 or flags & 1 or (wanted is not None and key not in wanted):
                continue
            ref = u32(meta, 4 * index)
            if ref >> 24 != 128:
                continue
            tag, _, _, pos = struct.unpack_from('<4I', meta, 4 * (ref & 0xffffff))
            if tag >> 28 in (0, 1) and (tag & 0xfffffff) < 8 << 20:
                blocks.append((16 * pos, tag, key))
        for offset, tag, key in sorted(blocks):
            f.seek(offset)
            data = f.read(tag & 0xfffffff)
            yield key, inflate(data, 16 << 20) if tag >> 28 else data


def prefabs(game):
    names = {}
    for _, data in entries(game / 'def.scs'):
        if b'prefab_model' not in data:
            continue
        for code, path in re.findall(rb'prefab_model\s*:\s*\w+\.([a-z0-9_]+)\s*\{[^{}]*?prefab_desc\s*:\s*"/?([^"\n]+\.ppd)"', data):
            if re.search(rb'/(?:tollgate|gas_station|gas_small_road|gas_small|gas_big|fork_temp)/', path):
                names[token(code.decode())] = path.decode()
    keys = {path_hash(p): p for p in names.values()}
    blobs = {keys[k]: v for k, v in entries(game / 'base.scs', keys) if len(v) >= 96 and u32(v, 0) == 25}
    return {k: (p, blobs[p]) for k, p in names.items() if p in blobs}


def node(b, uid, owner):
    # A UID can occur many times as a reference; require a complete node with
    # a reciprocal owner link, not just a matching run of bytes.
    key = struct.pack('<Q', uid)
    end = len(b)
    while True:
        at = b.rfind(key, 0, end)
        if at < 0 or not uid:
            raise ValueError('missing node')
        end = at
        if at + 56 > len(b):
            continue
        x, y, z, w, i, j, k, a, c = struct.unpack_from('<3i4f2Q', b, at + 8)
        if owner in (a, c) and abs(w*w + i*i + j*j + k*k - 1) < .01:
            return complex(x, z) / 256, y / 256, c if a == owner else a


def xz(b, pos):
    return complex(*struct.unpack_from('<f4xf', b, pos))


def direction(b, pos):
    w, _, y, _ = struct.unpack_from('<4f', b, pos)
    return -1j * complex(w, -y)**2


def cubic(a, b, start, end):
    length = abs(b - a)
    if not .01 < length < 500:
        raise ValueError('invalid lane')
    steps = max(2, math.ceil(length))
    for i in range(steps + 1):
        t = i / steps
        yield a + (b - a) * t*t*(3 - 2*t) + length*t*(1-t)*((1-t)*start - t*end)


class Prefab:
    def __init__(self, sector, pos, models):
        self.name, data = models[u64(sector, pos + 57)]
        self.data = data
        uid = u64(sector, pos + 4)
        at = pos + 77 + 8*u32(sector, pos + 73)
        count = u32(sector, at)
        if not 2 <= count <= 8 or count != u32(data, 4) or u32(data, 48) != 96:
            raise ValueError('unknown layout')
        self.ids = struct.unpack_from(f'<{count}Q', sector, at + 4)
        at += 4 + 8 * count
        if struct.unpack_from('<H', sector, at + 12 + 8*u32(sector, at))[0] != 0:
            raise ValueError('unsupported pivot')
        world = [node(sector, n, uid) for n in self.ids]
        self.links = [v[2] for v in world]
        anchors = [xz(data, 112 + 104*i) for i in range(count)]
        origin = world[0][0]
        rot = (world[1][0] - origin) / (anchors[1] - anchors[0])
        if not .98 < abs(rot) < 1.02:
            raise ValueError('scale mismatch')
        self.project = lambda p: origin + (p - anchors[0]) * rot / abs(rot)
        if any(abs(self.project(p) - w[0]) > 1.2 for p, w in zip(anchors, world)):
            raise ValueError('anchor mismatch')
        self.y = sum(v[1] for v in world) / count
        if any(abs(self.y - v[1]) > 1.4 for v in world):
            raise ValueError('steep site')
        self.curves = []
        if not 0 < u32(data, 8) <= 512:
            raise ValueError('no lanes')
        for i in range(u32(data, 8)):
            q = u32(data, 52) + 132*i
            points = [self.project(p) for p in cubic(xz(data, q+16), xz(data, q+28),
                                                      direction(data, q+40), direction(data, q+56))]
            following = [n for n in struct.unpack_from('<4i', data, q+76) if 0 <= n < u32(data, 8)]
            self.curves.append((points, following, u32(data, q+116)))

    def lanes(self, start=None, end=None):
        data = self.data
        def ports(i, offset):
            return [p for p in struct.unpack_from('<8i', data, 96 + 104*i + offset) if 0 <= p < len(self.curves)]
        todo = [(i, [a]) for i in range(len(self.ids)) if start is None or start == i for a in ports(i, 40)]
        for _ in range(4096):
            if not todo:
                break
            i, route = todo.pop()
            pts, following, _ = self.curves[route[-1]]
            for j in range(len(self.ids)):
                if i != j and (end is None or j == end) and route[-1] in ports(j, 72):
                    yield i, j, route, [p for k in route for p in self.curves[k][0]]
            if len(route) < 48:
                todo.extend((i, route + [k]) for k in following if k not in route and abs(pts[-1] - self.curves[k][0][0]) < .5)


def ramps(b, models, site, entry):
    # A highway pump's first point is *off* the highway. Follow the adjoining
    # short road, split/merge and taper by UID all the way to a through lane.
    def get(uid, kind):
        pos = b.find(struct.pack('<IQ', kind, uid))
        if pos < 0:
            raise ValueError('missing connection')
        return pos
    index = 0 if entry else 1
    road = site.links[index]
    a, c = struct.unpack_from('<2Q', b, get(road, 3) + 249)
    if site.ids[index] not in (a, c):
        raise ValueError('missing road')
    fork_id = c if site.ids[index] == a else a
    fork = Prefab(b, get(node(b, fork_id, road)[2], 4), models)
    port = fork.ids.index(fork_id)
    i, j, _, lane = next(fork.lanes(end=port) if entry else fork.lanes(start=port))
    k = i if entry else j
    taper = Prefab(b, get(fork.links[k], 4), models)
    if 'exit_joint' not in fork.name or 'exit_' not in taper.name or abs(site.y - taper.y) > 1.7:
        raise ValueError('unsupported junction')
    port = taper.ids.index(fork.ids[k])
    for _, _, _, strip in (taper.lanes(end=port) if entry else taper.lanes(start=port)):
        if abs(strip[-1] - lane[0] if entry else strip[0] - lane[-1]) < .6:
            return strip + lane if entry else lane + strip
    raise ValueError('disconnected ramp')


def connect(a, b):
    if abs(a[-1] - b[0]) > 75:
        raise ValueError('long link')
    def unit(x):
        return x / abs(x)
    return a + list(cubic(a[-1], b[0], unit(a[-1]-a[-2]), unit(b[1]-b[0]))) + b


def parking(site, path):
    data = site.data
    areas = collections.defaultdict(list)
    for i in range(u32(data, 36)):
        q = u32(data, 84) + 48*i
        if u64(data, q+4) == token('hud_parking'):
            areas[u32(data, q)].append(site.project(xz(data, q+28)))
    best, spot = .7, None
    for corners in areas.values():
        if len(corners) != 4:
            continue
        centre = sum(corners) / 4
        corners.sort(key=lambda p: math.atan2((p-centre).imag, (p-centre).real))
        edges = [(a, (b-a)/abs(b-a)) for a, b in zip(corners, corners[1:]+corners[:1])]
        for p in path[20:-20]:
            clearance = min(((p-a) / unit).imag for a, unit in edges)
            if clearance > best:
                best, spot = clearance, p
    return spot


def sites(b, models):
    for match in re.finditer(b'\x04\x00\x00\x00', b):
        pos = match.start()
        if pos + 90 > len(b):
            continue
        model = models.get(u64(b, pos+57))
        if not model or '/fork_temp/' in model[0]:
            continue
        try:
            site = Prefab(b, pos, models)
            data = site.data
            signals = {}
            for i in range(u32(data, 16)):
                q = u32(data, 60) + 84*i
                signals.setdefault(u32(data, q+32), []).append((u64(data, q+56), site.project(xz(data, q))))
            pumps = [site.project(xz(data, q)) for q in (u32(data, 64) + 36*i for i in range(u32(data, 20)))
                     if u32(data, q+28) == 3]
            candidates = {}
            for start, end, lane, path in site.lanes():
                for k in lane:
                    pts, _, signal = site.curves[k]
                    devices = signals.get(signal, [])
                    if len(devices) != 1:
                        continue
                    profile, pole = devices[0]
                    if profile == token('gas_truck') and pumps:
                        aim = min(pumps, key=lambda p: abs(pts[0]-p))
                        if min(abs(p-aim) for p in path) > 1.6:
                            continue
                        kind = FUEL
                    elif profile == token('ab_toll') and abs(pole-pts[0]) < 13:
                        direction = (pts[-1] - pts[0]) / abs(pts[-1] - pts[0])
                        aim = pole - direction*5.5
                        kind = TOLL
                    else:
                        continue
                    # Pick the least lateral diversion within each approach lane.
                    score = abs(aim-path[0]) + abs(aim-path[-1])
                    if lane[0] not in candidates or score < candidates[lane[0]][0]:
                        candidates[lane[0]] = score, path, aim, kind
            for _, path, aim, kind in candidates.values():
                stops = [(aim, kind)]
                if kind == FUEL:
                    spot = parking(site, path)
                    if spot is not None and abs(spot - aim) > 14:
                        stops.append((spot, REST))
                    if 'gas_hw_small' in site.name:
                        path = connect(connect(ramps(b, models, site, True), path), ramps(b, models, site, False))
                    elif '/gas_small' not in site.name and '/gas_big/' not in site.name:
                        continue
                result = sample(path, site.y, stops)
                if result:
                    yield result
        except (ValueError, KeyError, StopIteration, ZeroDivisionError, struct.error):
            continue  # Never join disconnected sectors by proximity alone.


def sample(path, height, stops):
    points = [path[0]]
    for p in path[1:]:
        if abs(p - points[-1]) >= 2.05:
            if not abs(p - points[-1]) <= 4:
                return None
            points.append(p)
    if not 24 <= len(points) <= 1500 or not abs(height) < 3000:
        return None
    for a, b, c in zip(points, points[1:], points[2:]):
        bend = (c-b)/(b-a)
        if not bend.real > .85*abs(bend):
            return None
    markers = sorted((min(range(len(points)), key=lambda i: abs(points[i]-p)), kind) for p, kind in stops)
    if markers[0][0] < 10 or markers[-1][0]+10 >= len(points):
        return None
    if any(b[0] < a[0]+4 for a, b in zip(markers, markers[1:])):
        return None
    return [(p.real, height, p.imag, 5.) for p in points], markers


def encode(routes):
    body = bytearray(struct.pack('<I', len(routes)))
    for points, markers in routes:
        body.extend(struct.pack('<II', len(points), len(markers)))
        for mark in markers:
            body.extend(struct.pack('<II', *mark))
        for point in points:
            body.extend(struct.pack('<4d', *point))
    if len(routes) > 2048 or len(body) + 8 > 16 << 20:
        raise ValueError('index too large')
    return b'RPS1' + struct.pack('<I', zlib.crc32(body)) + body


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--game', type=Path, default=GAME)
    parser.add_argument('--out', type=Path, default=OUTPUT)
    args = parser.parse_args()
    if args.out.suffix != '.rps' or args.out.name == 'learned.rps':
        parser.error('输出须为独立的 .rps 文件，不得覆盖示范库。')
    models = prefabs(args.game)
    routes = []
    for _, data in entries(args.game / 'base_map.scs'):
        if len(data) >= 24 and u32(data, 0) == 907 and u64(data, 4) == token('euro2'):
            routes.extend(sites(data, models))
    if not routes:
        parser.error('未找到受支持的站点，旧索引未改动。请检查游戏版本。')
    result = encode(routes)
    args.out.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.NamedTemporaryFile(dir=args.out.parent, delete=False) as tmp:
        tmp.write(result)
    Path(tmp.name).replace(args.out)
    counts = collections.Counter(k for _, stops in routes for _, k in stops)
    print(f'候选路径 {len(routes)} 条：收费 {counts[TOLL]}，加油 {counts[FUEL]}，休息 {counts[REST]}。同站不同车道分别计数。')
    print(args.out)


if __name__ == '__main__':
    try:
        main()
    except (OSError, ValueError, struct.error, zlib.error) as exc:
        raise SystemExit(f'生成失败：{exc}')
