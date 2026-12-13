"""Turn a fragmented ("DASH") MP4 audio file into a plain one, without ffmpeg.

YouTube's audio formats are fragmented MP4: a moov with empty sample
tables, then moof+mdat pairs. Many players, Sleeve's decoder included,
want the sample tables filled in. This collects every sample's size,
duration and place from the fragments, writes one mdat with the audio in
order, and a moov whose tables point into it. The audio is copied, not
re-encoded. Only single-track files (audio) are handled.
"""
from __future__ import annotations

import os
import struct


class NotFragmented(Exception):
    pass


def _boxes(buf: bytes, start: int, end: int):
    """(type, box start, payload start, box end) for each box in buf[start:end]."""
    p = start
    while p + 8 <= end:
        size, kind = struct.unpack_from(">I4s", buf, p)
        head = 8
        if size == 1:
            size = struct.unpack_from(">Q", buf, p + 8)[0]
            head = 16
        elif size == 0:
            size = end - p
        if size < head or p + size > end:
            raise ValueError("broken box")
        yield kind.decode("latin-1"), p, p + head, p + size
        p += size


def _find(buf, start, end, kind):
    for k, s, ps, e in _boxes(buf, start, end):
        if k == kind:
            return s, ps, e
    return None


def _box(kind: str, payload: bytes) -> bytes:
    return struct.pack(">I4s", 8 + len(payload), kind.encode()) + payload


def _full(kind: str, version: int, flags: int, payload: bytes) -> bytes:
    return _box(kind, struct.pack(">I", (version << 24) | flags) + payload)


def _with_duration(buf: bytes, s: int, ps: int, e: int, offset0: int, offset1: int, duration: int) -> bytes:
    """A copy of an mvhd/tkhd/mdhd box with its duration field set."""
    box = bytearray(buf[s:e])
    version = buf[ps]
    at = (ps - s) + (offset1 if version == 1 else offset0)
    if version == 1:
        struct.pack_into(">Q", box, at, duration)
    else:
        struct.pack_into(">I", box, at, min(duration, 0xFFFFFFFF))
    return bytes(box)


