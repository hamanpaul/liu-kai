"""Build the portable, read-only Liu-Kai lookup image. No external modules."""
import argparse
import bisect
import struct
import zlib
from pathlib import Path

ALPHABET = "',.[]abcdefghijklmnopqrstuvwxyz"
MODES = ("TRADITIONAL", "SIMPLIFIED", "TW_SIMPLIFIED", "JAPANESE")
MAGIC = b"LKAI0001"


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


def words(items):
    return struct.pack(f"<{len(items)}H", *items)


def encode(sections):
    body = bytearray()
    header = bytearray(MAGIC)
    for name in MODES:
        rows = sorted(sections[name], key=lambda row: row[0])
        n = len(rows)
        if n > 65535:
            raise ValueError("too many rows in section")
        wide = n > 32768 or any(cp > 65535 for _, cp, *_ in rows)
        header.extend(struct.pack("<I", n | (int(wide) << 31)))
        if not n:
            continue
        for k, cp, freq, order, _ in rows:
            # Compact: 10 suffix bits, 15 order bits, 7 frequency bits, BMP text.
            # Wide: use the extra 16 bits for full scalar and one more order bit.
            prefix = (k & 1023) << 22 | (order & 32767) << 7 | freq
            body.extend(struct.pack("<II" if wide else "<IH", prefix, cp | (order >> 15) << 31))
        rev = sorted(range(n), key=lambda i: (rows[i][1], rows[i][4], rows[i][0], rows[i][3]))
        body.extend(words(rev))
        keys = [r[0] for r in rows]
        body.extend(words([bisect.bisect_left(keys, b << 10) for b in range(1025)]))
        body.extend(words([k >> 10 for k in keys[::32]] + [keys[-1] >> 10]))
    header.extend(struct.pack("<I", len(body)))
    checksum = zlib.crc32(body, zlib.crc32(header))
    return bytes(header) + struct.pack("<I", checksum) + body


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("input", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    if args.input.resolve() == args.output.resolve():
        parser.error("output must differ from input")
    image = encode(read_rows(args.input))
    args.output.write_bytes(image)


if __name__ == "__main__":
    main()
