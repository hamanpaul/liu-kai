#pragma once

#include "geometry.hpp"
#include "utf8.hpp"

#include <array>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <limits>
#include <stdexcept>
#include <string_view>

namespace liukai::engine::geo {

class Segmenter {
    using Match = std::pair<double, char32_t>;
    using Descriptor = std::vector<double>;
    std::map<std::string, std::vector<std::pair<Descriptor, char32_t>>> bank;

    // Independent horizontal and vertical scales admit compressed components.
    static Descriptor descriptor(const Paths& paths) {
        if (paths.empty() || paths.front().empty()) return {};
        Point low = paths.front().front(), high = low;
        for (const auto& path : paths) {
            if (path.empty()) return {};
            for (Point p : path) {
                low.x = std::min(low.x, p.x);
                low.y = std::min(low.y, p.y);
                high.x = std::max(high.x, p.x);
                high.y = std::max(high.y, p.y);
            }
        }
        double width = std::max(70., high.x - low.x), height = std::max(70., high.y - low.y);
        Descriptor result;
        result.reserve(10 * paths.size());
        for (const auto& path : paths)
            for (Point p : path) {
                result.push_back((p.x - low.x) / width);
                result.push_back((p.y - low.y) / height);
            }
        return result;
    }

    static char32_t single_root(char code) {
        switch (code) {
            case 'a': return U'丶';
            case 'e': return U'一';
            case 'i': return U'丨';
            case 'n': return U'乀';
            case 'p': return U'丿';
            default: return 0;
        }
    }

public:
    Segmenter(const Strokes& strokes, std::u32string_view primitives) {
        for (char32_t root : primitives) {
            auto it = strokes.find(root);
            if (it == strokes.end()) continue;
            const auto& paths = it->second.sampled;
            if (paths.size() < 2 || paths.size() > 12) continue;
            bank[signature(paths)].emplace_back(descriptor(paths), root);
        }
    }

    std::optional<Match> best(const Paths& paths) const {
        auto it = bank.find(signature(paths));
        if (it == bank.end()) return {};
        auto query = descriptor(paths);
        if (query.empty()) return {};
        Match match{std::numeric_limits<double>::infinity(), 0};
        for (const auto& [model, root] : it->second) {
            if (model.size() != query.size()) continue;
            double error = 0;
            for (std::size_t i = 0; i < query.size(); ++i) {
                double d = query[i] - model[i];
                error += d * d;
            }
            match = std::min(match, Match{error / query.size(), root});
        }
        if (match.first > (paths.size() >= 4 ? .019 : .012)) return {};
        return match;
    }

    // Cover the ordered strokes once. Crossings forbid internal cuts. Only
    // a verified enclosure can consume strokes on both sides of its contents.
    std::u32string split(const Paths& paths, bool enclosed = false, bool infer_bars = false) const {
        if (paths.size() < 3 || paths.size() > 24 || (enclosed && !full_frame(paths))) return {};
        const std::size_t n = paths.size() - (enclosed ? 3 : 0);
        auto begin = paths.begin() + (enclosed ? 2 : 0);
        std::vector<bool> blocked(n + 1);
        for (std::size_t i = 0; i < n; ++i)
            for (std::size_t j = i + 1; j < n; ++j)
                if (crossing(begin[i], begin[j]) != '?')
                    std::fill(blocked.begin() + i + 1, blocked.begin() + j + 1, true);

        // Keep distinct prefix costs for single and compound endings. Two
        // adjacent single strokes are disallowed. Try longer spans first.
        using Route = std::pair<double, std::u32string>;
        std::vector<std::array<std::optional<Route>, 2>> routes(n + 1);
        routes[0][0] = Route{0, enclosed ? U"囗" : U""};
        for (std::size_t end = 1; end <= n; ++end) {
            if (blocked[end]) continue;
            for (std::size_t start = end > 12 ? end - 12 : 0; start < end; ++start) {
                if (!routes[start][0] && !routes[start][1]) continue;
                Paths span(begin + start, begin + end);
                bool single = span.size() == 1;
                char32_t root = 0;
                double cost = 1.6;
                if (single) root = single_root(tail(span));
                else if (auto match = best(span)) {
                    root = match->second;
                    cost = .7 + 5 * span.size() * match->first;
                } else if (infer_bars && span.size() == 3) {
                    char key = classify_bars(span);
                    if (key != '?') root = key;
                }
                if (!root) continue;
                auto& best_route = routes[end][single];
                for (unsigned prior = 0; prior <= 1; ++prior) {
                    const auto& prefix = routes[start][prior];
                    if (!prefix || (prior && single)) continue;
                    double score = prefix->first + cost;
                    if (!best_route || score < best_route->first)
                        best_route = Route{score, prefix->second + root};
                }
            }
        }
        const auto& options = routes.back();
        const auto& choice = !options[1] || (options[0] && *options[0] < *options[1])
                                 ? options[0] : options[1];
        if (!choice || choice->first > .8 * n + .9 || choice->second.size() > 6) return {};
        return choice->second;
    }
};

// The public graphics files contain one JSON object per line. Read the
// ordered median coordinates directly. SVG outlines do not supply strokes.
class StrokeRecord {
    std::u32string_view input;

    [[noreturn]] static void fail() { throw std::runtime_error("invalid stroke record"); }

    bool take(char32_t c) {
        while (!input.empty() && std::u32string_view(U" \t\r\n").find(input.front()) != input.npos)
            input.remove_prefix(1);
        if (input.empty() || input.front() != c) return false;
        input.remove_prefix(1);
        return true;
    }

