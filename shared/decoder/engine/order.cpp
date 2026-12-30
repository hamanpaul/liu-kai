#include "scope.hpp"

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <iostream>
#include <map>
#include <optional>
#include <sstream>
#include <tuple>

namespace {

using liukai::engine::scope_detail::parse_scalar;
using liukai::engine::scope_detail::parse_section;
using liukai::engine::scope_detail::section_names;
namespace fs = std::filesystem;

struct Candidate {
    char32_t scalar;
    std::string text;
};

using Groups = std::map<std::string, std::vector<Candidate>>;
using Rows = std::array<Groups, section_names.size()>;

struct Placement {
    std::size_t rank;
    std::size_t count;
    std::size_t position;
};

struct GroupRules {
    std::map<std::size_t, char32_t> ranks;
    std::vector<Placement> placements;
    std::optional<int> head;
    std::map<char32_t, int> frequencies;
};

using Rules = std::array<std::map<std::string, GroupRules>, section_names.size()>;

template <std::size_t Width, typename Read>
void read_tsv(const fs::path& path, std::string_view header, Read read) {
    std::ifstream input(path, std::ios::binary);
    std::string line;
    if (!input || !std::getline(input, line) || line != header) {
        throw std::runtime_error(path.filename().string() + " 無法開啟或欄名不符");
    }
    std::size_t number = 1;
    while (std::getline(input, line)) {
        ++number;
        try {
            const std::string_view row(line);
            std::array<std::string_view, Width> fields{};
            if (row.find('\r') != row.npos) throw std::runtime_error("換行格式不符");
            std::size_t start = 0;
            for (std::size_t col = 0; col < Width; ++col) {
                const auto end = row.find('\t', start);
                if ((end == row.npos) != (col == Width - 1)) {
                    throw std::runtime_error("欄位數不符");
                }
                fields[col] = row.substr(start, end - start);
                if (end != row.npos) start = end + 1;
            }
            read(fields);
        } catch (const std::runtime_error& error) {
            throw std::runtime_error(path.filename().string() + " 第 " + std::to_string(number) +
                                     " 列：" + error.what());
        }
    }
    if (input.bad()) throw std::runtime_error(path.filename().string() + " 讀取失敗");
}

Rows read_rows(const fs::path& path) {
    Rows rows;
    read_tsv<3>(path, "section\tcode\ttext", [&](const auto& fields) {
        const auto& [section, code, text] = fields;
        if (code.empty() || code.size() > 4 ||
            code.find_first_not_of("',.[]abcdefghijklmnopqrstuvwxyz") != code.npos) {
            throw std::runtime_error("無效的字碼");
        }
        auto& candidates = rows[static_cast<std::size_t>(parse_section(section))][std::string(code)];
        const auto scalar = parse_scalar(text);
        if (std::any_of(candidates.begin(), candidates.end(),
                        [scalar](const auto& candidate) { return candidate.scalar == scalar; })) {
            throw std::runtime_error("重複的輸出鍵");
        }
        candidates.push_back({scalar, std::string(text)});
    });
    return rows;
}

template <typename Number>
Number number(std::string_view field, int base = 10) {
    Number value{};
    const auto result = std::from_chars(field.data(), field.data() + field.size(), value, base);
    if (result.ec != std::errc{} || result.ptr != field.data() + field.size()) {
        throw std::runtime_error("無效的整數");
    }
    return value;
}

template <typename Read>
void read_unihan(const fs::path& path, std::string_view property, Read read) {
    std::ifstream input(path, std::ios::binary);
    if (!input) throw std::runtime_error("無法開啟 " + path.filename().string());
    std::string line;
    std::set<char32_t> seen;
    while (std::getline(input, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.compare(0, 2, "U+") != 0) continue;
        const std::string_view row(line);
        const auto first = row.find('\t');
        if (first == row.npos) throw std::runtime_error("無效的 Unihan 資料");
        const auto second = row.find('\t', first + 1);
        if (row.substr(first + 1, second - first - 1) != property) continue;
        const auto scalar = number<std::uint32_t>(row.substr(2, first - 2), 16);
        if (second == row.npos || scalar > 0x10ffff || (0xd800 <= scalar && scalar <= 0xdfff) ||
            !seen.emplace(scalar).second) {
            throw std::runtime_error("無效或重複的 Unihan 欄位");
        }
        read(scalar, row.substr(second + 1));
    }
    if (input.bad()) throw std::runtime_error(path.filename().string() + " 讀取失敗");
}

enum class Category { common, secondary, other_han, symbol, hiragana, katakana };

bool between(char32_t scalar, char32_t first, char32_t last) {
    return first <= scalar && scalar <= last;
}

Category category(char32_t scalar, const std::map<char32_t, Category>& big5) {
    const auto found = big5.find(scalar);
    if (found != big5.end()) return found->second;
    if (between(scalar, 0x3400, 0x4dbf) || between(scalar, 0x4e00, 0x9fff) ||
        between(scalar, 0xf900, 0xfaff) || between(scalar, 0x20000, 0x2fa1f) ||
        between(scalar, 0x30000, 0x33479)) {
        return Category::other_han;
    }
    if (between(scalar, 0x3041, 0x309f)) return Category::hiragana;
    if (between(scalar, 0x30a1, 0x30ff) || between(scalar, 0x31f0, 0x31ff) ||
        between(scalar, 0x32d0, 0x32fe)) {
        return Category::katakana;
    }
    return Category::symbol;
}

void sort_group_candidates(Rows& rows, Rows* overflow, const fs::path& inputs) {
    std::map<char32_t, Category> big5;
    read_unihan(inputs / "Unihan_OtherMappings.txt", "kBigFive", [&](char32_t scalar, std::string_view value) {
        if (!value.empty() && value.back() == '\'') value.remove_suffix(1);
        const auto code = number<unsigned>(value, 16);
        const auto lead = code >> 8;
        if ((lead >= 0xa4 && lead <= 0xc6) || (lead >= 0xc9 && lead <= 0xf9)) {
            big5.emplace(scalar, lead <= 0xc6 ? Category::common : Category::secondary);
        }
    });

    std::map<char32_t, std::int64_t> frequencies;
    read_unihan(inputs / "Unihan_Readings.txt", "kHanyuPinlu", [&](char32_t scalar, std::string_view value) {
        std::int64_t total = 0;
        while (!value.empty()) {
            const auto left = value.find('(');
            const auto right = value.find(')');
            if (left == value.npos || right == value.npos || right <= left + 1) {
                throw std::runtime_error("無效的 kHanyuPinlu 字頻");
            }
            total += number<std::uint32_t>(value.substr(left + 1, right - left - 1));
            value.remove_prefix(right + 1);
            const auto next = value.find_first_not_of(' ');
            if (next == value.npos) break;
            value.remove_prefix(next);
        }
        frequencies.emplace(scalar, total);
    });

    using Lengths = std::map<char32_t, std::size_t>;
    const auto record_lengths = [](const Groups& groups, Lengths& longest) {
        for (const auto& [code, candidates] : groups) {
            if (code.find_first_not_of("abcdefghijklmnopqrstuvwxyz") != code.npos) continue;
            for (const auto& candidate : candidates) {
                auto& length = longest[candidate.scalar];
                length = std::max(length, code.size());
            }
        }
    };
    const auto sort_groups = [&](Groups& groups, const Lengths& longest) {
        for (auto& [code, candidates] : groups) {
            if (candidates.size() == 1) continue;
            const bool alphabetic = code.find_first_not_of("abcdefghijklmnopqrstuvwxyz") == code.npos;
            const auto code_length = code.size();
            const auto key = [&](const Candidate& candidate) {
                const auto type = category(candidate.scalar, big5);
                const auto length = longest.find(candidate.scalar);
                const bool has_longer = alphabetic && type <= Category::other_han &&
                    length != longest.end() && length->second > code_length;
                const auto freq = frequencies.find(candidate.scalar);
                return std::make_tuple(type, has_longer, freq == frequencies.end() ? 0 : -freq->second,
                                       candidate.scalar);
            };
            std::sort(candidates.begin(), candidates.end(), [&](const Candidate& a, const Candidate& b) {
                return key(a) < key(b);
            });
        }
    };
    for (std::size_t section = 0; section < rows.size(); ++section) {
        Lengths longest;
        record_lengths(rows[section], longest);
        sort_groups(rows[section], longest);
        if (overflow) {
            record_lengths((*overflow)[section], longest);
            sort_groups((*overflow)[section], longest);
        }
    }
}

int parse_freq(std::string_view value) {
    const auto freq = number<unsigned>(value);
    if (freq > 127) throw std::runtime_error("字頻超出範圍");
    return static_cast<int>(freq);
}

Rules read_rules(const fs::path& path, const Rows& rows) {
    Rules rules;
    read_tsv<7>(path, "section\tcode\top\ttext\trank\tcount\tvalue", [&](const auto& fields) {
        const auto& [section, code, op, text, rank, count, value] = fields;
        const auto s = static_cast<std::size_t>(parse_section(section));
        const auto key = std::string(code);
        const auto group = rows[s].find(key);
        if (group == rows[s].end()) throw std::runtime_error("覆寫的同碼組不存在");
        auto& rule = rules[s][key];
        if (op == "rank" && count == "-" && value == "-") {
            if (!rule.ranks.emplace(number<std::size_t>(rank), parse_scalar(text)).second) {
                throw std::runtime_error("重複的名次覆寫");
            }
        } else if (op == "place" && text == "-") {
            const auto size = number<std::size_t>(count);
            if (size == 0) throw std::runtime_error("片段長度必須大於零");
            rule.placements.push_back({number<std::size_t>(rank), size, number<std::size_t>(value)});
        } else if (op == "head" && text == "-" && rank == "-" && count == "-") {
            if (rule.head) throw std::runtime_error("重複的首位權重");
            rule.head = parse_freq(value);
        } else if (op == "freq" && rank == "-" && count == "-") {
            if (!rule.frequencies.emplace(parse_scalar(text), parse_freq(value)).second) {
                throw std::runtime_error("重複的逐列字頻覆寫");
            }
        } else {
            throw std::runtime_error("操作或使用欄位無效");
        }
    });
    return rules;
}

void apply_ranks(std::vector<Candidate>& candidates, const GroupRules& rule) {
    if (rule.ranks.empty()) return;
    if (rule.ranks.size() != candidates.size()) throw std::runtime_error("名次覆寫須涵蓋整個同碼組");
    std::vector<Candidate> reordered;
    std::set<char32_t> seen;
    bool changed = false;
    for (const auto& [rank, scalar] : rule.ranks) {
        if (rank != reordered.size() || !seen.emplace(scalar).second) {
            throw std::runtime_error("名次不連續或候選重複");
        }
        const auto entry = std::find_if(candidates.begin(), candidates.end(),
                                        [wanted = scalar](const auto& candidate) { return candidate.scalar == wanted; });
        if (entry == candidates.end()) throw std::runtime_error("名次覆寫的候選不存在");
        changed |= candidates[rank].scalar != scalar;
        reordered.push_back(*entry);
    }
    if (!changed) throw std::runtime_error("名次覆寫與基準排序相同");
    candidates = std::move(reordered);
}

struct OrderedRow {
    const std::string* code;
    const Candidate* candidate;
    std::size_t rank;
    std::int64_t freq;
};

struct Segment {
    std::size_t source;
    std::size_t target;
    std::size_t count;
};

std::vector<std::size_t> place_segments(const std::vector<OrderedRow>& baseline,
                                        const std::vector<Segment>& segments) {
    const auto size = baseline.size();
    std::vector<std::size_t> order(size, size);
    std::vector<bool> moved(size);
    for (const auto& [source, target, count] : segments) {
        if (target > size || count > size - target) throw std::runtime_error("片段目標越界");
        for (std::size_t offset = 0; offset < count; ++offset) {
            if (moved[source + offset] || order[target + offset] != size) {
                throw std::runtime_error("片段來源或目標重疊");
            }
            moved[source + offset] = true;
            order[target + offset] = source + offset;
        }
    }

    std::vector<std::size_t> previous_free(size, size), next_free(size, size);
    std::size_t next = 0, previous = size;
    for (std::size_t i = 0; i < size; ++i) {
        previous_free[i] = previous;
        if (order[i] != size) continue;
        while (moved[next]) ++next;
        order[i] = next++;
        previous = order[i];
    }
    next = size;
    for (std::size_t i = size; i-- > 0;) {
        next_free[i] = next;
        if (!moved[order[i]]) next = order[i];
    }
    for (const auto& [source, target, count] : segments) {
        // 移除單筆片段後，若周圍未移動的候選仍會把它夾在原位，該筆可省略。
        const auto before = previous_free[target];
        const auto after = next_free[target + count - 1];
        if ((before == size || before < source) && source + count <= after) {
            throw std::runtime_error("片段覆寫與剩餘基準排序相同");
        }
    }
    std::map<const std::string*, std::size_t> next_rank;
    for (const auto index : order) {
        const auto& row = baseline[index];
        if (row.rank != next_rank[row.code]++) throw std::runtime_error("片段顛倒同碼名次");
    }
    return order;
}

void write_ordered(Rows& rows, const Rules& rules, const fs::path& path) {
    std::ostringstream result;
    result << "section\tcode\ttext\tfreq\torder\n";
    std::map<std::string, std::int64_t> earlier_counts;
    const GroupRules no_rules;
    for (std::size_t section = 0; section < rows.size(); ++section) {
        std::vector<OrderedRow> baseline;
        std::vector<Segment> segments;
        for (auto& [code, candidates] : rows[section]) {
            const auto found = rules[section].find(code);
            const auto& rule = found == rules[section].end() ? no_rules : found->second;
            apply_ranks(candidates, rule);
            for (const auto& placement : rule.placements) {
                if (placement.rank > candidates.size() || placement.count > candidates.size() - placement.rank) {
                    throw std::runtime_error("片段來源越界");
                }
                segments.push_back({baseline.size() + placement.rank, placement.position, placement.count});
            }
            auto& earlier = earlier_counts[code];
            const auto natural_head = 100 - earlier;
            if (rule.head && *rule.head == natural_head) throw std::runtime_error("首位權重與基準值相同");
            const auto head = rule.head ? *rule.head : natural_head;
            std::size_t used_frequencies = 0;
            for (std::size_t rank = 0; rank < candidates.size(); ++rank) {
                const auto& candidate = candidates[rank];
                auto freq = head - static_cast<std::int64_t>(rank);
                const auto override = rule.frequencies.find(candidate.scalar);
                if (override != rule.frequencies.end()) {
                    if (freq == override->second) throw std::runtime_error("逐列字頻與基準值相同");
                    freq = override->second;
                    ++used_frequencies;
                }
                if (freq < 0 || freq > 127) throw std::runtime_error("字頻超出範圍");
                baseline.push_back({&code, &candidate, rank, freq});
            }
            if (used_frequencies != rule.frequencies.size()) throw std::runtime_error("字頻覆寫的候選不存在");
            earlier += static_cast<std::int64_t>(candidates.size());
        }
        const auto order = place_segments(baseline, segments);
        for (std::size_t position = 0; position < order.size(); ++position) {
            const auto& row = baseline[order[position]];
            result << section_names[section] << '\t' << *row.code << '\t' << row.candidate->text << '\t'
                   << row.freq << '\t' << position << '\n';
        }
    }
    std::ofstream output(path, std::ios::binary);
    output << result.str();
    output.close();
    if (!output) throw std::runtime_error("無法寫入排序結果");
}

void write_overflow(const Rows& rows, const fs::path& path) {
    std::ofstream output(path, std::ios::binary);
    output.exceptions(std::ios::badbit | std::ios::failbit);
    // Weight is neutral. The position preserves arbitrary-size groups.
    output << "section\tcode\ttext\tfreq\torder\n";
    for (std::size_t section = 0; section < rows.size(); ++section) {
        std::size_t position = 0;
        for (const auto& [code, candidates] : rows[section])
            for (const auto& candidate : candidates)
                output << section_names[section] << '\t' << code << '\t' << candidate.text
                       << "\t0\t" << position++ << '\n';
    }
    output.close();
}

} // namespace

