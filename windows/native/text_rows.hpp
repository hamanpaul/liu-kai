#ifndef BOSHIAMY_TEXT_ROWS_HPP
#define BOSHIAMY_TEXT_ROWS_HPP
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <functional>
#include <istream>
#include <iterator>
#include <limits>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include <emmintrin.h>

namespace boshiamy {

// Fills the buffer and returns the byte count, 0 at the end.
using ByteSource = std::function<std::size_t(char*, std::size_t)>;

inline ByteSource source_of(std::istream& input) {
    return [&input](char* data, std::size_t size) {
        input.read(data, static_cast<std::streamsize>(size));
        if (input.bad()) throw std::runtime_error("table input read failed");
        return static_cast<std::size_t>(input.gcount());
    };
}
inline ByteSource source_of(std::string_view text) {
    return [text](char* data, std::size_t size) mutable {
        const auto count = text.copy(data, size);
        text.remove_prefix(count);
        return count;
    };
}

inline std::string_view without_cr(std::string_view field) {
    if (!field.empty() && field.back() == '\r') field.remove_suffix(1);
    return field;
}

// Calls row(fields, count) for every line; fields past Max are counted, not
// kept. The fields are only valid during the call.
template<std::size_t Max, class Row>
void each_tsv_row(std::string_view text, Row& row) {
    std::string_view fields[Max];
    std::size_t count = 0, start = 0;
    const auto finish = [&](std::size_t at) {
        if (count < Max) fields[count] = text.substr(start, at - start);
        ++count;
        start = at + 1;
    };
    const auto mark = [&](std::size_t at) {
        finish(at);
        if (text[at] != '\n') return;
        row(fields, count);
        count = 0;
    };
    std::size_t at = 0;
    const __m128i tab = _mm_set1_epi8('\t'), newline = _mm_set1_epi8('\n');
    for (; at + 16 <= text.size(); at += 16) {
        const auto block = _mm_loadu_si128(reinterpret_cast<const __m128i*>(text.data() + at));
        auto bits = static_cast<unsigned>(_mm_movemask_epi8(
            _mm_or_si128(_mm_cmpeq_epi8(block, tab), _mm_cmpeq_epi8(block, newline))));
        for (; bits; bits &= bits - 1) mark(at + static_cast<std::size_t>(__builtin_ctz(bits)));
    }
    for (; at < text.size(); ++at)
        if (text[at] == '\t' || text[at] == '\n') mark(at);
    if (!count && start >= text.size()) return;
    finish(text.size());
    row(fields, count);
}
template<std::size_t Max, class Row>
void each_tsv_row(const ByteSource& source, Row row) {
    std::vector<char> buffer(1 << 16);
    std::size_t held = 0;
    while (const auto read = source(buffer.data() + held, buffer.size() - held)) {
        const std::string_view text(buffer.data(), held + read);
        const auto end = text.rfind('\n') + 1;
        if (!end && text.size() == buffer.size()) throw std::runtime_error("text row is too long");
        each_tsv_row<Max>(text.substr(0, end), row);
        held = text.size() - end;
        std::memmove(buffer.data(), buffer.data() + end, held);
    }
    each_tsv_row<Max>(std::string_view(buffer.data(), held), row);
}

// First eight bytes as a big-endian number: numeric order is byte order, and
// it identifies every key of up to eight bytes (keys never contain NUL).
inline std::uint64_t leading_bytes(std::string_view text) {
    std::uint64_t value = 0;
    std::memcpy(&value, text.data(), (std::min)(text.size(), sizeof value));
    return __builtin_bswap64(value);
}

// Key/value rows packed into one buffer. Millions of small strings and map
// nodes per host process are what this layout replaces.
class TextRows {
    struct Row { std::uint32_t at; std::uint16_t key, value; };
    std::string bytes_;
    std::vector<Row> rows_;

public:
    std::uint32_t size() const { return static_cast<std::uint32_t>(rows_.size()); }
    std::string_view key(std::uint32_t row) const { return {bytes_.data() + rows_[row].at, rows_[row].key}; }
    std::string_view value(std::uint32_t row) const {
        return {bytes_.data() + rows_[row].at + rows_[row].key, rows_[row].value};
    }
    void push(std::string_view key, std::string_view value) {
        constexpr std::size_t limit = (std::numeric_limits<std::uint16_t>::max)();
        if (key.size() > limit || value.size() > limit ||
            bytes_.size() + key.size() + value.size() > (std::numeric_limits<std::uint32_t>::max)())
            throw std::runtime_error("text row is too long");
        rows_.push_back({static_cast<std::uint32_t>(bytes_.size()),
            static_cast<std::uint16_t>(key.size()), static_cast<std::uint16_t>(value.size())});
        bytes_.append(key).append(value);
    }
    void reserve(std::size_t rows, std::size_t bytes) {
        rows_.reserve(rows);
        bytes_.reserve(bytes);
    }
    void shrink() {
        rows_.shrink_to_fit();
        bytes_.shrink_to_fit();
    }
};

// Row numbers next to each other in an index.
struct RowRange {
    const std::uint32_t *first, *last;

    const std::uint32_t* begin() const { return first; }
    const std::uint32_t* end() const { return last; }
    std::size_t size() const { return static_cast<std::size_t>(last - first); }
    bool empty() const { return first == last; }
};

// The two plain orders of an index; rows with equal fields keep their source order.
struct ByKey {
    static std::string_view field(const TextRows& rows, std::uint32_t row) { return rows.key(row); }
    static bool before(const TextRows&, std::uint32_t a, std::uint32_t b) { return a < b; }
};
struct ByValue {
    static std::string_view field(const TextRows& rows, std::uint32_t row) { return rows.value(row); }
    static bool before(const TextRows&, std::uint32_t a, std::uint32_t b) { return a < b; }
};

// Row numbers sorted by Order::field, then by Order::before. Built on first
// use because most host processes never look anything up.
template<class Order>
class RowIndex {
    std::vector<std::uint32_t> rows_;
    bool built_ = false;

public:
    void clear() {
        if (built_) *this = {};
    }
    const std::vector<std::uint32_t>& build(const TextRows& rows) {
        if (built_) return rows_;
        std::vector<std::pair<std::uint64_t, std::uint32_t>> order(rows.size());
        for (std::uint32_t row = 0; row < rows.size(); ++row)
            order[row] = {leading_bytes(Order::field(rows, row)), row};
        std::sort(order.begin(), order.end(), [&](const auto& a, const auto& b) {
            if (a.first != b.first) return a.first < b.first;
            if (const int compared = Order::field(rows, a.second).compare(Order::field(rows, b.second)))
                return compared < 0;
            return Order::before(rows, a.second, b.second);
        });
        rows_.reserve(order.size());
        for (const auto& entry : order) rows_.push_back(entry.second);
        built_ = true;
        return rows_;
    }
    RowRange find(const TextRows& rows, std::string_view wanted) const {
        const auto* const end = rows_.data() + rows_.size();
        const auto* const first = std::lower_bound(rows_.data(), end, wanted,
            [&](std::uint32_t row, std::string_view value) { return Order::field(rows, row) < value; });
        auto* last = first;
        while (last != end && Order::field(rows, *last) == wanted) ++last;
        return {first, last};
    }
};

// Lazy indexes are shared by every service thread in the host process.
inline std::mutex& row_order_mutex() { static std::mutex mutex; return mutex; }

} // namespace boshiamy
#endif