    void expect(char32_t c) { if (!take(c)) fail(); }

    char32_t next() {
        if (input.empty()) fail();
        char32_t c = input.front();
        input.remove_prefix(1);
        return c;
    }

    char32_t hex_escape() {
        char32_t value = 0;
        for (int i = 0; i < 4; ++i) {
            auto c = next();
            value *= 16;
            if (c >= '0' && c <= '9') value += c - '0';
            else if (c >= 'A' && c <= 'F') value += c - 'A' + 10;
            else if (c >= 'a' && c <= 'f') value += c - 'a' + 10;
            else fail();
        }
        return value;
    }

    std::u32string string() {
        expect('"');
        std::u32string out;
        for (;;) {
            auto c = next();
            if (c == '"') return out;
            if (c < 32) fail();
            if (c == '\\') {
                c = next();
                if (c == 'u') {
                    c = hex_escape();
                    if (c >= 0xd800 && c <= 0xdbff) {
                        if (next() != '\\' || next() != 'u') fail();
                        auto low = hex_escape();
                        if (low < 0xdc00 || low > 0xdfff) fail();
                        c = 0x10000 + ((c - 0xd800) << 10) + (low - 0xdc00);
                    }
                    if (!unicode_scalar(c)) fail();
                } else {
                    auto pos = std::u32string_view(U"\"\\/bfnrt").find(c);
                    if (pos == input.npos) fail();
                    c = U"\"\\/\b\f\n\r\t"[pos];
                }
            }
            out += c;
        }
    }

    double number() {
        std::string digits;
        auto consume = [&](char32_t c) {
            if (input.empty() || input.front() != c) return false;
            digits += static_cast<char>(next());
            return true;
        };
        auto decimal = [&] {
            auto before = digits.size();
            while (!input.empty() && input.front() >= '0' && input.front() <= '9')
                digits += static_cast<char>(next());
            if (digits.size() == before) fail();
        };
        if (take('-')) digits += '-';
        if (!consume('0')) decimal();
        if (consume('.')) decimal();
        if (consume('e') || consume('E')) {
            if (!consume('-')) consume('+');
            decimal();
        }
        char* end;
        double value = std::strtod(digits.c_str(), &end);
        if (*end || !std::isfinite(value)) fail();
        return value;
    }

    Paths medians() {
        Paths all;
        expect('[');
        if (take(']')) return all;
        do {
            expect('[');
            Path path;
            do {
                expect('[');
                double x = number();
                expect(',');
                double y = number();
                expect(']');
                path.push_back({x, y});
            } while (take(','));
            expect(']');
            all.push_back(std::move(path));
        } while (take(','));
        expect(']');
        return all;
    }

public:
    explicit StrokeRecord(std::u32string_view text) : input(text) {}

    std::pair<char32_t, Paths> read() {
        std::u32string character;
        Paths paths;
        bool seen_char = false, seen_medians = false, seen_outlines = false, blank = false;
        expect('{');
        do {
            auto field = string();
            expect(':');
            if (field == U"character" && !seen_char) {
                seen_char = true;
                character = string();
            } else if (field == U"medians" && !seen_medians) {
                seen_medians = true;
                paths = medians();
            } else if (field == U"strokes" && !seen_outlines) {
                seen_outlines = true;
                expect('[');
                blank = take(']');
                if (!blank) {
                    do { string(); } while (take(','));
                    expect(']');
                }
            } else fail();
        } while (take(','));
        expect('}');
        if (input.find_first_not_of(U" \t\r\n") != input.npos) fail();
        if (character.size() != 1 || !seen_medians) fail();
        // AnimCJK explicitly includes the ideographic space with two empty arrays.
        if (paths.empty() && !(blank && character.front() == U'\u3000')) fail();
        return {character.front(), std::move(paths)};
    }
};

inline Strokes read_strokes(std::istream& source, const std::string& name) {
    Strokes strokes;
    std::size_t line_no = 0;
    for (std::string line; std::getline(source, line);) {
        ++line_no;
        try {
            if (line_no == 1 && line.compare(0, 3, "\xef\xbb\xbf") == 0) line.erase(0, 3);
            const auto text = decode_utf8(line);
            auto [ch, paths] = StrokeRecord(text).read();
            if (paths.empty()) continue;
            auto [it, inserted] = strokes.try_emplace(ch);
            auto& glyph = it->second;
            if (!inserted) {
                // Comparing the five samples would miss extra vertices on a line.
                auto same_path = [](const Path& a, const Path& b) {
                    return std::equal(a.begin(), a.end(), b.begin(), b.end(),
                                      [](Point p, Point q) { return p.x == q.x && p.y == q.y; });
                };
                if (!std::equal(paths.begin(), paths.end(), glyph.original.begin(),
                                glyph.original.end(), same_path))
                    throw std::runtime_error("conflicting stroke medians");
                continue;
            }
            glyph.original = std::move(paths);
            for (const auto& path : glyph.original) glyph.sampled.push_back(resample(path));
        } catch (const std::runtime_error& error) {
            throw std::runtime_error(name + ":" + std::to_string(line_no) + ": " + error.what());
        }
    }
    if (source.bad() || strokes.empty()) throw std::runtime_error("invalid stroke data in " + name);
    return strokes;
}

inline Strokes load_strokes(const std::filesystem::path& file) {
    std::ifstream source(file, std::ios::binary);
    if (!source) throw std::runtime_error("cannot read " + file.u8string());
    return read_strokes(source, file.u8string());
}

} // namespace liukai::engine::geo
