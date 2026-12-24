"""Analyze a capture from sniff.py.

  python analyze.py FILE                     guess framing + checksum, list distinct frames
  python analyze.py FILE --timeline          show only frames that changed, between your notes
  python analyze.py FILE --len-at 1 --len-add 0 --timeline   force length-field framing
"""
import argparse, binascii, collections, json


def crc(data, poly, init, width, reflect):
    c = init
    for b in data:
        if reflect:
            c ^= b
            for _ in range(8):
                c = c >> 1 ^ poly if c & 1 else c >> 1
        else:
            c ^= b << (width - 8)
            for _ in range(8):
                c = (c << 1 ^ poly if c >> (width - 1) & 1 else c << 1) & ((1 << width) - 1)
    return c


def xor(d):
    r = 0
    for b in d:
        r ^= b
    return r


CHECKS = {  # name: (size, function returning the trailing bytes)
    "sum8": (1, lambda d: bytes([sum(d) & 255])),
    "sum8 negated": (1, lambda d: bytes([-sum(d) & 255])),
    "sum8 inverted": (1, lambda d: bytes([~sum(d) & 255])),
    "xor8": (1, lambda d: bytes([xor(d)])),
    "crc8 poly07": (1, lambda d: bytes([crc(d, 0x07, 0, 8, False)])),
    "crc8 maxim": (1, lambda d: bytes([crc(d, 0x8C, 0, 8, True)])),
    "sum16 LE": (2, lambda d: (sum(d) & 0xFFFF).to_bytes(2, "little")),
    "sum16 BE": (2, lambda d: (sum(d) & 0xFFFF).to_bytes(2, "big")),
    "crc16 modbus LE": (2, lambda d: crc(d, 0xA001, 0xFFFF, 16, True).to_bytes(2, "little")),
    "crc16 modbus BE": (2, lambda d: crc(d, 0xA001, 0xFFFF, 16, True).to_bytes(2, "big")),
    "crc16 xmodem BE": (2, lambda d: binascii.crc_hqx(d, 0).to_bytes(2, "big")),
    "crc16 xmodem LE": (2, lambda d: binascii.crc_hqx(d, 0).to_bytes(2, "little")),
    "crc16 ccitt BE": (2, lambda d: binascii.crc_hqx(d, 0xFFFF).to_bytes(2, "big")),
    "crc16 ccitt LE": (2, lambda d: binascii.crc_hqx(d, 0xFFFF).to_bytes(2, "little")),
}


def valid(frame, name, skip):
    n, fn = CHECKS[name]
    return len(frame) > skip + n and any(frame) and fn(frame[skip:-n]) == frame[-n:]


def load(path):
    chunks, marks = collections.defaultdict(list), []
    with open(path, encoding="utf-8") as f:
        for line in f:
            row = json.loads(line)
            if "mark" in row:
                marks.append((row["t"], row["mark"]))
            elif row.get("hex"):
                chunks[row["src"]].append((row["t"], bytes.fromhex(row["hex"])))
    return chunks, marks


def by_gap(chunks, gap):
    frames, last = [], None
    for t, d in chunks:
        if last is not None and t - last <= gap:
            frames[-1][1].extend(d)
        else:
            frames.append((t, bytearray(d)))
        last = t
    return [(t, bytes(d)) for t, d in frames]


def by_length(chunks, at, add, check=None, skip=0):
    """Walk the stream using a length field, resyncing a byte at a time. Returns frames, bytes skipped."""
    stream = b"".join(d for _, d in chunks)
    times = [t for t, d in chunks for _ in d]
    frames, i, lost = [], 0, 0
    while i < len(stream):
        n = stream[i + at] + add if i + at < len(stream) else 0
        f = stream[i:i + n]
        if n >= max(4, at + 2) and len(f) == n and (check is None or valid(f, check, skip)):
            frames.append((times[i], f))
            i += n
        else:
            i, lost = i + 1, lost + 1
    return frames, lost


