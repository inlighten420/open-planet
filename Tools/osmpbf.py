"""A small reader for OpenStreetMap .osm.pbf files (dense nodes and ways only; no relations), no libraries needed.

    import osmpbf
    nodes, ways = osmpbf.read("monaco.osm.pbf")      # nodes: id -> (lat, lon); ways: id -> (tags, [node ids])
"""

import sys, zlib, struct, math
def varint(b, i):
    r = 0; s = 0
    while True:
        c = b[i]; i += 1; r |= (c & 0x7f) << s; s += 7
        if not c & 0x80: return r, i
def fields(b):
    i = 0; n = len(b)
    while i < n:
        k, i = varint(b, i); f, w = k >> 3, k & 7
        if w == 0: v, i = varint(b, i)
        elif w == 2:
            l, i = varint(b, i); v = b[i:i+l]; i += l
        elif w == 1: v = b[i:i+8]; i += 8
        elif w == 5: v = b[i:i+4]; i += 4
        yield f, w, v
def packed(b):
    i = 0; out = []
    while i < len(b):
        v, i = varint(b, i); out.append(v)
    return out
def zz(v): return (v >> 1) ^ -(v & 1)
def read(path):
    d = open(path, 'rb').read(); i = 0
    nodes = {}; ways = {}
    while i < len(d):
        hl = struct.unpack('>I', d[i:i+4])[0]; i += 4
        typ = None; dsz = 0
        for f, w, v in fields(d[i:i+hl]):
            if f == 1: typ = v
            if f == 3: dsz = v
        i += hl; blob = d[i:i+dsz]; i += dsz
        if typ != b'OSMData': continue
        raw = None
        for f, w, v in fields(blob):
            if f == 3: raw = zlib.decompress(v)
            if f == 1: raw = v
        strs = []; groups = []; gran = 100; lo = 0; la = 0
        for f, w, v in fields(raw):
            if f == 1: strs = [x for ff, ww, x in fields(v)]
            if f == 2: groups.append(v)
            if f == 17: gran = v
            if f == 19: la = zz(v)
            if f == 20: lo = zz(v)
        for g in groups:
            for f, w, v in fields(g):
                if f == 2:
                    ids = lats = lons = None
                    for ff, ww, vv in fields(v):
                        if ff == 1: ids = packed(vv)
                        if ff == 8: lats = packed(vv)
                        if ff == 9: lons = packed(vv)
                    a = b = c = 0
                    for x, y, z in zip(ids, lats, lons):
                        a += zz(x); b += zz(y); c += zz(z)
                        nodes[a] = ((la + gran * b) * 1e-9, (lo + gran * c) * 1e-9)
                elif f == 3:
                    wid = 0; keys = vals = refs = []
                    for ff, ww, vv in fields(v):
                        if ff == 1: wid = vv
                        if ff == 2: keys = packed(vv)
                        if ff == 3: vals = packed(vv)
                        if ff == 8: refs = packed(vv)
                    r = []; a = 0
                    for x in refs: a += zz(x); r.append(a)
                    ways[wid] = ({strs[k].decode(): strs[v2].decode() for k, v2 in zip(keys, vals)}, r)
    return nodes, ways
