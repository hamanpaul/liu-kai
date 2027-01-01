"""規則結果與現行字表的差異報告：純函式，輸入內容、輸出位元組。"""
from collections import Counter

# (section, 顯示名稱)，順序同時是報告排序與摘要列順序。
MODES = (
    ("TRADITIONAL", "繁中"),
    ("SIMPLIFIED", "簡中"),
    ("TW_SIMPLIFIED", "打繁出簡"),
    ("JAPANESE", "日文"),
)
SECTION_ORDER = {section: index for index, (section, _) in enumerate(MODES)}
ABSENT_REASON = "converted-literal-absent-from-reference"
SYMBOL_RULE = "literal.symbol"
DIFF_TYPES = ("例外", "多產")
HEADER = ("type", "section", "code", "text", "reason")


def _records(payload, columns, name):
    text = payload.decode("utf-8") if isinstance(payload, (bytes, bytearray)) else payload
    lines = text.split("\n")
    if lines and lines[-1] == "":
        lines.pop()
    if not lines or lines[0].split("\t") != list(columns):
        raise ValueError(f"{name} 欄名不符")
    result = []
    for number, line in enumerate(lines[1:], start=2):
        fields = line.split("\t")
        if len(fields) != len(columns):
            raise ValueError(f"{name} 第 {number} 行欄數不符")
        result.append(dict(zip(columns, fields)))
    return result


def _percent(numerator, denominator):
    if denominator == 0:
        return "—"
    return f"{numerator * 100 / denominator:.1f}%"


def build_report(rows, sources, exclude):
    """回傳報告位元組（UTF-8、LF、無 BOM）。"""
    row_list = _records(rows, ("section", "code", "text"), "rows")
    source_list = _records(sources, ("section", "code", "text", "input_section", "input_form",
                                     "kind", "origin", "rule_id"), "sources")
    exclude_list = _records(exclude, ("section", "code", "text", "reason"), "exclude")

    by_row = {}
    for source in source_list:
        by_row.setdefault((source["section"], source["code"], source["text"]), []).append(source)

    kinds = {}
    diffs = []
    counts = {section: Counter() for section, _ in MODES}
    for row in row_list:
        key = (row["section"], row["code"], row["text"])
        if row["section"] not in SECTION_ORDER:
            raise ValueError(f"未知的區段：{row['section']}")
        origin = by_row.get(key)
        if not origin:
            raise ValueError("第一層列沒有來源：" + "\t".join(key))
        counter = counts[row["section"]]
        counter["rows"] += 1
        if any(item["kind"] != "literal" for item in origin):
            kinds[key] = "rule"
            counter["rule"] += 1
        elif any(item["rule_id"] == SYMBOL_RULE for item in origin):
            counter["symbol"] += 1
        else:
            counter["exception"] += 1
            reason = sorted(item["rule_id"] for item in origin)[0]
            diffs.append(("例外", *key, reason))
    for entry in exclude_list:
        if entry["section"] not in SECTION_ORDER:
            raise ValueError(f"未知的區段：{entry['section']}")
        if entry["reason"] != ABSENT_REASON:
            counts[entry["section"]]["excess"] += 1
            diffs.append(("多產", entry["section"], entry["code"], entry["text"], entry["reason"]))

    def line(label, counter):
        rule, excess = counter["rule"], counter["excess"]
        return (f"# {label}：字碼列數 {counter['rows']}、規則推得 {rule}、符號清單 {counter['symbol']}、"
                f"例外 {counter['exception']}、多產 {excess}、覆蓋率 {_percent(rule, counter['rows'])}、"
                f"準確率 {_percent(rule, rule + excess)}")

    total = Counter()
    for counter in counts.values():
        total.update(counter)
    out = ["# 規則與現行字表差異報告：由建置流程依規則結果與現行字表比對產生，請勿手動編輯。"]
    out += [line(label, counts[section]) for section, label in MODES]
    out.append(line("合計", total))
    out.append("# 口徑：規則推得＝任一來源非 literal；符號清單＝全為 literal 且含 literal.symbol；"
               "例外＝其餘全為 literal；多產＝排除清單中原因不是 converted-literal-absent-from-reference 者；"
               "覆蓋率＝規則推得÷字碼列數；準確率＝規則推得÷（規則推得＋多產）。")
    out.append("\t".join(HEADER))
    diffs.sort(key=lambda d: (SECTION_ORDER[d[1]], DIFF_TYPES.index(d[0]), d[2], d[3], d[4]))
    out += ["\t".join(item) for item in diffs]
    return ("\n".join(out) + "\n").encode("utf-8")