def guess_length_framing(chunks, sample=1500):
    part, n = [], 0
    for c in chunks:
        part.append(c)
        n += len(c[1])
        if n >= sample:
            break
    out = []
    for at in range(5):
        for add in range(6):
            for skip in range(3):
                for name in CHECKS:
                    frames, lost = by_length(part, at, add, name, skip)
                    if frames:
                        out.append((1 - lost / n, len({f for _, f in frames}), at, add, name, skip))
    return sorted(out, reverse=True)[:5]


def guess_checksums(frames):
    distinct = {f for _, f in frames if len(f) >= 4}
    out = []
    for name in CHECKS:
        for skip in range(3):
            ok = sum(valid(f, name, skip) for f in distinct)
            if ok >= 2 and ok / len(distinct) > 0.2:
                out.append((ok / len(distinct), ok, name, skip))
    return sorted(out, reverse=True)[:5], len(distinct)


def timeline(frames, marks, key):
    prev, events = {}, [(t, 0, m) for t, m in marks] + [(t, 1, f) for t, f in frames]
    for t, kind, x in sorted(events, key=lambda e: e[:2]):
        if kind == 0:
            print(f"{t:9.3f} ======== {x} ========")
            continue
        k = (len(x), x[:key])
        old = prev.get(k)
        if old == x:
            continue
        prev[k] = x
        body = " ".join(f"[{b:02x}]" if old and old[i] != b else f" {b:02x} " for i, b in enumerate(x))
        print(f"{t:9.3f} {'NEW' if old is None else '   '} {body}")


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("file")
    p.add_argument("--gap", type=float, default=5, help="ms of silence that separates frames")
    p.add_argument("--len-at", type=int, help="offset of the length byte")
    p.add_argument("--len-add", type=int, default=0, help="total frame size minus length byte")
    p.add_argument("--check", choices=CHECKS, help="with --len-at, drop frames failing this checksum")
    p.add_argument("--skip", type=int, default=0, help="leading bytes the checksum excludes")
    p.add_argument("--timeline", action="store_true")
    p.add_argument("--key", type=int, default=2, help="leading bytes that identify a message type")
    p.add_argument("--top", type=int, default=30)
    a = p.parse_args()
    chunks, marks = load(a.file)
    if not chunks:
        raise SystemExit("No data in this capture.")
    for src, cs in chunks.items():
        total = sum(len(d) for _, d in cs)
        print(f"\n##### {src}: {total} bytes, {cs[-1][0] - cs[0][0]:.1f}s")
        if a.len_at is not None:
            frames, lost = by_length(cs, a.len_at, a.len_add, a.check, a.skip)
            print(f"{len(frames)} frames by length field, {lost} bytes did not fit")
        else:
            frames = by_gap(cs, a.gap / 1000)
            print(f"{len(frames)} frames by {a.gap} ms gap")
        if a.timeline:
            timeline(frames, marks, a.key)
            continue
        if a.len_at is None:
            print("\nLength-field guesses (trust ~100% coverage with many distinct frames):")
            for cov, d, at, add, name, skip in guess_length_framing(cs):
                print(f"  {cov:4.0%} coverage, {d} distinct: --len-at {at} --len-add {add} "
                      f"--check \"{name}\" --skip {skip}")
        found, n = guess_checksums(frames)
        print(f"\nChecksum guesses over {n} distinct frames:")
        for frac, ok, name, skip in found:
            print(f"  {frac:4.0%} ({ok}) {name}, skipping first {skip}")
        print("\nFrame lengths:", dict(collections.Counter(len(f) for _, f in frames).most_common(12)))
        print("\nMost common frames:")
        for f, c in collections.Counter(f for _, f in frames).most_common(a.top):
            print(f"  {c:>6}x len={len(f):<3} {f.hex(' ')}")


if __name__ == "__main__":
    main()
