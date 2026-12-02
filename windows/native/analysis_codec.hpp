#ifndef LIUKAI_WINDOWS_ANALYSIS_CODEC_HPP
#define LIUKAI_WINDOWS_ANALYSIS_CODEC_HPP

#include "analysis_records.hpp"

#include <algorithm>
#include <cstdint>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace boshiamy {
namespace analysis {

class AnalysisCodec {
public:
    static std::string encode(const AnalysisSnapshot& snapshot) {
        if (snapshot.pairs.size() + snapshot.observations.size() >
            kAnalysisMaxKeys) {
            throw std::invalid_argument("analysis key limit exceeded");
        }
        const AnalysisSnapshot captured = AnalysisRecords(snapshot).snapshot();
        std::string result = detail::analysis_header(captured.control);

        std::vector<std::string> pair_rows;
        std::vector<std::string> observation_rows;
        pair_rows.reserve(captured.pairs.size());
        observation_rows.reserve(captured.observations.size());
        for (const auto& value : captured.pairs) {
            pair_rows.push_back(detail::pair_row(value));
        }
        for (const auto& value : captured.observations) {
            observation_rows.push_back(detail::observation_row(value));
        }
        const auto ordinal_less = [](const std::string& left, const std::string& right) {
            return detail::utf16_less(left, right);
        };
        std::sort(pair_rows.begin(), pair_rows.end(), ordinal_less);
        std::sort(observation_rows.begin(), observation_rows.end(), ordinal_less);
        for (const auto& row : pair_rows) result += row;
        for (const auto& row : observation_rows) result += row;
        if (result.size() > kAnalysisMaxBytes) {
            throw std::invalid_argument("analysis byte limit exceeded");
        }
        return result;
    }

    static AnalysisSnapshot decode(std::string_view bytes) {
        if (bytes.empty() || bytes.size() > kAnalysisMaxBytes) {
            throw std::invalid_argument("invalid analysis byte count");
        }
        if (!detail::valid_utf8(bytes)) {
            throw std::invalid_argument("invalid analysis UTF-8");
        }
        if (bytes.back() != '\n' || bytes.find('\r') != std::string_view::npos) {
            throw std::invalid_argument("invalid analysis line ending");
        }

        const std::string body(bytes.substr(0, bytes.size() - 1));
        const auto rows = split(body, '\n');
        if (rows.size() < 2 || rows.size() > kAnalysisMaxKeys + 2) {
            throw std::invalid_argument("invalid analysis row count");
        }
        if (rows[0] != "LIUKAI_ANALYSIS\t1") {
            throw std::invalid_argument("invalid analysis header");
        }

        const auto control_fields = split(rows[1], '\t');
        if (control_fields.size() != 7 || control_fields[0] != "CONTROL") {
            throw std::invalid_argument("invalid analysis control row");
        }
        bool enabled = false;
        if (control_fields[1] == "0") {
            enabled = false;
        } else if (control_fields[1] == "1") {
            enabled = true;
        } else {
            throw std::invalid_argument("invalid analysis boolean");
        }
        const std::int64_t consent = number(control_fields[2]);
        if (consent > 1) {
            throw std::invalid_argument("invalid analysis consent metadata");
        }

        AnalysisSnapshot snapshot;
        snapshot.control = AnalysisControl{
            enabled,
            static_cast<int>(consent),
            number(control_fields[3]),
            number(control_fields[4]),
            number(control_fields[5]),
            number(control_fields[6]),
        };

        for (std::size_t index = 2; index < rows.size(); ++index) {
            const auto fields = split(rows[index], '\t');
            if (fields.empty()) {
                throw std::invalid_argument("invalid analysis row tag");
            }
            if (fields[0] == "PAIR") {
                if (fields.size() != 7) {
                    throw std::invalid_argument("invalid analysis pair row");
                }
                snapshot.pairs.push_back(ConfirmedPair{
                    PairKey{fields[1], fields[2]},
                    pair_category(fields[3]),
                    number(fields[4]),
                    number(fields[5]),
                    number(fields[6]),
                });
            } else if (fields[0] == "OBS") {
                if (fields.size() != 10) {
                    throw std::invalid_argument("invalid analysis observation row");
                }
                std::optional<std::string> code;
                if (!fields[5].empty()) code = fields[5];
                std::optional<CodeUnavailableReason> unavailable;
                if (!fields[6].empty()) {
                    unavailable = unavailable_reason(fields[6]);
                }
                snapshot.observations.push_back(EngineObservation{
                    ObservationKey{
                        observation_kind(fields[1]),
                        observation_reason(fields[2]),
                        code_kind(fields[3]),
                        language(fields[4]),
                        std::move(code),
                        unavailable,
                    },
                    number(fields[7]),
                    number(fields[8]),
                    number(fields[9]),
                });
            } else {
                throw std::invalid_argument("invalid analysis row tag");
            }
        }
        return AnalysisRecords(snapshot).snapshot();
    }

