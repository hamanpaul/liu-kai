"""Build the portable, read-only Liu-Kai lookup image. No external modules."""
import argparse
import bisect
import hashlib
import json
import struct
import sys
import zlib
from pathlib import Path

ALPHABET = "',.[]abcdefghijklmnopqrstuvwxyz"
MODES = ("TRADITIONAL", "SIMPLIFIED", "TW_SIMPLIFIED", "JAPANESE")
MAGIC = b"LKAI0001"
OVERFLOW_MAGIC = b"LKAI0002"
AUDIT_MAGIC = b"LKOR0001"  # Historical automatic deltas are research data only.
RANK_MAGIC = b"LKOR0002"
WIDE_AUDIT_MAGIC = b"LKOR0003"
WIDE_RANK_MAGIC = b"LKOR0004"
RANK_HEADER = struct.Struct("<8s32s32s32s4H")
RANK_ENTRY = struct.Struct("<HHB")
RECORDS = (struct.Struct("<IH"), struct.Struct("<II"))
BASE_SHA256 = "3f1de18e3e25524d14e71602272f21d95a039af905664f571647283415b07e6a"
OVERFLOW_SHA256 = "cad1a0331dbe6852c40e2ba38a52cf1735e1060ebffd6fa057fe95420c5a22b5"


def key(code):
    if not 1 <= len(code) <= 4:
        raise ValueError("unsupported key length")
    return sum((1 + ALPHABET.index(c)) << (15 - 5*i) for i, c in enumerate(code))


def read_rows(path):
    sections = {name: [] for name in MODES}
    with Path(path).open(encoding="utf-8-sig") as source:
        if source.readline().rstrip("\n") != "section\tcode\ttext\tfreq\torder":
            raise ValueError("wrong input header")
        for number, line in enumerate(source, 2):
            try:
                name, code, text, weight, order = line.rstrip("\n").split("\t")
                rows = sections[name]
                scalar = ord(text)
                if int(order) != len(rows) or not scalar or not 0 <= int(weight) <= 127:
                    raise ValueError("order, scalar or frequency out of range")
                rows.append((key(code), scalar, int(weight), int(order), len(code)))
            except (ValueError, KeyError, TypeError) as error:
                raise ValueError(f"invalid lookup record on line {number}") from error
    return sections


def words(items, width="H"):
    return struct.pack(f"<{len(items)}{width}", *items)


def encode(sections):
    return _encode(sections, overflow=False)


def encode_overflow(sections):
    return _encode(sections, overflow=True)


def _encode(sections, *, overflow):
    body = bytearray()
    header = bytearray(OVERFLOW_MAGIC if overflow else MAGIC)
    index = "I" if overflow else "H"
    order_shift = 30 if overflow else 31
    for name in MODES:
        rows = sorted(sections[name], key=lambda row: row[0])
        n = len(rows)
        if n > (131071 if overflow else 65535):
            raise ValueError("too many rows in section")
        wide = bool(n) and (overflow or n > 32768 or any(cp > 65535 for _, cp, *_ in rows))
        header.extend(struct.pack("<I", n | (int(wide) << 31)))
        if not n:
            continue
        for k, cp, freq, order, _ in rows:
            # Compact: 10 suffix bits, 15 order bits, 7 frequency bits, BMP text.
            # Wide: the scalar word carries one extra order bit, two for overflow.
            prefix = (k & 1023) << 22 | (order & 32767) << 7 | freq
            body.extend(RECORDS[wide].pack(prefix, cp | (order >> 15) << order_shift))
        rev = sorted(range(n), key=lambda i: (rows[i][1], rows[i][4], rows[i][0], rows[i][3]))
        body.extend(words(rev, index))
        keys = [r[0] for r in rows]
        body.extend(words([bisect.bisect_left(keys, b << 10) for b in range(1025)], index))
        body.extend(words([k >> 10 for k in keys[::32]] + [keys[-1] >> 10]))
    header.extend(struct.pack("<I", len(body)))
    checksum = zlib.crc32(body, zlib.crc32(header))
    return bytes(header) + struct.pack("<I", checksum) + body


def digest(data):
    return hashlib.sha256(data).digest()


def rank_source(primary, audit):
    largest = max(len(primary[mode]) for mode in MODES)
    if largest <= 65535:
        return (AUDIT_MAGIC if audit else RANK_MAGIC), digest(encode(primary))
    if largest > (1 << 17):
        raise ValueError("too many formula proposals in section")

    # The full source no longer fits A2. Bind mode boundaries, source order
    # and unused proposals as well as the rows selected by the plan.
    source = hashlib.sha256()
    record = struct.Struct("<IIBIB")  # key, scalar, frequency, order, length
    for mode in MODES:
        source.update(struct.pack("<I", len(primary[mode])))
        for row in primary[mode]:
            source.update(record.pack(*row))
    return (WIDE_AUDIT_MAGIC if audit else WIDE_RANK_MAGIC), source.digest()


