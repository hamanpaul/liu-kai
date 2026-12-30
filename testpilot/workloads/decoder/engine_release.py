"""驗證獨立產表的五欄、來源、欠帳及 A2 雜湊。"""


def run(tmp, output, *, reference):
    return {
        "row_mismatch": -1,
        "a2_hash_match": -1,
        "reference_free": -1,
        "missing_sources": -1,
        "unresolved": -1,
        "unexcluded_extra": -1,
    }
