"""Rewrite the engine exception tables from an approved signoff TSV."""

import argparse
from pathlib import Path
import re


SIGNOFF_HEADER = "模式\t碼\t字\t處置\t原因分類"
EXCEPTION_HEADER = "section\tcode\ttext\treason"
SECTIONS = {name: index for index, name in enumerate(("TRADITIONAL", "SIMPLIFIED", "TW_SIMPLIFIED", "JAPANESE"))}
HEADERS = {
    "literal.tsv": EXCEPTION_HEADER,
    "exclude.tsv": EXCEPTION_HEADER,
    "shortcuts.tsv": "section\ttext\tstyle",
    "readings.tsv": "section\ttext\trule_id",
    "recoveries.tsv": "section\ttext\tmethod",
}
LITERAL_REASONS = {
    "unclassified": "no-rule-found-for-approved-code",
    "missing-primary": "no-primary-code-derived-for-character",
    "filtered-converted": "approved-converted-code-filtered-by-merge",
    "filtered-self": "approved-simplified-self-code-filtered-by-merge",
    "variant-scope": "approved-code-missing-after-variant-scope-filter",
    "lesson-conflict": "retain-approved-code-alongside-teaching-rule",
}
EXCLUSION_REASONS = {
    "extra-primary": "generated-primary-absent-from-reference",
    "extra-alternate": "generated-alternate-absent-from-reference",
    "extra-shortcut": "generated-shortcut-absent-from-reference",
    "extra-literal": "converted-literal-absent-from-reference",
    "extra-alternate-primary": "generated-alternate-and-primary-absent-from-reference",
    "extra-alternate-primary-shortcut": "generated-alternate-primary-and-shortcut-absent-from-reference",
    "extra-alternate-shortcut": "generated-alternate-and-shortcut-absent-from-reference",
    "extra-literal-shortcut": "converted-literal-and-shortcut-absent-from-reference",
    "extra-primary-shortcut": "generated-primary-and-shortcut-absent-from-reference",
    "lesson-conflict": "teaching-rule-code-absent-from-reference",
}


def read_tsv(path, header):
    with path.open(encoding="utf-8") as stream:
        if stream.readline().rstrip("\n") != header:
            raise ValueError(f"{path.name}: wrong header")
        for number, line in enumerate(stream, 2):
            row = tuple(line.rstrip("\n").split("\t"))
            if len(row) != header.count("\t") + 1 or not all(row):
                raise ValueError(f"{path.name}:{number}: invalid TSV row")
            yield number, row


def apply_signoff(approved, data):
    scope = {row for _, row in read_tsv(data / "scope.tsv", "section\ttext")}
    tables = {name: set() for name in HEADERS}
    keys = set()
    for name in ("literal.tsv", "exclude.tsv"):
        for number, row in read_tsv(data / name, EXCEPTION_HEADER):
            # These earlier signoffs are already recorded in the formal data.
            reason = row[-1]
            if reason == "symbol" or reason.startswith(("kana-", "bopomofo-")):
                if row[:3] in keys:
                    raise ValueError(f"{name}:{number}: duplicate exception key")
                keys.add(row[:3])
                tables[name].add(row)

    for number, (section, code, text, disposition, reason) in read_tsv(approved, SIGNOFF_HEADER):
        key = (section, code, text)
        context = f"{approved.name}:{number}"
        if key in keys:
            raise ValueError(f"{context}: duplicate exception key")
        keys.add(key)
        if (section, text) not in scope or not re.fullmatch(r"[a-z',.\[\]]{1,4}", code):
            raise ValueError(f"{context}: code is invalid or character is outside scope")
        if disposition == "字面" and reason in LITERAL_REASONS:
            literal_reason = LITERAL_REASONS[reason]
            if reason == "unclassified" and re.search(r"[^a-z]", code):
                literal_reason = "no-rule-found-for-approved-punctuation-code"
            tables["literal.tsv"].add((*key, literal_reason))
        elif disposition == "排除" and reason in EXCLUSION_REASONS:
            tables["exclude.tsv"].add((*key, EXCLUSION_REASONS[reason]))
        elif disposition == "適用清單" and reason.startswith(("style.", "alt.opt.", "fast.opt.")):
            name = "shortcuts.tsv" if reason.startswith("style.") else "readings.tsv"
            tables[name].add((section, text, reason))
        elif disposition == "適用清單" and reason.startswith("recover."):
            recovery = (section, text, reason)
            if recovery in tables["recoveries.tsv"]:
                raise ValueError(f"{context}: duplicate recovery assignment")
            tables["recoveries.tsv"].add(recovery)
        else:
            raise ValueError(f"{context}: unsupported disposition or reason: {disposition}/{reason}")

    for name, rows in tables.items():
        ordered = sorted(rows, key=lambda row: (SECTIONS[row[0]], *row[1:]))
        content = HEADERS[name] + "\n" + "".join("\t".join(row) + "\n" for row in ordered)
        (data / name).write_bytes(content.encode("utf-8"))
    return {name: len(rows) for name, rows in tables.items()}


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("approved", type=Path, help="approved signoff TSV")
    parser.add_argument("--data", type=Path, default=Path(__file__).resolve().with_name("data"))
    args = parser.parse_args()
    try:
        for name, count in apply_signoff(args.approved, args.data).items():
            print(f"{name}\t{count}")
    except (OSError, ValueError) as error:
        parser.exit(2, f"{error}\n")