def source_rows(image, *, overflow=False):
    """Build-time inverse of encode. Only canonical, byte-exact images are accepted."""
    if len(image) < 32 or image[:8] != (OVERFLOW_MAGIC if overflow else MAGIC):
        raise ValueError("invalid A2 header")
    index_width = 4 if overflow else 2
    order_shift = 30 if overflow else 31
    offset = 32
    sections = {}
    for name, desc in zip(MODES, struct.unpack_from("<4I", image, 8)):
        count = desc & (131071 if overflow else 65535)
        rows = sections[name] = [None] * count
        if not count:
            continue
        record = RECORDS[desc >> 31]
        buckets = offset + count * (record.size + index_width)
        end = buckets + index_width * 1025 + 2 * ((count + 31) // 32 + 1)
        if end > len(image):
            raise ValueError("short A2 section")
        bounds = struct.unpack_from("<1025I" if overflow else "<1025H", image, buckets)
        if bounds[0] or bounds[-1] != count:
            raise ValueError("bad A2 boundaries")
        for group, (lo, hi) in enumerate(zip(bounds, bounds[1:])):
            if not lo <= hi <= count:
                raise ValueError("bad A2 bucket")
            for i in range(lo, hi):
                word, cp = record.unpack_from(image, offset + record.size * i)
                order = (word >> 7 & 32767) | (cp >> order_shift << 15)
                if order >= count or rows[order] is not None:
                    raise ValueError("bad A2 source order")
                k = group << 10 | word >> 22
                length = sum(bool(k >> shift & 31) for shift in (0, 5, 10, 15))
                rows[order] = (k, cp & ((1 << order_shift) - 1), word & 127, order, length)
        offset = end
    if _encode(sections, overflow=overflow) != image:
        raise ValueError("noncanonical A2 image")
    return sections


def reviewed_pairs(path):
    accepted = set()
    if path:
        with path.open(encoding="utf-8-sig") as stream:
            if stream.readline().rstrip("\n") != "section\tcode\ttext\treason":
                raise ValueError("expected explicit exception reasons")
            for line in stream:
                name, code, text, reason = line.rstrip("\n").split("\t")
                pair = name, key(code), ord(text)
                if name not in MODES or not reason.strip() or pair in accepted:
                    raise ValueError("invalid or duplicate exception")
                accepted.add(pair)
    return accepted


def split(primary, target, directory, *, audit=False, reviewed=None):
    """Unexplained gaps are never implicitly accepted as final exceptions."""
    if any(len(target[m]) > 65535 for m in MODES):
        raise ValueError("too many rows in target section")
    accepted = reviewed_pairs(reviewed)
    magic, base = rank_source(primary, audit)
    missing, ranks, counts = {}, bytearray(), []
    report = {}
    for mode in MODES:
        # A pair is identified by both the complete code and the scalar.
        available = {(k, cp): i for k, cp, _, i, _ in primary[mode]}
        if len(available) != len(primary[mode]):
            raise ValueError("ambiguous formula pair")
        extra = missing[mode] = []
        for k, cp, freq, pos, length in target[mode]:
            row = available.pop((k, cp), None)
            if row is None:
                if not audit:
                    if (mode, k, cp) not in accepted:
                        raise ValueError("unreviewed gap in " + mode)
                    accepted.remove((mode, k, cp))
                extra.append((k, cp, freq, len(extra), length))
            else:
                # Frequencies occupy 7 bits. Wide plans store source bit 16
                # in the unused high bit without growing the 5-byte record.
                ranks.extend(RANK_ENTRY.pack(pos, row & 65535, freq | ((row >> 16) << 7)))
        counts.append(len(target[mode]) - len(extra))
        report[mode] = {"formula": counts[-1], "exceptions": len(extra), "excluded": len(available)}
    if accepted:
        raise ValueError("stale or redundant exceptions")
    image = encode(missing)
    header = RANK_HEADER.pack(magic, base, digest(image), digest(encode(target)), *counts)
    directory.mkdir()
    (directory / ("unresolved.a2" if audit else "exceptions.a2")).write_bytes(image)
    (directory / "ranks.bin").write_bytes(header + ranks)
    return report


def link(primary, directory, *, audit=False):
    """Recover original source order without consulting any original dictionary."""
    plan = (directory / "ranks.bin").read_bytes()
    image = (directory / ("unresolved.a2" if audit else "exceptions.a2")).read_bytes()
    if len(plan) < RANK_HEADER.size:
        raise ValueError("short rank header")
    magic, base, delta, expected, *counts = RANK_HEADER.unpack_from(plan)
    expected_magic, source = rank_source(primary, audit)
    if magic != expected_magic or base != source or delta != digest(image):
        raise ValueError("wrong A2 inputs")
    if len(plan) != RANK_HEADER.size + sum(counts) * RANK_ENTRY.size:
        raise ValueError("bad rank length")
    missing = source_rows(image)
    entries = RANK_ENTRY.iter_unpack(plan[RANK_HEADER.size:])
    output = {}
    for mode, count in zip(MODES, counts):
        rows = output[mode] = [None] * (count + len(missing[mode]))
        previous, used = -1, set()
        for _ in range(count):
            pos, index, freq = next(entries)
            if magic in (WIDE_AUDIT_MAGIC, WIDE_RANK_MAGIC):
                index |= (freq >> 7) << 16
                freq &= 127
            if not previous < pos < len(rows) or index >= len(primary[mode]) or index in used or freq > 127:
                raise ValueError("bad formula rank")
            previous = pos
            used.add(index)
            k, cp, _, _, length = primary[mode][index]
            rows[pos] = (k, cp, freq, pos, length)
        gaps = (i for i, row in enumerate(rows) if row is None)
        for pos, (k, cp, freq, _, length) in zip(gaps, missing[mode], strict=True):
            rows[pos] = (k, cp, freq, pos, length)
    result = encode(output)
    if digest(result) != expected:
        raise ValueError("reconstructed image mismatch")
    return result


def product(path, report, overflow=None):
    """Check the approved image pair, or just the base for compatibility checks."""
    image = path.read_bytes()
    if digest(image).hex() != BASE_SHA256:
        raise ValueError("unapproved compatibility base")
    if overflow is not None and digest(overflow).hex() != OVERFLOW_SHA256:
        raise ValueError("unapproved overflow index")
    if report:
        lines = []
        for is_overflow, data in ((False, image), (True, overflow)):
            if data is None:
                continue
            filename = "overflow.a2" if is_overflow else "dictionary.a2"
            lines.extend(["來源：", f"  {filename}", f"  sha256 {digest(data).hex()[:16]}…", "載入區段："])
            for name, rows in source_rows(data, overflow=is_overflow).items():
                codes = len({r[0] for r in rows})
                texts = len({r[1] for r in rows})
                lines.append(f"  {name}：{len(rows)} 組、{codes} 碼、{texts} 字（原始 {len(rows)} 列）")
        report.write_text("\n".join(lines) + "\n", encoding="utf-8", newline="\n")
    return image


def main():
    if len(sys.argv) > 1 and sys.argv[1] == "product":
        parser = argparse.ArgumentParser(description=__doc__)
        parser.add_argument("base", type=Path)
        parser.add_argument("output", type=Path)
        parser.add_argument("--overflow", type=Path, help="verify and package this second layer as overflow.a2")
        parser.add_argument("--report", type=Path)
        args = parser.parse_args(sys.argv[2:])
        destination = args.output.with_name("overflow.a2") if args.overflow else None
        indexes = (args.base, args.overflow, args.output, destination)
        if args.report and args.report.resolve() in {p.resolve() for p in indexes if p}:
            parser.error("report must differ from all index files")
        extra = None
        if args.overflow:
            if destination == args.output or destination.exists():
                parser.error("overflow.a2 must be a new, separate file")
            extra = args.overflow.read_bytes()
        image = product(args.base, args.report, extra)
        with args.output.open("xb") as stream:
            stream.write(image)
        if extra is not None:
            with destination.open("xb") as stream:
                stream.write(extra)
        return
    if len(sys.argv) > 1 and sys.argv[1] in ("split", "link"):
        parser = argparse.ArgumentParser(description=__doc__)
        parser.add_argument("command", choices=("split", "link"))
        mode = parser.add_mutually_exclusive_group()
        mode.add_argument("--audit", action="store_true", help="research only, keep unresolved rows separate")
        mode.add_argument("--reviewed", type=Path, help="split only: explicitly reviewed exceptions with reasons")
        parser.add_argument("primary", type=Path)
        parser.add_argument("source", type=Path, help="reference TSV for split, patch directory for link")
        parser.add_argument("output", type=Path)
        args = parser.parse_args()
        primary = read_rows(args.primary)
        if args.command == "split":
            print(json.dumps(split(primary, read_rows(args.source), args.output,
                                   audit=args.audit, reviewed=args.reviewed)))
        else:
            if args.reviewed:
                parser.error("--reviewed is only valid for split")
            image = link(primary, args.source, audit=args.audit)
            with args.output.open("xb") as stream:
                stream.write(image)
        return
    overflow = sys.argv[1:2] == ["overflow"]
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("input", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args(sys.argv[2:] if overflow else sys.argv[1:])
    if args.input.resolve() == args.output.resolve():
        parser.error("output must differ from input")
    compiler = encode_overflow if overflow else encode
    image = compiler(read_rows(args.input))
    args.output.write_bytes(image)


if __name__ == "__main__":
    main()