def defragment(path: str, out_path: str | None = None) -> str:
    """Rewrite path as a plain MP4 (in place unless out_path). Raises NotFragmented."""
    with open(path, "rb") as f:
        buf = f.read()
    end = len(buf)
    top = list(_boxes(buf, 0, end))
    kinds = [k for k, *_ in top]
    if "moof" not in kinds:
        raise NotFragmented(path)
    moov = next((b for b in top if b[0] == "moov"), None)
    if not moov:
        raise ValueError("no moov")
    _, ms, mps, me = moov
    traks = [b for b in _boxes(buf, mps, me) if b[0] == "trak"]
    if len(traks) != 1:
        raise ValueError("only single-track files are handled")
    # defaults from mvex/trex
    d_dur = d_size = 0
    mvex = _find(buf, mps, me, "mvex")
    if mvex:
        trex = _find(buf, mvex[1], mvex[2], "trex")
        if trex:
            _, _, d_dur, d_size, _ = struct.unpack_from(">IIIII", buf, trex[1] + 4)

    sizes: list[int] = []
    durs: list[int] = []
    pieces: list[tuple[int, int]] = []   # (offset, length) of sample data, in order
    for k, s, ps, e in top:
        if k != "moof":
            continue
        for tk, ts, tps, te in _boxes(buf, ps, e):
            if tk != "traf":
                continue
            base = s           # default-base-is-moof, and the usual case without a base offset
            t_dur, t_size = d_dur, d_size
            tfhd = _find(buf, tps, te, "tfhd")
            if tfhd:
                q = tfhd[1]
                flags = struct.unpack_from(">I", buf, q)[0] & 0xFFFFFF
                q += 8          # version/flags, track id
                if flags & 0x1:
                    base = struct.unpack_from(">Q", buf, q)[0]; q += 8
                if flags & 0x2:
                    q += 4
                if flags & 0x8:
                    t_dur = struct.unpack_from(">I", buf, q)[0]; q += 4
                if flags & 0x10:
                    t_size = struct.unpack_from(">I", buf, q)[0]; q += 4
            for rk, rs, rps, re_ in _boxes(buf, tps, te):
                if rk != "trun":
                    continue
                q = rps
                vf = struct.unpack_from(">I", buf, q)[0]
                version, flags = vf >> 24, vf & 0xFFFFFF
                count = struct.unpack_from(">I", buf, q + 4)[0]
                q += 8
                data = base
                if flags & 0x1:
                    data = base + struct.unpack_from(">i", buf, q)[0]; q += 4
                if flags & 0x4:
                    q += 4
                for _ in range(count):
                    dur, size = t_dur, t_size
                    if flags & 0x100:
                        dur = struct.unpack_from(">I", buf, q)[0]; q += 4
                    if flags & 0x200:
                        size = struct.unpack_from(">I", buf, q)[0]; q += 4
                    if flags & 0x400:
                        q += 4
                    if flags & 0x800:
                        q += 4
                    if data + size > end:
                        raise ValueError("sample past the end of the file")
                    sizes.append(size)
                    durs.append(dur)
                    if pieces and pieces[-1][0] + pieces[-1][1] == data:
                        pieces[-1] = (pieces[-1][0], pieces[-1][1] + size)
                    else:
                        pieces.append((data, size))
                    data += size
    if not sizes:
        raise ValueError("no samples")

    # timescales and the new durations
    mvhd = _find(buf, mps, me, "mvhd")
    movie_ts = struct.unpack_from(">I", buf, mvhd[1] + (20 if buf[mvhd[1]] == 1 else 12))[0]
    _, trs, trps, tre = traks[0]
    mdia = _find(buf, trps, tre, "mdia")
    mdhd = _find(buf, mdia[1], mdia[2], "mdhd")
    media_ts = struct.unpack_from(">I", buf, mdhd[1] + (20 if buf[mdhd[1]] == 1 else 12))[0]
    media_dur = sum(durs)
    movie_dur = media_dur * movie_ts // media_ts if media_ts else 0

    # sample tables
    stts_runs: list[list[int]] = []
    for d in durs:
        if stts_runs and stts_runs[-1][1] == d:
            stts_runs[-1][0] += 1
        else:
            stts_runs.append([1, d])
    stts = _full("stts", 0, 0, struct.pack(">I", len(stts_runs)) + b"".join(struct.pack(">II", *r) for r in stts_runs))
    stsc = _full("stsc", 0, 0, struct.pack(">IIII", 1, 1, len(sizes), 1))
    stsz = _full("stsz", 0, 0, struct.pack(">II", 0, len(sizes)) + struct.pack(f">{len(sizes)}I", *sizes))

    def build_moov(chunk_offset: int) -> bytes:
        stco = _full("stco", 0, 0, struct.pack(">II", 1, chunk_offset))
        minf = _find(buf, mdia[1], mdia[2], "minf")
        stbl = _find(buf, minf[1], minf[2], "stbl")
        stsd = _find(buf, stbl[1], stbl[2], "stsd")
        new_stbl = _box("stbl", buf[stsd[0]:stsd[2]] + stts + stsc + stsz + stco)
        new_minf = _box("minf", b"".join(buf[s:e] for k, s, ps, e in _boxes(buf, minf[1], minf[2]) if k != "stbl") + new_stbl)
        parts = []
        for k, s, ps, e in _boxes(buf, mdia[1], mdia[2]):
            if k == "mdhd":
                parts.append(_with_duration(buf, s, ps, e, 16, 24, media_dur))
            elif k == "minf":
                parts.append(new_minf)
            else:
                parts.append(buf[s:e])
        new_mdia = _box("mdia", b"".join(parts))
        parts = []
        for k, s, ps, e in _boxes(buf, trps, tre):
            if k == "tkhd":
                parts.append(_with_duration(buf, s, ps, e, 20, 28, movie_dur))
            elif k == "mdia":
                parts.append(new_mdia)
            else:
                parts.append(buf[s:e])
        new_trak = _box("trak", b"".join(parts))
        parts = []
        for k, s, ps, e in _boxes(buf, mps, me):
            if k == "mvhd":
                parts.append(_with_duration(buf, s, ps, e, 16, 24, movie_dur))
            elif k == "trak":
                parts.append(new_trak)
            elif k == "mvex":
                continue
            else:
                parts.append(buf[s:e])
        return _box("moov", b"".join(parts))

    ftyp = _box("ftyp", b"M4A " + struct.pack(">I", 0) + b"M4A mp42isom")
    total = sum(n for _, n in pieces)
    probe = build_moov(0)
    mdat_head = struct.pack(">I4s", 8 + total, b"mdat")
    offset = len(ftyp) + len(probe) + len(mdat_head)
    moov_bytes = build_moov(offset)

    target = out_path or path
    tmp = target + ".defrag"
    with open(tmp, "wb") as f:
        f.write(ftyp)
        f.write(moov_bytes)
        f.write(mdat_head)
        for o, n in pieces:
            f.write(buf[o:o + n])
    os.replace(tmp, target)
    return target


def is_fragmented(path: str) -> bool:
    try:
        with open(path, "rb") as f:
            head = f.read(1 << 20)
    except OSError:
        return False
    p = 0
    while p + 8 <= len(head):
        size, kind = struct.unpack_from(">I4s", head, p)
        if kind == b"moof" or kind == b"mvex":
            return True
        if kind == b"moov":
            return b"mvex" in head[p:p + size]
        if size < 8:
            return False
        p += size
    return False
