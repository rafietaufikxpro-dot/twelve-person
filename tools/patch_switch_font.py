#!/usr/bin/env python3
"""
Patch ARLRDBD.TTF with vector Nintendo Switch controller button glyphs
for PUA codepoints used in 1-2-Switch (U+E0AA..E0AD, E0B5..E0B6, E0C0, E0E8..E0EA)
and write deps/ARLRDBD_nx.ttf.
"""
import math
import os
import struct

SRC_TTF = "C:/Windows/Fonts/ARLRDBD.TTF"
DST_TTF = "d:/Games/onetwoswitch-recomp/deps/ARLRDBD_nx.ttf"


def ensure_cw(pts, cw=True):
    area = sum(
        (pts[(i + 1) % len(pts)][0] - pts[i][0])
        * (pts[(i + 1) % len(pts)][1] + pts[i][1])
        for i in range(len(pts))
    )
    is_cw = area > 0
    return list(pts) if (is_cw == cw) else list(reversed(pts))


def circle_poly(cx, cy, r, cw=True, n=14):
    pts = []
    for i in range(n):
        ang = 2.0 * math.pi * i / n
        x = int(round(cx + r * math.sin(ang)))
        y = int(round(cy + r * math.cos(ang)))
        pts.append((x, y))
    return ensure_cw(pts, cw=cw)


def rect_poly(x0, y0, x1, y1, cw=True):
    pts = [(x0, y0), (x0, y1), (x1, y1), (x1, y0)]
    return ensure_cw(pts, cw=cw)


def diamond_contours(solid_idx):
    """4 circles in a diamond: 0=Top(X), 1=Right(A), 2=Bottom(B), 3=Left(Y), -1=All solid."""
    cx, cy = 1024, 740
    d = 490
    r_out, r_in = 250, 135
    centers = [
        (cx, cy + d),  # 0: Top
        (cx + d, cy),  # 1: Right
        (cx, cy - d),  # 2: Bottom
        (cx - d, cy),  # 3: Left
    ]
    contours = []
    for idx, (bx, by) in enumerate(centers):
        contours.append(circle_poly(bx, by, r_out, cw=True, n=14))
        if solid_idx != -1 and idx != solid_idx:
            contours.append(circle_poly(bx, by, r_in, cw=False, n=12))
    return contours


def stick_contours():
    """U+E0C0 Select / Control Stick: outer ring + solid center cap + short stem."""
    cx, cy = 1024, 800
    contours = [
        circle_poly(cx, cy, 650, cw=True, n=20),
        circle_poly(cx, cy, 515, cw=False, n=18),
        circle_poly(cx, cy, 355, cw=True, n=16),
        rect_poly(cx - 125, 20, cx + 125, 220, cw=True),
    ]
    return contours


def plus_contours():
    cx, cy = 1024, 740
    arm, thick = 340, 105
    cross = [
        (cx - thick, cy + arm),
        (cx + thick, cy + arm),
        (cx + thick, cy + thick),
        (cx + arm, cy + thick),
        (cx + arm, cy - thick),
        (cx + thick, cy - thick),
        (cx + thick, cy - arm),
        (cx - thick, cy - arm),
        (cx - thick, cy - thick),
        (cx - arm, cy - thick),
        (cx - arm, cy + thick),
        (cx - thick, cy + thick),
    ]
    return [
        circle_poly(cx, cy, 660, cw=True, n=20),
        circle_poly(cx, cy, 525, cw=False, n=18),
        ensure_cw(cross, cw=True),
    ]


def minus_contours():
    cx, cy = 1024, 740
    return [
        circle_poly(cx, cy, 660, cw=True, n=20),
        circle_poly(cx, cy, 525, cw=False, n=18),
        rect_poly(cx - 340, cy - 105, cx + 340, cy + 105, cw=True),
    ]


