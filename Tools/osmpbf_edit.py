"""Writes a copy of an OpenStreetMap .osm.pbf with road points moved and road widths set (the measured map, Tools/road_measured_map.py).

    python Tools/osmpbf_edit.py in.osm.pbf measured.json out.osm.pbf

measured.json: {"nodes": {id: [lat, lon]}, "widths": {way id: m}}. Everything else in the file is carried over byte for byte: only
the blocks holding a moved node or a measured way are re-packed (dense nodes' coordinates; a way's `width` tag, and
`width:source=lidar` so a measured width can be told from a mapper's).
"""
import json
import struct
import sys
import zlib

from osmpbf import fields, packed, zz


def enc_varint(v):
    v &= (1 << 64) - 1
    out = bytearray()
    while True:
        b = v & 0x7F
        v >>= 7
        if v:
            out.append(b | 0x80)
        else:
            out.append(b)
            return bytes(out)


def enc_zz(v):
    return enc_varint((v << 1) ^ (v >> 63))


def field(num, wire, value):
    if wire == 0:
        return enc_varint(num << 3) + enc_varint(value)
    if wire == 2:
        return enc_varint(num << 3 | 2) + enc_varint(len(value)) + value
    return enc_varint(num << 3 | wire) + value


def signed(v):
    return v - (1 << 64) if v >> 63 else v


def edit_block(raw, nodes, widths, count):
    parts = list(fields(raw))
    strs, gran, la, lo = [], 100, 0, 0
    for f, w, v in parts:
        if f == 1:
            strs = [x for _, _, x in fields(v)]
        elif f == 17:
            gran = v
        elif f == 19:
            la = signed(v)
        elif f == 20:
            lo = signed(v)
    index = {s: i for i, s in enumerate(strs)}
    added = []

    def string(s):
        if s not in index:
            index[s] = len(strs) + len(added)
            added.append(s)
        return index[s]

    changed = False
    out = []
    for f, w, v in parts:
        if f != 2:
            out.append((f, w, v))
            continue
        group = []
        for gf, gw, gv in fields(v):
            if gf == 2:  # dense nodes
                dense = list(fields(gv))
                ids = lats = lons = None
                for df, dw, dv in dense:
                    if df == 1:
                        ids = packed(dv)
                    elif df == 8:
                        lats = packed(dv)
                    elif df == 9:
                        lons = packed(dv)
                a = b = c = 0
                abs_lat, abs_lon, hit = [], [], False
                for x, y, z in zip(ids, lats, lons):
                    a += zz(x)
                    b += zz(y)
                    c += zz(z)
                    to = nodes.get(a)
                    if to is not None:
                        hit = True
                        count["nodes"] += 1
                        abs_lat.append(int(round((to[0] * 1e9 - la) / gran)))
                        abs_lon.append(int(round((to[1] * 1e9 - lo) / gran)))
                    else:
                        abs_lat.append(b)
                        abs_lon.append(c)
                if hit:
                    changed = True

                    def delta(vals):
                        prev, buf = 0, bytearray()
                        for val in vals:
                            buf += enc_zz(val - prev)
                            prev = val
                        return bytes(buf)

                    gv = b"".join(field(df, dw, delta(abs_lat) if df == 8 else delta(abs_lon) if df == 9 else dv) for df, dw, dv in dense)
            elif gf == 3:  # a way
                way = list(fields(gv))
                wid = next((wv for wf, _, wv in way if wf == 1), None)
                if wid in widths:
                    changed = True
                    count["ways"] += 1
                    keys = next((packed(wv) for wf, _, wv in way if wf == 2), [])
                    vals = next((packed(wv) for wf, _, wv in way if wf == 3), [])
                    tags = [(k, x) for k, x in zip(keys, vals) if strs[k] not in (b"width", b"width:source")]
                    tags.append((string(b"width"), string(("%.1f" % widths[wid]).encode())))
                    tags.append((string(b"width:source"), string(b"lidar")))
                    kb = b"".join(enc_varint(k) for k, _ in tags)
                    vb = b"".join(enc_varint(x) for _, x in tags)
                    rest = [(wf, ww, wv) for wf, ww, wv in way if wf not in (2, 3)]
                    # (field order: id, keys, vals, then the rest as they were)
                    gv = b"".join(field(*p) for p in rest if p[0] == 1) + field(2, 2, kb) + field(3, 2, vb) + \
                        b"".join(field(*p) for p in rest if p[0] != 1)
            group.append(field(gf, gw, gv))
        out.append((2, 2, b"".join(group)))
    if not changed:
        return None
    if added:
        table = b"".join(field(1, 2, s) for s in strs + added)
        out = [(f, w, table) if f == 1 else (f, w, v) for f, w, v in out]
    return b"".join(field(f, w, v) for f, w, v in out)


def main(argv):
    src, measured, dst = argv
    m = json.load(open(measured))
    nodes = {int(k): v for k, v in m["nodes"].items()}
    widths = {int(k): v for k, v in m["widths"].items()}
    d = open(src, "rb").read()
    out = bytearray()
    count = {"nodes": 0, "ways": 0}
    i = 0
    while i < len(d):
        hl = struct.unpack(">I", d[i:i + 4])[0]
        header = d[i + 4:i + 4 + hl]
        typ, dsz = None, 0
        for f, w, v in fields(header):
            if f == 1:
                typ = v
            if f == 3:
                dsz = v
        blob = d[i + 4 + hl:i + 4 + hl + dsz]
        new = None
        if typ == b"OSMData":
            raw = None
            for f, w, v in fields(blob):
                if f == 3:
                    raw = zlib.decompress(v)
                if f == 1:
                    raw = v
            edited = edit_block(raw, nodes, widths, count)
            if edited is not None:
                new = field(2, 0, len(edited)) + field(3, 2, zlib.compress(edited, 6))
        if new is None:
            out += d[i:i + 4 + hl + dsz]
        else:
            head = b"".join(field(f, w, len(new) if f == 3 else v) for f, w, v in fields(header))
            out += struct.pack(">I", len(head)) + head + new
        i += 4 + hl + dsz
    open(dst, "wb").write(out)
    print(f"moved {count['nodes']} of {len(nodes)} points, set {count['ways']} of {len(widths)} widths -> {dst}")


if __name__ == "__main__":
    main(sys.argv[1:])
