#pragma once
#include "index.hpp"

namespace liukai {
// Row ids below base.size() always identify the original section. The second
// span follows the first without copying candidate lists on each keystroke.
struct Matches {
    Range first, extra;
    Row size() const { return first.size()+extra.size(); }
    Row operator[](Row i) const {
        return i<first.size() ? first.first+i : extra.first+i-first.size();
    }
};

class Layers {
    const Section* base_;
    const Section* extra_;
    Range offset(Range r) const { return {base_->size()+r.first,base_->size()+r.end}; }
public:
    explicit Layers(const Section& base,const Section* extra=nullptr):base_(&base),extra_(extra) {}
    const Section& base() const { return *base_; }
    Row size() const { return base_->size()+(extra_ ? extra_->size() : 0); }
    Row alphabet_mask() const { return base_->alphabet_mask() | (extra_ ? extra_->alphabet_mask() : 0); }
    Row max_length() const { return extra_ ? std::max(base_->max_length(),extra_->max_length()) : base_->max_length(); }
    char32_t text(Row i) const { return i<base_->size() ? base_->text(i) : extra_->text(i-base_->size()); }
    Row frequency(Row i) const { return i<base_->size() ? base_->frequency(i) : extra_->frequency(i-base_->size()); }
    std::array<char,5> ascii_code(Row i) const {
        return i<base_->size() ? base_->ascii_code(i) : extra_->ascii_code(i-base_->size());
    }
    std::string code(Row i) const { return ascii_code(i).data(); }
    Row next(std::string_view key) const { return base_->next(key) | (extra_ ? extra_->next(key) : 0); }
    bool has_prefix(std::string_view key) const {
        return !base_->prefix(key).empty() || (extra_ && !extra_->prefix(key).empty());
    }
    // For tools enumerating the stable merge, insertion offsets add.
    Range ordered_range(std::string_view key) const {
        const auto a=base_->exact(key);
        const auto b=extra_ ? extra_->exact(key) : Range{};
        return {a.first+b.first,a.end+b.end};
    }
    Matches exact(std::string_view key) const {
        return {base_->exact(key),extra_ ? offset(extra_->exact(key)) : Range{}};
    }
    // An assigned code wins. Only the original table can supply an assist.
    template<class Shown>
    Matches typed(std::string_view key,Shown shown) const {
        auto hits=exact(key);
        if (hits.first.empty()) {
            const auto assist=base_->typed(key,shown);
            if (!assist.empty()) return {assist,{}};
        }
        return hits;
    }
    // Android wildcard results are unique by text, shortest matching key first.
    // Interleave sorted spans within each length, with the base winning ties.
    template<class Emit>
    void wildcard_shortest(std::string_view pattern,Row limit,Emit emit) const {
        if (!extra_) return base_->wildcard_shortest(pattern,limit,emit);
        if (!limit) return;
        const auto prefix=pattern.substr(0,pattern.find('*'));
        const auto a=base_->prefix(prefix), b=extra_->prefix(prefix);
        std::bitset<65536+131072> seen;
        for (Row length=1;length<=max_length();++length) {
            Row i=a.first,j=b.first;
            while (i<a.end || j<b.end) {
                const bool primary=j==b.end || (i<a.end && base_->packed_code(i)<=extra_->packed_code(j));
                const auto key=primary ? base_->packed_code(i) : extra_->packed_code(j);
                const auto row=primary ? i++ : base_->size()+j++;
                if (detail::length(key)!=length || !wildcard(pattern,detail::unpack(key).data(),'*',false)) continue;
                const auto id=reverse(text(row)).first;
                if (seen[id]) continue;
                seen[id]=true;
                emit(row,key);
                if (!--limit) return;
            }
        }
    }
    Range reverse(char32_t cp) const {
        const auto r=base_->reverse(cp);
        return !r.empty() || !extra_ ? r : offset(extra_->reverse(cp));
    }
    Row reverse_row(Row i) const {
        return i<base_->size() ? base_->reverse_row(i) : base_->size()+extra_->reverse_row(i-base_->size());
    }
};
} // namespace liukai
