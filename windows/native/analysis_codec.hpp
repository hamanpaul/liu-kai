#ifndef LIUKAI_WINDOWS_ANALYSIS_CODEC_HPP
#define LIUKAI_WINDOWS_ANALYSIS_CODEC_HPP

#include "analysis_records.hpp"

#include <charconv>

namespace boshiamy::analysis {

/** 與 Android 共用的 TSV 格式；編碼結果唯一，解碼拒絕任何非正規的寫法。 */
class AnalysisCodec {
public:
    static std::string encode(const AnalysisSnapshot& snapshot) {
        detail::require(snapshot.pairs.size() + snapshot.observations.size() <= kAnalysisMaxKeys,
            "analysis key limit exceeded");
        const AnalysisRecords validated(snapshot);
        std::string result = detail::analysis_header(snapshot.control);
        append_sorted(result, snapshot.pairs, detail::pair_row);
        append_sorted(result, snapshot.observations, detail::observation_row);
        detail::require(result.size() <= kAnalysisMaxBytes, "analysis byte limit exceeded");
        return result;
    }

    static AnalysisSnapshot decode(std::string_view bytes) {
        detail::require(!bytes.empty() && bytes.size() <= kAnalysisMaxBytes, "invalid analysis byte count");
        detail::require(valid_utf8(bytes), "invalid analysis UTF-8");
        detail::require(bytes.back() == '\n' && bytes.find('\r') == bytes.npos, "invalid analysis line ending");
        bytes.remove_suffix(1);
        const auto rows = split(bytes, '\n');
        detail::require(rows.size() >= 2 && rows.size() <= kAnalysisMaxKeys + 2, "invalid analysis row count");
        detail::require(rows[0] == "LIUKAI_ANALYSIS\t1", "invalid analysis header");
        const auto control = split(rows[1], '\t');
        detail::require(control.size() == 7 && control[0] == "CONTROL" && number(control[1]) <= 1 &&
                number(control[2]) <= 1,
            "invalid analysis control row");

        AnalysisSnapshot snapshot;
        snapshot.control = {control[1] == "1", control[2] == "1", number(control[3]), number(control[4]),
            number(control[5]), number(control[6])};
        for (std::size_t index = 2; index < rows.size(); ++index) {
            const auto fields = split(rows[index], '\t');
            if (fields[0] == "PAIR" && fields.size() == 7) {
                snapshot.pairs.push_back({{std::string(fields[1]), std::string(fields[2])},
                    detail::parse_enum<PairCategory>(fields[3]), number(fields[4]), number(fields[5]),
                    number(fields[6])});
            } else {
                detail::require(fields[0] == "OBS" && fields.size() == 10, "invalid analysis row");
                ObservationKey key{detail::parse_enum<ObservationKind>(fields[1]),
                    detail::parse_enum<ObservationReason>(fields[2]), detail::parse_enum<CodeKind>(fields[3]),
                    detail::parse_enum<Language>(fields[4]), std::nullopt, std::nullopt};
                if (!fields[5].empty()) key.code_snapshot = fields[5];
                if (!fields[6].empty()) key.unavailable_reason = detail::parse_enum<CodeUnavailableReason>(fields[6]);
                snapshot.observations.push_back(
                    {std::move(key), number(fields[7]), number(fields[8]), number(fields[9])});
            }
        }
        return AnalysisRecords(snapshot).snapshot();
    }

private:
    template <typename Row>
    static void append_sorted(std::string& result, const std::vector<Row>& rows, std::string (*format)(const Row&)) {
        std::vector<std::string> lines;
        for (const auto& row : rows) lines.push_back(format(row));
        std::sort(lines.begin(), lines.end(), detail::utf16_less);
        for (const auto& line : lines) result += line;
    }

    static std::vector<std::string_view> split(std::string_view text, char separator) {
        std::vector<std::string_view> fields;
        for (;;) {
            const auto at = text.find(separator);
            fields.push_back(text.substr(0, at));
            if (at == text.npos) return fields;
            text.remove_prefix(at + 1);
        }
    }

    /** 只接受 to_string 會產生的寫法：沒有正負號、前導零或多餘字元。 */
    static std::int64_t number(std::string_view text) {
        std::int64_t value = -1;
        std::from_chars(text.data(), text.data() + text.size(), value);
        detail::require(value >= 0 && std::to_string(value) == text, "invalid analysis number");
        return value;
    }
};

}  // namespace boshiamy::analysis

#endif
