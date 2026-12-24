#ifndef LIUKAI_WINDOWS_ANALYSIS_HINTS_HPP
#define LIUKAI_WINDOWS_ANALYSIS_HINTS_HPP

#include "analysis_records.hpp"
#include "code_table.hpp"
#include "readings.hpp"

#include <array>
#include <map>

/**
 * 輸入分析頁的推測：配對為什麼打錯、查無匹配的字碼原本想打什麼。只由已存的資料與字表即時算出，不儲存也不匯出。
 * 規則、成本與順序必須與 Android 逐字相同，共用的測試資料是 shared/testdata/analysis/hints-v1.tsv。
 */
namespace boshiamy::analysis {

/** 繁體中文字表與讀音。建構時就把索引全部建好，之後的查詢才不會讓畫面等待。 */
class HintTable {
public:
    HintTable(LazyTable<CodeTable> codes, Readings readings)
        : codes_(std::move(codes)), readings_(std::move(readings)) {
        const auto& table = codes_.get();
        std::array<bool, 128> used{};
        for (const auto row : table.ordered()) {
            const auto code = table.code(row);
            longest_code_ = std::max(longest_code_, code.size());
            for (const char key : code) used[key & 0x7f] = true;
        }
        for (std::size_t key = 0; key < used.size(); ++key)
            if (used[key]) keys_ += static_cast<char>(key);
        table.with_text({});
        readings_.empty();
    }

    const std::string& keys() const { return keys_; }
    std::size_t longest_code() const { return longest_code_; }
    const Readings& readings() const { return readings_; }
    std::vector<std::string_view> codes(std::string_view character) const { return codes_.get().codes_of(character); }
    bool has(std::string_view code) const { return !codes_.get().with_code(code).empty(); }

    /** 同一碼的字，依候選順序。 */
    std::vector<std::string_view> texts(std::string_view code) const {
        const auto& table = codes_.get();
        std::vector<std::string_view> result;
        for (const auto row : table.with_code(code))
            if (std::find(result.begin(), result.end(), table.text(row)) == result.end())
                result.push_back(table.text(row));
        return result;
    }