int main(int argc, char** argv) {
    constexpr std::string_view usage = "order --rows FILE --rules FILE --inputs DIR --out FILE"
                                       " [--overflow-rows FILE --overflow-out FILE]\n";
    if (argc == 2 && std::string_view(argv[1]) == "--help") {
        std::cout << usage;
        return 0;
    }
    try {
        const std::set<std::string_view> flags{
            "--rows", "--rules", "--inputs", "--out", "--overflow-rows", "--overflow-out"};
        std::map<std::string_view, fs::path> args;
        for (int i = 1; i + 1 < argc; i += 2) {
            const std::string_view flag(argv[i]);
            if (!flags.count(flag) || !args.emplace(flag, argv[i + 1]).second) {
                throw std::runtime_error("參數無效或重複");
            }
        }
        const bool layered = args.count("--overflow-rows") && args.count("--overflow-out");
        if ((argc != 9 && argc != 13) || !args.count("--rows") || !args.count("--rules") ||
            !args.count("--inputs") || !args.count("--out") || (argc == 13 && !layered)) {
            throw std::runtime_error("缺少必要的參數");
        }
        const auto output = fs::weakly_canonical(args.at("--out"));
        std::vector<fs::path> inputs{args.at("--rows"), args.at("--rules"),
                                    args.at("--inputs") / "Unihan_Readings.txt",
                                    args.at("--inputs") / "Unihan_OtherMappings.txt"};
        const auto check_output = [&](const fs::path& path) {
            for (const auto& input : inputs)
                if (path == fs::weakly_canonical(input) ||
                    (fs::exists(path) && fs::exists(input) && fs::equivalent(path, input)))
                    throw std::runtime_error("輸出不得覆寫輸入或其他輸出");
        };
        if (layered) inputs.push_back(args.at("--overflow-rows"));
        check_output(output);
        std::optional<Rows> overflow;
        fs::path overflow_output;
        if (layered) {
            inputs.push_back(output);
            overflow_output = fs::weakly_canonical(args.at("--overflow-out"));
            check_output(overflow_output);
            overflow = read_rows(args.at("--overflow-rows"));
        }
        auto rows = read_rows(args.at("--rows"));
        sort_group_candidates(rows, overflow ? &*overflow : nullptr, args.at("--inputs"));
        const auto rules = read_rules(args.at("--rules"), rows);
        write_ordered(rows, rules, output);
        if (overflow) write_overflow(*overflow, overflow_output);
    } catch (const std::exception& error) {
        std::cerr << usage << "order：" << error.what() << '\n';
        return 2;
    }
}
