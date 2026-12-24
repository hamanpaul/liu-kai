#include "../analysis_hints.hpp"

#include <fstream>
#include <iostream>
#include <set>
#include <sstream>

using namespace boshiamy;
using namespace boshiamy::analysis;

#define CHECK(condition) do { \
    if (!(condition)) { \
        std::cerr << #condition << " line " << __LINE__ << '\n'; \
        return false; \
    } \
} while (0)

namespace {

// 測試資料裡的名稱，依 PairCause 的數值排列。
constexpr std::string_view kCauses[] = {
    "same", "swap", "space-early", "space-late", "omit", "dup", "extra", "homophone", "adj", "sub",
    "near-homophone", "extra-space", "no-space", "missing-char", "extra-char", "char-order",
};

std::vector<std::string> split(const std::string& line) {
    std::vector<std::string> fields(1);
    for (const char value : line) {
        if (value == '\t') fields.emplace_back();
        else fields.back() += value;
    }
    return fields;
}

struct Golden {
    std::vector<std::vector<std::string>> pairs, codes;
    std::unique_ptr<HintTable> table;

    explicit Golden(const char* path) {
        std::ifstream input(path, std::ios::binary);
        CodeTable codes_by_text;
        std::string readings;
        for (std::string line; std::getline(input, line);) {
            if (line.empty() || line[0] == '#') continue;
            auto fields = split(line);
            if (fields[0] == "table") codes_by_text.push(fields[1], fields[2]);
            else if (fields[0] == "reading") readings += line.substr(line.find('\t') + 1) + '\n';
            else (fields[0] == "pair" ? pairs : codes).push_back(std::move(fields));
        }
        std::istringstream reading_rows(readings);
        table = std::make_unique<HintTable>(
            LazyTable<CodeTable>(std::move(codes_by_text)), Readings::parse(reading_rows));
    }
};

EngineObservation observed(std::string code, ObservationReason reason = ObservationReason::NO_MATCH_AT_CONFIRMATION,
    CodeKind kind = CodeKind::LIU, Language language = Language::TRADITIONAL) {
    EngineObservation result;
    result.key = {ObservationKind::NO_MATCH, reason, kind, language, std::move(code), std::nullopt};
    return result;
}
ConfirmedPair confirmed(std::string wrong, std::string correct, PairCategory category = PairCategory::UNKNOWN) {
    ConfirmedPair result;
    result.key = {std::move(wrong), std::move(correct)};
    result.category = category;
    return result;
}

bool test_shared_pairs(const Golden& golden) {
    CHECK(golden.pairs.size() > 100);
    std::set<std::string> seen;
    for (const auto& row : golden.pairs) {
        CHECK(row.size() == 6);
        const auto hint = explain_pair(*golden.table, row[1], row[2]);
        const std::vector<std::string> actual{"pair", row[1], row[2],
            hint ? std::string(kCauses[static_cast<int>(hint->cause)]) : "-",
            hint ? hint->actual : "", hint ? hint->expected : ""};
        if (actual != row) std::cerr << "pair " << row[1] << " / " << row[2] << ": " << actual[3] << '\n';
        CHECK(actual == row);
        seen.insert(row[3]);
    }
    CHECK(seen.size() == std::size(kCauses) + 1);
    return true;
}

bool test_shared_codes(const Golden& golden) {
    CHECK(golden.codes.size() > 100);
    for (const auto& row : golden.codes) {
        std::vector<std::string> actual{"code", row[1], row[2]};
        for (const auto& [text, code] : suggest_codes(*golden.table, row[1], row[2] == "1")) {
            actual.push_back(text);
            actual.push_back(code);
        }
        if (actual != row) std::cerr << "code " << row[1] << '\n';
        CHECK(actual == row);
    }
    return true;
}

bool test_pair_wording(const Golden& golden) {
    const auto text = [&](const char* wrong, const char* correct) {
        return hint_text(*golden.table, confirmed(wrong, correct));
    };
    CHECK(text("甲", "乙") == "推測：候選選擇（兩字同碼 qw）");
    CHECK(text("乙", "丙") == "推測：錯字（按鍵順序相反：qw → wq）");
    CHECK(text("丑子", "辛癸") == "推測：錯字（空白鍵按太早：g hj → gh j）");
    CHECK(text("辛癸", "丑子") == "推測：錯字（空白鍵按太晚：gh j → g hj）");
    CHECK(text("丁", "戊") == "推測：漏輸入（少按一鍵：asd → asdf）");
    CHECK(text("天", "人日") == "推測：漏輸入（少按空白鍵：m,. → m ,.）");
    CHECK(text("己", "丁") == "推測：錯字（重複按鍵：assd → asd）");
    CHECK(text("戊", "丁") == "推測：錯字（多按一鍵：asdf → asd）");
    CHECK(text("人日", "天") == "推測：錯字（多按空白鍵：m ,. → m,.）");
    CHECK(text("寅", "卯") == "推測：錯字（按到鄰鍵：zxcv → zxcb）");
    CHECK(text("寅", "辰") == "推測：錯字（按錯一鍵：zxcv → zxcp）");
    CHECK(text("中", "仲") == "推測：錯字（同音：ㄓㄨㄥˋ）");
    CHECK(text("地", "低") == "推測：錯字（音近：ㄉㄧ）");
    CHECK(text("你好", "你好嗎") == "推測：漏輸入（少了「嗎」）");
    CHECK(text("你好好", "你好") == "推測：錯字（多了「好」）");
    CHECK(text("是我", "我是") == "推測：錯字（文字順序相反）");
    CHECK(text("秋", "東").empty());
    for (const auto category : {PairCategory::TYPO, PairCategory::CANDIDATE_SELECTION, PairCategory::MISSED_INPUT}) {
        CHECK(!wants_hint(confirmed("甲", "乙", category)));
        CHECK(hint_text(*golden.table, confirmed("甲", "乙", category)).empty());
    }
    return true;
}

bool test_observation_wording(const Golden& golden) {
    using Reason = ObservationReason;
    const auto text = [&](const EngineObservation& row) { return hint_text(*golden.table, row); };
    CHECK(text(observed("asdg")) == "推測想打：丁（asd）、戊（asdf）、丁丑（asd g）");
    CHECK(text(observed("'QWW", Reason::NO_MATCH_AT_CONFIRMATION, CodeKind::HOMOPHONE)) ==
        "推測想打：甲（qw）、乙（qw）、大（aqww）");
    // 碼滿時，目前的碼本身也可能就是想打的字。
    CHECK(text(observed("asdf", Reason::MAX_CODE_LENGTH)) == "推測想打：丁（asd）、戊（asdf）、庚（adsf）");
    CHECK(text(observed("asdf")).empty());
    CHECK(text(observed("zzzz")).empty());

    CHECK(!wants_hint(observed("asdg", Reason::NO_MATCH_AT_CONFIRMATION, CodeKind::ZHUYIN)));
    CHECK(!wants_hint(observed("asdg", Reason::NO_MATCH_AT_CONFIRMATION, CodeKind::WILDCARD)));
    for (const auto language : {Language::SIMPLIFIED, Language::TW_SIMPLIFIED, Language::JAPANESE})
        CHECK(!wants_hint(observed("asdg", Reason::NO_MATCH_AT_CONFIRMATION, CodeKind::LIU, language)));
    for (const auto reason : {Reason::UNKNOWN, Reason::SHIFT_UPPERCASE, Reason::UNEXPECTED_CANDIDATE_KEY,
             Reason::INVALID_CODE_KEY, Reason::INVALID_CANDIDATE_DIGIT, Reason::INVALID_ZHUYIN_KEY,
             Reason::ZHUYIN_NO_MATCH}) {
        CHECK(!wants_hint(observed("asdg", reason)));
        CHECK(text(observed("asdg", reason)).empty());
    }
    auto unavailable = observed("");
    unavailable.key.code_snapshot.reset();
    unavailable.key.unavailable_reason = CodeUnavailableReason::TOO_LONG;
    CHECK(!wants_hint(unavailable));
    CHECK(text(unavailable).empty());
    return true;
}

bool test_empty_tables() {
    const HintTable empty({}, {});
    CHECK(suggest_codes(empty, "asdf", false).empty());
    CHECK(suggest_codes(empty, "asdf", true).empty());
    CHECK(!explain_pair(empty, "甲", "乙"));
    CHECK(explain_pair(empty, "甲", "甲乙")->cause == PairCause::MissingCharacter);
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    const Golden golden(argv[1]);
    if (!test_shared_pairs(golden) || !test_shared_codes(golden) || !test_pair_wording(golden) ||
        !test_observation_wording(golden) || !test_empty_tables())
        return 1;
    std::cout << "analysis_hints_tests: " << golden.pairs.size() << " pairs, " << golden.codes.size() << " codes\n";
    return 0;
}