def pill_contours():
    """Rounded shoulder pill for SL/SR."""
    x0, x1, y0, y1 = 180, 1868, 220, 1260
    r = 260
    pts_out = [
        (x0 + r, y1), (x1 - r, y1), (x1 - r // 3, y1 - r // 3),
        (x1, y1 - r), (x1, y0 + r), (x1 - r // 3, y0 + r // 3),
        (x1 - r, y0), (x0 + r, y0), (x0 + r // 3, y0 + r // 3),
        (x0, y0 + r), (x0, y1 - r), (x0 + r // 3, y1 - r // 3),
    ]
    t = 120
    pts_in = [
        (x0 + r, y1 - t), (x1 - r, y1 - t), (x1 - t, y1 - r),
        (x1 - t, y0 + r), (x1 - r, y0 + t), (x0 + r, y0 + t),
        (x0 + t, y0 + r), (x0 + t, y1 - r),
    ]
    return [ensure_cw(pts_out, cw=True), ensure_cw(pts_in, cw=False)]


def encode_simple_glyph(contours):
    all_pts = [p for c in contours for p in c]
    xs = [p[0] for p in all_pts]
    ys = [p[1] for p in all_pts]
    x_min, x_max = min(xs), max(xs)
    y_min, y_max = min(ys), max(ys)

    out = bytearray()
    out += struct.pack(">5h", len(contours), x_min, y_min, x_max, y_max)
    end_pt = -1
    for c in contours:
        end_pt += len(c)
        out += struct.pack(">H", end_pt)
    out += struct.pack(">H", 0)  # instructionLength = 0

    npts = len(all_pts)
    out += b"\x01" * npts  # all points on-curve, 16-bit delta coords

    px = 0
    for x in xs:
        out += struct.pack(">h", x - px)
        px = x
    py = 0
    for y in ys:
        out += struct.pack(">h", y - py)
        py = y

    while len(out) % 4 != 0:
        out += b"\x00"
    return bytes(out), x_min


def ttf_checksum(data):
    padded = data + b"\x00" * ((4 - len(data) % 4) % 4)
    total = 0
    for i in range(0, len(padded), 4):
        total = (total + struct.unpack_from(">I", padded, i)[0]) & 0xFFFFFFFF
    return total


def parse_cmap_pid3(cmap_data):
    ver, nsub = struct.unpack_from(">HH", cmap_data, 0)
    mac_sub = None
    mapping = {}
    for i in range(nsub):
        pid, eid, soff = struct.unpack_from(">HHI", cmap_data, 4 + i * 8)
        if pid == 1 and eid == 0 and struct.unpack_from(">H", cmap_data, soff)[0] == 0:
            mac_sub = cmap_data[soff : soff + 262]
        elif pid == 3 and eid == 1:
            fmt = struct.unpack_from(">H", cmap_data, soff)[0]
            assert fmt == 4, f"unexpected cmap pid3 fmt={fmt}"
            seg_cnt = struct.unpack_from(">H", cmap_data, soff + 6)[0] // 2
            ends = struct.unpack_from(f">{seg_cnt}H", cmap_data, soff + 14)
            starts = struct.unpack_from(f">{seg_cnt}H", cmap_data, soff + 16 + 2 * seg_cnt)
            deltas = struct.unpack_from(f">{seg_cnt}h", cmap_data, soff + 16 + 4 * seg_cnt)
            roffs = struct.unpack_from(f">{seg_cnt}H", cmap_data, soff + 16 + 6 * seg_cnt)
            roff_base = soff + 16 + 6 * seg_cnt
            for j in range(seg_cnt):
                sc, ec, dl, ro = starts[j], ends[j], deltas[j], roffs[j]
                if sc == 0xFFFF and ec == 0xFFFF:
                    continue
                for cp in range(sc, ec + 1):
                    if ro == 0:
                        gid = (cp + dl) & 0xFFFF
                    else:
                        addr = roff_base + 2 * j + ro + 2 * (cp - sc)
                        val = struct.unpack_from(">H", cmap_data, addr)[0]
                        gid = ((val + dl) & 0xFFFF) if val != 0 else 0
                    if gid != 0:
                        mapping[cp] = gid
    return mac_sub, mapping


def build_cmap_fmt4(mapping):
    items = sorted((cp, gid) for cp, gid in mapping.items() if 0 <= cp < 0xFFFF)
    segs = []
    for cp, gid in items:
        if segs and cp == segs[-1][1] + 1 and ((gid - cp) & 0xFFFF) == segs[-1][2]:
            segs[-1][1] = cp
        else:
            segs.append([cp, cp, (gid - cp) & 0xFFFF])
    segs.append([0xFFFF, 0xFFFF, 1])

    seg_cnt = len(segs)
    seg_cnt_x2 = seg_cnt * 2
    max_p2 = 1
    entry_sel = 0
    while max_p2 * 2 <= seg_cnt:
        max_p2 *= 2
        entry_sel += 1
    search_range = max_p2 * 2
    range_shift = seg_cnt_x2 - search_range

    sub_len = 16 + 8 * seg_cnt
    sub = bytearray()
    sub += struct.pack(">7H", 4, sub_len, 0, seg_cnt_x2, search_range, entry_sel, range_shift)
    for _, ec, _ in segs:
        sub += struct.pack(">H", ec)
    sub += struct.pack(">H", 0)
    for sc, _, _ in segs:
        sub += struct.pack(">H", sc)
    for _, _, dl in segs:
        sub += struct.pack(">H", dl)
    for _ in segs:
        sub += struct.pack(">H", 0)
    return bytes(sub)


def main():
    raw = open(SRC_TTF, "rb").read()
    sfnt, ntables = struct.unpack_from(">IH", raw, 0)
    tables = {}
    for i in range(ntables):
        tag, _, off, length = struct.unpack_from(">4s3I", raw, 12 + i * 16)
        name = tag.decode("latin1")
        if name == "DSIG":
            continue
        tables[name] = bytearray(raw[off : off + length])

    head = tables["head"]
    old_loc_fmt = struct.unpack_from(">h", head, 50)[0]
    maxp = tables["maxp"]
    num_glyphs, max_pts, max_cont = struct.unpack_from(">3H", maxp, 4)
    hhea = tables["hhea"]
    num_hmetrics = struct.unpack_from(">H", hhea, 34)[0]

    # Decode existing glyf entries by loca
    old_loca = tables["loca"]
    old_glyf = bytes(tables["glyf"])
    glyph_blobs = []
    for gid in range(num_glyphs):
        if old_loc_fmt == 0:
            o0, o1 = struct.unpack_from(">2H", old_loca, gid * 2)
            o0 *= 2
            o1 *= 2
        else:
            o0, o1 = struct.unpack_from(">2I", old_loca, gid * 4)
        blob = old_glyf[o0:o1]
        if len(blob) % 4 != 0:
            blob += b"\x00" * (4 - len(blob) % 4)
        glyph_blobs.append(blob)

    extra_glyphs = [
        (0xE0C0, 2048, stick_contours()),
        (0xE0AB, 2048, diamond_contours(1)),
        (0xE0AC, 2048, diamond_contours(2)),
        (0xE0AA, 2048, diamond_contours(0)),
        (0xE0AD, 2048, diamond_contours(3)),
        (0xE0EA, 2048, diamond_contours(-1)),
        (0xE0B5, 2048, plus_contours()),
        (0xE0B6, 2048, minus_contours()),
        (0xE0E8, 2048, pill_contours()),
        (0xE0E9, 2048, pill_contours()),
    ]

    mac_sub, mapping = parse_cmap_pid3(bytes(tables["cmap"]))
    hmtx = tables["hmtx"]
    # Keep existing full hMetrics + add trailing lsb if num_hmetrics < num_glyphs
    assert num_hmetrics == num_glyphs, f"expected numHMetrics==numGlyphs ({num_hmetrics}!={num_glyphs})"

    for cp, adv, contours in extra_glyphs:
        blob, x_min = encode_simple_glyph(contours)
        gid = len(glyph_blobs)
        glyph_blobs.append(blob)
        hmtx += struct.pack(">Hh", adv, x_min)
        mapping[cp] = gid
        pts = sum(len(c) for c in contours)
        if pts > max_pts:
            max_pts = pts
        if len(contours) > max_cont:
            max_cont = len(contours)

    new_num_glyphs = len(glyph_blobs)

    # Rebuild glyf & long loca (indexToLocFormat = 1)
    new_glyf = bytearray()
    new_loca = bytearray()
    for blob in glyph_blobs:
        new_loca += struct.pack(">I", len(new_glyf))
        new_glyf += blob
    new_loca += struct.pack(">I", len(new_glyf))

    tables["glyf"] = new_glyf
    tables["loca"] = new_loca
    tables["hmtx"] = hmtx

    struct.pack_into(">I", head, 8, 0)  # zero checkSumAdjustment
    struct.pack_into(">h", head, 50, 1)  # long loca format
    struct.pack_into(">3H", maxp, 4, new_num_glyphs, max_pts, max_cont)
    struct.pack_into(">H", hhea, 34, new_num_glyphs)

    # Upgrade post to format 3.0 (no glyph name table needed)
    post3 = bytearray(tables["post"][:32])
    struct.pack_into(">I", post3, 0, 0x00030000)
    tables["post"] = post3

    # Rebuild cmap with pid=1/eid=0 (if present) + pid=3/eid=1 format 4
    sub_win = build_cmap_fmt4(mapping)
    cmap_out = bytearray()
    if mac_sub:
        cmap_out += struct.pack(">HH", 0, 2)
        cmap_out += struct.pack(">HHI", 1, 0, 4 + 16)
        cmap_out += struct.pack(">HHI", 3, 1, 4 + 16 + len(mac_sub))
        cmap_out += mac_sub
        cmap_out += sub_win
    else:
        cmap_out += struct.pack(">HH", 0, 1)
        cmap_out += struct.pack(">HHI", 3, 1, 4 + 8)
        cmap_out += sub_win
    tables["cmap"] = cmap_out

    # Assemble TrueType font
    tags = sorted(tables.keys())
    nt = len(tags)
    max_p2 = 1
    esel = 0
    while max_p2 * 2 <= nt:
        max_p2 *= 2
        esel += 1
    sr = max_p2 * 16
    rs = nt * 16 - sr

    dir_size = 12 + 16 * nt
    cur_off = (dir_size + 3) & ~3
    records = []
    blobs = []
    for tag in tags:
        td = bytes(tables[tag])
        pad = (4 - len(td) % 4) % 4
        cs = ttf_checksum(td)
        records.append((tag.encode("latin1"), cs, cur_off, len(td)))
        blobs.append(td + b"\x00" * pad)
        cur_off += len(td) + pad

    header = bytearray(struct.pack(">I4H", 0x00010000, nt, sr, esel, rs))
    for tag_b, cs, off, length in records:
        header += struct.pack(">4s3I", tag_b, cs, off, length)
    while len(header) < (dir_size + 3) & ~3:
        header += b"\x00"

    full = bytearray(header)
    for b in blobs:
        full += b

    # Compute whole-font checkSumAdjustment in head+8
    adj = (0xB1B0AFBA - ttf_checksum(bytes(full))) & 0xFFFFFFFF
    head_rec_off = next(off for tb, _, off, _ in records if tb == b"head")
    struct.pack_into(">I", full, head_rec_off + 8, adj)

    os.makedirs(os.path.dirname(DST_TTF), exist_ok=True)
    open(DST_TTF, "wb").write(full)

    # Self-verify generated font
    verify = open(DST_TTF, "rb").read()
    v_sfnt, v_nt = struct.unpack_from(">IH", verify, 0)
    v_tabs = {}
    for i in range(v_nt):
        tg, cs, off, ln = struct.unpack_from(">4s3I", verify, 12 + i * 16)
        v_tabs[tg.decode("latin1")] = (off, ln)
    _, v_map = parse_cmap_pid3(verify[v_tabs["cmap"][0] : v_tabs["cmap"][0] + v_tabs["cmap"][1]])
    for ch in [ord("H"), ord("A"), ord("8"), 0xE0C0, 0xE0AB, 0xE0AC, 0xE0B5, 0xE0EA]:
        assert ch in v_map, f"missing 0x{ch:x}"
    print(f"Wrote {DST_TTF} ({len(verify)} bytes, glyphs={new_num_glyphs})")
    print("Verified glyphs:", {hex(k): v_map[k] for k in [ord("H"), ord("A"), ord("8"), 0xE0C0, 0xE0AB, 0xE0AC]})


if __name__ == "__main__":
    main()