    static AnalysisSnapshot decode(const std::string& bytes) {
        return decode(std::string_view(bytes));
    }

private:
    static std::vector<std::string> split(const std::string& text, char separator) {
        std::vector<std::string> fields;
        std::size_t start = 0;
        for (;;) {
            const std::size_t at = text.find(separator, start);
            if (at == std::string::npos) {
                fields.push_back(text.substr(start));
                return fields;
            }
            fields.push_back(text.substr(start, at - start));
            start = at + 1;
        }
    }

    static std::int64_t number(const std::string& value) {
        if (value.empty() || (value.size() > 1 && value.front() == '0')) {
            throw std::invalid_argument("invalid analysis number");
        }
        std::uint64_t parsed = 0;
        const auto max =
            static_cast<std::uint64_t>((std::numeric_limits<std::int64_t>::max)());
        for (const char character : value) {
            if (character < '0' || character > '9') {
                throw std::invalid_argument("invalid analysis number");
            }
            const unsigned digit = static_cast<unsigned>(character - '0');
            if (parsed > (max - digit) / 10) {
                throw std::invalid_argument("invalid analysis number");
            }
            parsed = parsed * 10 + digit;
        }
        return static_cast<std::int64_t>(parsed);
    }

    static PairCategory pair_category(const std::string& value) {
        if (value == "UNKNOWN") return PairCategory::UNKNOWN;
        if (value == "TYPO") return PairCategory::TYPO;
        if (value == "CANDIDATE_SELECTION") return PairCategory::CANDIDATE_SELECTION;
        if (value == "MISSED_INPUT") return PairCategory::MISSED_INPUT;
        throw std::invalid_argument("invalid analysis enum");
    }

    static ObservationKind observation_kind(const std::string& value) {
        if (value == "REJECTED") return ObservationKind::REJECTED;
        if (value == "NO_MATCH") return ObservationKind::NO_MATCH;
        throw std::invalid_argument("invalid analysis enum");
    }

    static ObservationReason observation_reason(const std::string& value) {
        if (value == "UNKNOWN") return ObservationReason::UNKNOWN;
        if (value == "SHIFT_UPPERCASE") return ObservationReason::SHIFT_UPPERCASE;
        if (value == "UNEXPECTED_CANDIDATE_KEY") {
            return ObservationReason::UNEXPECTED_CANDIDATE_KEY;
        }
        if (value == "INVALID_CODE_KEY") return ObservationReason::INVALID_CODE_KEY;
        if (value == "MAX_CODE_LENGTH") return ObservationReason::MAX_CODE_LENGTH;
        if (value == "INVALID_CANDIDATE_DIGIT") {
            return ObservationReason::INVALID_CANDIDATE_DIGIT;
        }
        if (value == "INVALID_ZHUYIN_KEY") {
            return ObservationReason::INVALID_ZHUYIN_KEY;
        }
        if (value == "NO_MATCH_AT_CONFIRMATION") {
            return ObservationReason::NO_MATCH_AT_CONFIRMATION;
        }
        if (value == "ZHUYIN_NO_MATCH") {
            return ObservationReason::ZHUYIN_NO_MATCH;
        }
        throw std::invalid_argument("invalid analysis enum");
    }

    static CodeKind code_kind(const std::string& value) {
        if (value == "LIU") return CodeKind::LIU;
        if (value == "WILDCARD") return CodeKind::WILDCARD;
        if (value == "HOMOPHONE") return CodeKind::HOMOPHONE;
        if (value == "ZHUYIN") return CodeKind::ZHUYIN;
        throw std::invalid_argument("invalid analysis enum");
    }

    static Language language(const std::string& value) {
        if (value == "TRADITIONAL") return Language::TRADITIONAL;
        if (value == "SIMPLIFIED") return Language::SIMPLIFIED;
        if (value == "TW_SIMPLIFIED") return Language::TW_SIMPLIFIED;
        if (value == "JAPANESE") return Language::JAPANESE;
        throw std::invalid_argument("invalid analysis enum");
    }

    static CodeUnavailableReason unavailable_reason(const std::string& value) {
        if (value == "EMPTY") return CodeUnavailableReason::EMPTY;
        if (value == "TOO_LONG") return CodeUnavailableReason::TOO_LONG;
        if (value == "INVALID_TEXT") return CodeUnavailableReason::INVALID_TEXT;
        throw std::invalid_argument("invalid analysis enum");
    }
};

}  // namespace analysis
}  // namespace boshiamy

#endif