    bool starts_code(std::string_view prefix) const {
        const auto& table = codes_.get();
        const auto& rows = table.ordered();
        const auto found = std::lower_bound(rows.begin(), rows.end(), prefix,
            [&](std::uint32_t row, std::string_view wanted) { return table.code(row) < wanted; });
        return found != rows.end() && table.code(*found).substr(0, prefix.size()) == prefix;
    }

private:
    LazyTable<CodeTable> codes_;
    Readings readings_;
    std::string keys_;
    std::size_t longest_code_ = 0;
};

/** 依優先順序排列；同時符合幾個原因時取最前面的。 */
enum class PairCause {
    SameCode,
    Swapped,
    SpaceEarly,
    SpaceLate,
    Omitted,
    Repeated,
    Extra,
    Homophone,
    AdjacentKey,
    WrongKey,
    NearHomophone,
    ExtraSpace,
    NoSpace,
    MissingCharacter,
    ExtraCharacter,
    CharacterOrder,
};

/** 字碼造成的原因附按鍵，其餘附文字或讀音。 */
struct PairHint {
    PairCause cause;
    std::string actual, expected;
};

struct CodeHint {
    std::string text, code;
};

namespace detail {

/** 兩鍵在 QWERTY 鍵盤上相鄰；位置以四分之一鍵寬為單位，各列依實際錯位。 */
inline bool adjacent_keys(char left, char right) {
    static constexpr std::string_view rows[] = {"qwertyuiop", "asdfghjkl;", "zxcvbnm,./"};
    static constexpr int offsets[] = {0, 1, 3};
    const auto place = [](char key) {
        for (int row = 0; row < 3; ++row)
            if (const auto column = rows[row].find(key); column != std::string_view::npos)
                return std::pair{row, static_cast<int>(column) * 4 + offsets[row]};
        return std::pair{-9, 0};
    };
    const auto [left_row, left_at] = place(left);
    const auto [right_row, right_at] = place(right);
    return left != right && left_row >= 0 && right_row >= 0 && std::abs(left_row - right_row) <= 1 &&
        std::abs(left_at - right_at) <= 5;
}

/** 依 Unicode 碼點切開。 */
inline std::vector<std::string_view> characters(std::string_view text) {
    std::vector<std::string_view> result;
    for (std::size_t at = 0, end = 0; at < text.size(); at = end) {
        for (end = at + 1; end < text.size() && (text[end] & 0xc0) == 0x80;) ++end;
        result.push_back(text.substr(at, end - at));
    }
    return result;
}

/** 相同的開頭與結尾各有多長；開頭優先，兩者不重疊。 */
template <typename Text> std::pair<std::size_t, std::size_t> common_ends(const Text& left, const Text& right) {
    const std::size_t shorter = std::min(left.size(), right.size());
    std::size_t head = 0;
    std::size_t tail = 0;
    while (head < shorter && left[head] == right[head]) ++head;
    while (tail < shorter - head && left[left.size() - 1 - tail] == right[right.size() - 1 - tail]) ++tail;
    return {head, tail};
}

/** 兩串按鍵（每個字碼後面都有空白）只差一個動作時的原因。 */
inline std::optional<PairCause> single_slip(std::string_view typed, std::string_view wanted) {
    if (std::max(typed.size(), wanted.size()) - std::min(typed.size(), wanted.size()) > 1) return std::nullopt;
    if (typed == wanted) return PairCause::SameCode;
    const auto [head, tail] = common_ends(typed, wanted);
    const auto actual = typed.substr(head, typed.size() - head - tail);
    const auto expected = wanted.substr(head, wanted.size() - head - tail);
    if (actual.size() == 2 && expected.size() == 2 && actual[0] == expected[1] && actual[1] == expected[0])
        return actual[0] == ' ' ? PairCause::SpaceEarly : actual[1] == ' ' ? PairCause::SpaceLate : PairCause::Swapped;
    if (actual.size() == 1 && expected.empty()) {
        if (actual[0] == ' ') return PairCause::ExtraSpace;
        return typed.find(std::string(2, actual[0])) != typed.npos ? PairCause::Repeated : PairCause::Extra;
    }
    if (actual.empty() && expected.size() == 1) return expected[0] == ' ' ? PairCause::NoSpace : PairCause::Omitted;
    // 連空白不到四鍵時，換一鍵就變成另一個字常是碰巧。
    if (actual.size() == 1 && expected.size() == 1 && actual[0] != ' ' && expected[0] != ' ' &&
        std::min(typed.size(), wanted.size()) >= 4)
        return adjacent_keys(actual[0], expected[0]) ? PairCause::AdjacentKey : PairCause::WrongKey;
    return std::nullopt;
}

/** 每個字各取一個字碼的所有按法，每個字碼後面接一個空白。 */
inline std::vector<std::string> key_sequences(const HintTable& table, const std::vector<std::string_view>& text) {
    std::vector<std::string> result{std::string()};
    for (const auto character : text) {
        std::vector<std::string> longer;
        for (const auto& keys : result)
            for (const auto code : table.codes(character)) longer.push_back((keys + std::string(code)) += ' ');
        result = std::move(longer);
    }
    return result;
}

inline std::string_view without_tone(std::string_view reading) {
    static constexpr std::string_view neutral = "˙", tones[] = {"ˊ", "ˇ", "ˋ", neutral};
    const auto ends_with_tone = [&] {
        return std::any_of(std::begin(tones), std::end(tones), [&](std::string_view tone) {
            return reading.size() >= tone.size() && reading.substr(reading.size() - tone.size()) == tone;
        });
    };
    while (ends_with_tone()) reading.remove_suffix(neutral.size());
    while (reading.substr(0, neutral.size()) == neutral) reading.remove_prefix(neutral.size());
    return reading;
}

/** 不同的字逐一都有相同讀音時，正確文字的那些讀音；否則是空的。 */
inline std::string shared_readings(const Readings& readings, const std::vector<std::string_view>& wrong,
    const std::vector<std::string_view>& correct, bool ignore_tone) {
    const auto same = [&](std::string_view left, std::string_view right) {
        return ignore_tone ? without_tone(left) == without_tone(right) : left == right;
    };
    std::string result;
    for (std::size_t at = 0; at < correct.size(); ++at) {
        if (wrong[at] == correct[at]) continue;
        const auto typed = readings.of(wrong[at]);
        const auto wanted = readings.of(correct[at]);
        const auto match = std::find_if(wanted.begin(), wanted.end(), [&](const std::string& reading) {
            return std::any_of(typed.begin(), typed.end(),
                [&](const std::string& other) { return same(other, reading); });
        });
        if (match == wanted.end()) return {};
        if (!result.empty()) result += ' ';
        result += *match;
    }
    return result;
}

}  // namespace detail

/** 錯誤文字最可能的成因；看不出來時沒有值。 */
inline std::optional<PairHint> explain_pair(const HintTable& table, std::string_view wrong, std::string_view correct) {
    auto typed = detail::characters(wrong);
    auto wanted = detail::characters(correct);
    const auto [head, tail] = detail::common_ends(typed, wanted);
    for (auto* text : {&typed, &wanted}) {
        text->erase(text->end() - tail, text->end());
        text->erase(text->begin(), text->begin() + head);
    }
    const auto joined = [](const std::vector<std::string_view>& text) {
        std::string result;
        for (const auto character : text) result += character;
        return result;
    };
    if (typed.empty() && wanted.empty()) return std::nullopt;
    if (typed.empty()) return PairHint{PairCause::MissingCharacter, {}, joined(wanted)};
    if (wanted.empty()) return PairHint{PairCause::ExtraCharacter, joined(typed), {}};
    if (typed.size() > 3 || wanted.size() > 3) return std::nullopt;

    using Found = std::tuple<PairCause, std::size_t, std::string_view, std::string_view>;
    std::optional<Found> best;
    const auto consider = [&](const Found& found) {
        if (!best || found < *best) best = found;
    };
    const auto typed_keys = detail::key_sequences(table, typed);
    const auto wanted_keys = detail::key_sequences(table, wanted);
    for (const std::string_view actual : typed_keys)
        for (const std::string_view expected : wanted_keys)
            if (const auto cause = detail::single_slip(actual, expected))
                consider({*cause, actual.size() + expected.size(), actual.substr(0, actual.size() - 1),
                          expected.substr(0, expected.size() - 1)});
    std::string same_sound, near_sound;
    if (typed.size() == wanted.size()) {
        same_sound = detail::shared_readings(table.readings(), typed, wanted, false);
        near_sound = detail::shared_readings(table.readings(), typed, wanted, true);
        if (!same_sound.empty()) consider({PairCause::Homophone, 0, {}, same_sound});
        if (!near_sound.empty()) consider({PairCause::NearHomophone, 0, {}, near_sound});
    }
    if (best) return PairHint{std::get<0>(*best), std::string(std::get<2>(*best)), std::string(std::get<3>(*best))};
    if (typed.size() == wanted.size() && std::is_permutation(typed.begin(), typed.end(), wanted.begin()))
        return PairHint{PairCause::CharacterOrder, joined(typed), joined(wanted)};
    return std::nullopt;
}

/** 查無匹配的字碼可能想打的字，最多五個。overflow 表示碼已滿、下一鍵被拒絕，typed 只是前半。 */
inline std::vector<CodeHint> suggest_codes(const HintTable& table, std::string_view typed, bool overflow) {
    // 數字越小越可能；字的年級與候選位置另外加分。
    static constexpr std::int64_t kSwapped = 0, kRepeated = 30, kRepeatOmitted = 40, kFirstOrLast = 50,
        kSpaceOmitted = 60, kBesideNeighbour = 70, kAdjacent = 120, kExtra = 160, kOmitted = 180, kWrong = 260,
        kPerGrade = 45, kNoGrade = 320, kPerPlace = 35;
    static constexpr std::size_t kMaximum = 5;

    // 字碼只有 ASCII；其他字各以一個不可能出現在字碼裡的位元組代替，長度才會以字計。
    std::string keys;
    for (const char byte : typed) {
        if ((byte & 0xc0) == 0x80) continue;
        keys += (byte & 0x80) ? '\x80' : byte >= 'A' && byte <= 'Z' ? static_cast<char>(byte + ('a' - 'A')) : byte;
    }
    keys.erase(0, keys.find_first_not_of('\''));
    const std::size_t length = keys.size();
    if (!length || length > 2 * table.longest_code() || (!overflow && table.has(keys))) return {};

    using Score = std::tuple<std::int64_t, std::size_t, std::string>;
    std::map<std::string, Score> best;
    const auto text_cost = [&](std::string_view text, std::size_t place) {
        const std::int64_t grade = table.readings().grade_of(text);
        const bool graded = grade > 0 && grade < std::numeric_limits<int>::max();
        return (graded ? kPerGrade * (grade - 1) : kNoGrade) + kPerPlace * static_cast<std::int64_t>(place);
    };
    const auto add = [&](std::string text, std::string code, std::int64_t cost) {
        Score score{cost, code.size(), std::move(code)};
        const auto [found, added] = best.try_emplace(std::move(text), score);
        if (!added && score < found->second) found->second = std::move(score);
    };
    const auto add_all = [&](const std::string& code, std::int64_t cost) {
        const auto texts = table.texts(code);
        for (std::size_t place = 0; place < texts.size(); ++place)
            add(std::string(texts[place]), code, cost + text_cost(texts[place], place));
    };

    std::map<std::string, std::int64_t> corrected;
    const auto correct = [&](std::string code, std::int64_t cost) {
        if (code == keys || !table.has(code)) return;
        const auto [found, added] = corrected.try_emplace(std::move(code), cost);
        if (!added) found->second = std::min(found->second, cost);
    };
    const auto replaced = [&](std::size_t at, std::size_t count, std::string_view with) {
        return std::string(keys).replace(at, count, with);
    };
    for (std::size_t at = 0; at < length; ++at) {
        const char key = keys[at];
        const auto beside = [&](auto matches) {
            return (at && matches(keys[at - 1])) || (at + 1 < length && matches(keys[at + 1]));
        };
        if (at + 1 < length) {
            auto swapped = keys;
            std::swap(swapped[at], swapped[at + 1]);
            correct(std::move(swapped), kSwapped);
        }
        const auto shorter = replaced(at, 1, {});
        correct(shorter, kExtra);
        if (beside([&](char other) { return other == key; })) correct(shorter, kRepeated);
        if (!at || at + 1 == length) correct(shorter, kFirstOrLast);
        if (beside([&](char other) { return detail::adjacent_keys(key, other); })) correct(shorter, kBesideNeighbour);
        for (const char& other : table.keys()) {
            const bool adjacent = detail::adjacent_keys(key, other);
            // 只有一鍵時，換成任意一鍵沒有參考價值。
            if (adjacent || length > 1) correct(replaced(at, 1, {&other, 1}), adjacent ? kAdjacent : kWrong);
        }
    }
    for (std::size_t at = 0; at <= length; ++at)
        for (const char& other : table.keys()) {
            const bool repeats = (at && keys[at - 1] == other) || (at < length && keys[at] == other);
            correct(replaced(at, 0, {&other, 1}), repeats ? kRepeatOmitted : kOmitted);
        }
    for (const auto& [code, cost] : corrected) add_all(code, cost);

    for (std::size_t at = 1; at < length; ++at) {
        const auto first = keys.substr(0, at);
        const auto second = keys.substr(at);
        const auto left = table.texts(first);
        const auto right = table.texts(second);
        if (left.empty() || right.empty()) continue;
        add(std::string(left[0]) += right[0], first + ' ' + second,
            kSpaceOmitted + text_cost(left[0], 0) + text_cost(right[0], 0));
    }
    if (overflow) {
        add_all(keys, kRepeated);
        for (const char other : table.keys()) add_all(keys.substr(1) + other, kBesideNeighbour);
        for (std::size_t at = 1; at < length; ++at)
            if (table.starts_code(std::string_view(keys).substr(at)))
                add_all(keys.substr(0, at), kSpaceOmitted + kRepeated * static_cast<std::int64_t>(length - 1 - at));
    }

    std::vector<std::pair<std::string, Score>> ranked(best.begin(), best.end());
    std::sort(ranked.begin(), ranked.end(), [](const auto& left, const auto& right) {
        return left.second != right.second ? left.second < right.second : detail::utf16_less(left.first, right.first);
    });
    ranked.resize(std::min(ranked.size(), kMaximum));
    std::vector<CodeHint> result;
    for (auto& [text, score] : ranked) result.push_back({std::move(text), std::move(std::get<2>(score))});
    return result;
}

/** 這一列在有字表時會不會去推測。 */
inline bool wants_hint(const ConfirmedPair& pair) { return pair.category == PairCategory::UNKNOWN; }
inline bool wants_hint(const EngineObservation& observation) {
    const auto& key = observation.key;
    return key.code_snapshot && key.language == Language::TRADITIONAL &&
        (key.code_kind == CodeKind::LIU || key.code_kind == CodeKind::HOMOPHONE) &&
        (key.reason == ObservationReason::NO_MATCH_AT_CONFIRMATION || key.reason == ObservationReason::MAX_CODE_LENGTH);
}

/** 給使用者看的推測；沒有可說的就是空字串。 */
inline std::string hint_text(const HintTable& table, const ConfirmedPair& pair) {
    // 以 PairCause 的數值為索引；分類用這一頁選單上的名稱。
    static constexpr struct {
        const char* before;
        bool shows_actual, shows_expected;
        const char* after = "）";
    } texts[] = {
        {"候選選擇（兩字同碼 ", false, true},
        {"錯字（按鍵順序相反：", true, true},
        {"錯字（空白鍵按太早：", true, true},
        {"錯字（空白鍵按太晚：", true, true},
        {"漏輸入（少按一鍵：", true, true},
        {"錯字（重複按鍵：", true, true},
        {"錯字（多按一鍵：", true, true},
        {"錯字（同音：", false, true},
        {"錯字（按到鄰鍵：", true, true},
        {"錯字（按錯一鍵：", true, true},
        {"錯字（音近：", false, true},
        {"錯字（多按空白鍵：", true, true},
        {"漏輸入（少按空白鍵：", true, true},
        {"漏輸入（少了「", false, true, "」）"},
        {"錯字（多了「", true, false, "」）"},
        {"錯字（文字順序相反", false, false},
    };
    static_assert(std::size(texts) == static_cast<std::size_t>(PairCause::CharacterOrder) + 1);
    if (!wants_hint(pair)) return {};
    const auto hint = explain_pair(table, pair.key.wrong, pair.key.correct);
    if (!hint) return {};
    const auto& text = texts[static_cast<std::size_t>(hint->cause)];
    std::string result = std::string("推測：") + text.before;
    if (text.shows_actual) result += hint->actual;
    if (text.shows_actual && text.shows_expected) result += " → ";
    if (text.shows_expected) result += hint->expected;
    return result += text.after;
}
inline std::string hint_text(const HintTable& table, const EngineObservation& observation) {
    if (!wants_hint(observation)) return {};
    std::string result;
    const bool overflow = observation.key.reason == ObservationReason::MAX_CODE_LENGTH;
    for (const auto& [text, code] : suggest_codes(table, *observation.key.code_snapshot, overflow))
        result += (result.empty() ? "推測想打：" : "、") + text + "（" + code + "）";
    return result;
}

}  // namespace boshiamy::analysis

#endif
