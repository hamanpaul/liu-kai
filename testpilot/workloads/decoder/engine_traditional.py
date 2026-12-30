"""核對繁中全碼、簡碼、未分類欠帳及多產。"""


def run(tmp, output, *, reference):
    return {
        "traditional_debt": -1,
        "unclassified_debt": -1,
        "unexcluded_extra": -1,
        "reference_free": -1,
    }
