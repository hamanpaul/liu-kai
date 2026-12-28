#pragma once
#include "../../shared/decoder/index.hpp"
#include "engine.hpp"
#include "utf8.hpp"

namespace boshiamy {
// The four immutable sections share their image across engine copies.
class IndexedTable {
    std::shared_ptr<const liukai::Image> image_;
    liukai::Section section_;

    liukai::Range reverse(std::string_view text) const {
        std::size_t at=0;
        char32_t scalar;
        if (!decode_utf8_scalar(text,at,scalar) || at!=text.size()) return {};
        return section_.reverse(scalar);
    }
public:
    IndexedTable() = default;
    IndexedTable(std::shared_ptr<const liukai::Image> image, std::size_t section)
        : image_(std::move(image)), section_(image_->index[section]) {}

    std::string text(liukai::Row row) const {
        const auto c=section_.text(row);
        if (c<0x80) return std::string(1,static_cast<char>(c));
        std::string result;
        if (c<0x800) result.push_back(static_cast<char>(0xc0|(c>>6)));
        else {
            if (c<0x10000) result.push_back(static_cast<char>(0xe0|(c>>12)));
            else {
                result.push_back(static_cast<char>(0xf0|(c>>18)));
                result.push_back(static_cast<char>(0x80|((c>>12)&63)));
            }
            result.push_back(static_cast<char>(0x80|((c>>6)&63)));
        }
        result.push_back(static_cast<char>(0x80|(c&63)));
        return result;
    }

    template<class Shown>
    std::vector<liukai::Row> typed(std::string_view code, Shown shown) const {
        const auto visible=[&](auto i) { return shown(text(i)); };
        auto rows=section_.typed(code,visible);
        std::vector<liukai::Row> result;
        result.reserve(rows.size());
        for (auto row=rows.first;row<rows.end;++row) if (visible(row)) result.push_back(row);
        return result;
    }

    std::vector<std::string> codes_of(std::string_view text) const {
        const auto r=reverse(text);
        std::vector<std::string> codes;
        for (auto i=r.first;i<r.end;++i) {
            auto code=section_.code(section_.reverse_row(i));
            if (codes.empty() || codes.back()!=code) codes.push_back(std::move(code));
        }
        return codes;
    }
    std::string best_code(std::string_view text) const {
        const auto r=reverse(text);
        return r.empty()?std::string{}:section_.code(section_.reverse_row(r.first));
    }
};

using IndexedEngine = InputEngine<IndexedTable>;

inline IndexedEngine indexed_engine(std::string bytes) {
    auto image=std::make_shared<const liukai::Image>(std::move(bytes));
    IndexedEngine::Sections sections;
    for (std::size_t s=0;s<sections.size();++s)
        sections[s]=LazyTable<IndexedTable>(IndexedTable(image,s));
    return IndexedEngine(sections);
}
} // namespace boshiamy
