#pragma once
#include "../../shared/decoder/layers.hpp"
#include "utf8.hpp"
#include <memory>
#include <vector>

namespace boshiamy {
// The four immutable sections share their image across engine copies.
class IndexedTable {
    std::shared_ptr<const liukai::Image> owner_;
    liukai::Layers layers_;

    liukai::Range reverse(std::string_view text) const {
        std::size_t at=0;
        char32_t scalar;
        if (!decode_utf8_scalar(text,at,scalar) || at!=text.size()) return {};
        return layers_.reverse(scalar);
    }
public:
    IndexedTable(const std::shared_ptr<const liukai::Image>& image, std::size_t section)
        : owner_(image), layers_(image->index[section], image->overflow ? image->overflow->find(section) : nullptr) {}
    const liukai::Section& section() const { return layers_.base(); }
    const liukai::Layers& layers() const { return layers_; }

    std::string text(liukai::Row row) const {
        const auto c=layers_.text(row);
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
        auto rows=layers_.typed(code,visible);
        std::vector<liukai::Row> result;
        result.reserve(rows.size());
        for (liukai::Row i=0;i<rows.size();++i) if (visible(rows[i])) result.push_back(rows[i]);
        return result;
    }

    std::vector<std::string> codes_of(std::string_view text) const {
        const auto r=reverse(text);
        std::vector<std::string> codes;
        for (auto i=r.first;i<r.end;++i) {
            auto code=layers_.code(layers_.reverse_row(i));
            if (codes.empty() || codes.back()!=code) codes.push_back(std::move(code));
        }
        return codes;
    }
    std::string best_code(std::string_view text) const {
        const auto r=reverse(text);
        return r.empty()?std::string{}:layers_.code(layers_.reverse_row(r.first));
    }
};

} // namespace boshiamy
