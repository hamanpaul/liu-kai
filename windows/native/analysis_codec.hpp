#ifndef LIUKAI_WINDOWS_ANALYSIS_CODEC_HPP
#define LIUKAI_WINDOWS_ANALYSIS_CODEC_HPP

#include "analysis_records.hpp"

#include <charconv>

namespace boshiamy::analysis {

/** 與 Android 共用的 TSV 格式；編碼結果唯一，解碼拒絕任何非正規的寫法。 */
class AnalysisCodec {
public:
    static std::string encode(const AnalysisSnapshot& snapshot) {
        const AnalysisRecords validated(snapshot, kAnalysisMaxKeys);
        std::string result = detail::analysis_header(snapshot.control);
        append_sorted(result, snapshot.pairs, detail::pair_row);
        append_sorted(result, snapshot.observations, detail::observation_row);
        detail::require(result.size() <= kAnalysisMaxBytes, "analysis byte limit exceeded");
        return result;
    }

    /** 每個位元組都屬於標記、列舉、數字或驗證過的文字，因此不必另外檢查編碼與控制字元。 */
    static AnalysisSnapshot decode(std::string_view bytes) {
        detail::require(bytes.size() <= kAnalysisMaxBytes, "analysis byte limit exceeded");
        detail::require(take_line(bytes) == "LIUKAI_ANALYSIS\t1", "invalid analysis header");
        AnalysisSnapshot snapshot;
        detail::require(read_row(take_line(bytes), "CONTROL", snapshot.control), "invalid analysis control row");
        while (!bytes.empty()) {
            const auto row = take_line(bytes);
            ConfirmedPair pair;
            EngineObservation observation;
            if (read_row(row, "PAIR", pair)) snapshot.pairs.push_back(pair);
            else if (read_row(row, "OBS", observation)) snapshot.observations.push_back(observation);
            else throw std::invalid_argument("invalid analysis row");
        }
        return AnalysisRecords(snapshot, kAnalysisMaxKeys).snapshot();
    }

private:
    template <typename Row>
    static void append_sorted(std::string& result, const std::vector<Row>& rows, std::string (*format)(const Row&)) {
        std::vector<std::string> lines;
        for (const auto& row : rows) lines.push_back(format(row));
        std::sort(lines.begin(), lines.end(), detail::utf16_less);
        for (const auto& line : lines) result += line;
    }

    static std::string_view take_line(std::string_view& text) {
        const auto end = text.find('\n');
        detail::require(end != text.npos, "invalid analysis row");
        const auto line = text.substr(0, end);
        text.remove_prefix(end + 1);
        return line;
    }

    /** 欄位以 Tab 開頭；缺少 Tab 就是欄位不足。 */
    static std::string_view take_field(std::string_view& row) {
        detail::require(!row.empty() && row[0] == '\t', "invalid analysis row");
        row.remove_prefix(1);
        const auto field = row.substr(0, row.find('\t'));
        row.remove_prefix(field.size());
        return field;
    }

    template <typename Record> static bool read_row(std::string_view row, std::string_view tag, Record& record) {
        if (row.substr(0, row.find('\t')) != tag) return false;
        row.remove_prefix(tag.size());
        read_field(row, record);
        detail::require(row.empty(), "invalid analysis row");
        return true;
    }

    template <typename Field> static void read_field(std::string_view& rest, Field& field) {
        if constexpr (std::is_enum_v<Field>) {
            field = detail::parse_enum<Field>(take_field(rest));
        } else if constexpr (std::is_arithmetic_v<Field>) {
            // 只接受 to_string 會產生的寫法：沒有正負號、前導零或多餘字元。
            const auto text = take_field(rest);
            std::int64_t value = -1;
            std::from_chars(text.data(), text.data() + text.size(), value);
            detail::require(value >= 0 && value <= std::numeric_limits<Field>::max() && std::to_string(value) == text,
                "invalid analysis number");
            field = static_cast<Field>(value);
        } else if constexpr (std::is_same_v<Field, std::string>) {
            field = take_field(rest);
        } else if constexpr (std::is_constructible_v<Field, std::nullopt_t>) {
            auto next = rest;
            if (take_field(next).empty()) rest = next;
            else read_field(rest, field.emplace());
        } else {
            std::apply([&](auto&... nested) { (read_field(rest, nested), ...); }, Field::fields(field));
        }
    }
};

}  // namespace boshiamy::analysis

#endif
