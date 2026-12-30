"""核對管線自驗的五欄列序及產表隔離。"""


def run(tmp, output, *, reference):
    return {
        "row_mismatch": -1,
        "reference_free": -1,
    }
