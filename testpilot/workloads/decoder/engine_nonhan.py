"""核對假名、注音及符號的欠帳。"""


def run(tmp, output, *, reference):
    return {
        "kana_debt": -1,
        "bopomofo_debt": -1,
        "symbol_debt": -1,
        "reference_free": -1,
    }
