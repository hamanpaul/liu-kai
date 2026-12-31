#pragma once

#include <algorithm>
#include <array>
#include <bitset>
#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <string>
#include <string_view>
#include <optional>
#include <utility>

namespace liukai {
using Row = std::uint32_t;
inline constexpr std::string_view alphabet = "',.[]abcdefghijklmnopqrstuvwxyz";
inline constexpr auto symbols = [] {
    std::array<unsigned char,256> a{};
    for (unsigned i=0; i<alphabet.size(); ++i) a[static_cast<unsigned char>(alphabet[i])] = i+1;
    return a;
}();
inline Row symbol_bit(char c) {
    const auto id = symbols[static_cast<unsigned char>(c)];
    return id ? Row(1) << (id-1) : 0;
}

struct Range {
    Row first = 0, end = 0;
    Row size() const { return end-first; }
    bool empty() const { return first==end; }
};

// Windows accepts '?' as a single-key wildcard. Android only enables 'many'.
inline bool wildcard(std::string_view pattern, std::string_view code, char many='*', bool one=true) {
    std::size_t p=0, c=0, star=pattern.npos, retry=0;
    while (c<code.size()) {
        if (p<pattern.size() && pattern[p]==many) { star=p++; retry=c; }
        else if (p<pattern.size() && ((one && pattern[p]=='?') || pattern[p]==code[c])) { ++p; ++c; }
        else if (star!=pattern.npos) { p=star+1; c=++retry; }
        else return false;
    }
    return pattern.find_first_not_of(many,p)==pattern.npos;
}

namespace detail {
using Bytes = const unsigned char*;
inline Row u16(Bytes p) { return Row(p[0]) | Row(p[1])<<8; }
inline Row u32(Bytes p) { return u16(p) | u16(p+2)<<16; }
inline Row pack(std::string_view code) {
    if (code.size()>4) return 0;
    Row key=0;
    for (unsigned char c: code) {
        auto id=symbols[c];
        if (!id) return 0;
        key=(key<<5)|id;
    }
    return key << (5*(4-code.size()));
}
inline unsigned length(Row key) {
    return (key&31) ? 4 : (key&1023) ? 3 : (key&32767) ? 2 : 1;
}
inline std::array<char,5> unpack(Row key) {
    std::array<char,5> s{};
    unsigned length=0;
    for (int shift=15;shift>=0;shift-=5) {
        auto id=(key>>shift)&31;
        if (!id) break;
        s[length++]=alphabet[id-1];
    }
    return s;
}
inline Row checksum(std::string_view bytes) {
    // CRC-32 slicing by sixteen. Check the same bytes, skipping the stored CRC.
    static constexpr auto table=[] {
        std::array<std::array<Row,256>,16> result{};
        for (Row i=0;i<256;++i) {
            Row c=i;
            for (auto& slice:result) {
                for (unsigned j=0;j<8;++j) c=(c>>1)^((c&1)?0xedb88320u:0u);
                slice[i]=c;
            }
        }
        return result;
    }();
    Row result=0xffffffffu;
    for (auto part:{bytes.substr(0,28),bytes.substr(32)}) {
        while (part.size()>=16) {
            const auto p=reinterpret_cast<Bytes>(part.data());
            Row next=0;
            for (unsigned i=0;i<4;++i) {
                const auto word=u32(p+4*i)^(i ? 0 : result);
                const auto slice=&table[12-4*i];
                next^=slice[3][word&255]^slice[2][(word>>8)&255]^slice[1][(word>>16)&255]^slice[0][word>>24];
            }
            result=next;
            part.remove_prefix(16);
        }
        for (unsigned char c:part) result=table[0][(result^c)&255]^(result>>8);
    }
    return ~result;
}
} // namespace detail

// The caller retains the immutable backing bytes. Row ids are section-local.
// The only valid row arguments are ids from this section's ranges.
class Section {
    friend class Index;
    Row n_=0, stride_=6, alphabet_=0, max_length_=0;
    // Empty, one- and two-key prefixes have disjoint packed ids (0, 1..31,
    // 33..1023). Build their masks once while validating the sorted rows.
    std::array<Row,1024> starts_{};
    detail::Bytes records_=nullptr, reverse_=nullptr, buckets_=nullptr, hints_=nullptr;

    // Only the overflow image uses 32-bit row references.
    bool overflow_=false;
    Row reference(detail::Bytes data, Row i) const {
        return overflow_ ? detail::u32(data+4*i) : detail::u16(data+2*i);
    }
    Row bucket(Row i) const { return reference(buckets_,i); }
    Row hint(Row i) const { return detail::u16(hints_+2*i); }
    Row word(Row row) const { return detail::u32(records_+stride_*row); }
    Row suffix(Row row) const { return word(row)>>22; }
    Row value(Row row) const {
        auto p=records_+stride_*row+4;
        return stride_==6 ? detail::u16(p) : detail::u32(p);
    }
    Row full_key(Row row) const {
        Row lo=hint(row/32),hi=1+hint(row/32+1);
        while (lo+1<hi) {
            const auto m=(lo+hi)/2;
            if (bucket(m)<=row) lo=m;
            else hi=m;
        }
        return (lo<<10)|suffix(row);
    }
    Row lower(Row key) const {
        if (key>=1u<<20 || !n_) return n_;
        const auto b=key>>10;
        Row lo=bucket(b),hi=bucket(b+1);
        const auto wanted=key&1023;
        if (!wanted) return lo;
        // Keep the same span on both branches. For an even span the left
        // half can include the already tested midpoint, never a row past hi.
        for (Row span=hi-lo;span;span>>=1) {
            const Row step=(span+1)>>1;
            lo+=suffix(lo+step-1)<wanted ? step : 0;
        }
        return lo;
    }
    // Fixed strides keep the format checks out of the per-row loops.
    template<bool Overflow,Row Stride>
    bool validate() noexcept {
        const auto records=records_,reverse=reverse_;
        const auto word=[records](Row row) { return detail::u32(records+Stride*row); };
        const auto value=[records](Row row) {
            const auto p=records+Stride*row+4;
            return Stride==6 ? detail::u16(p) : detail::u32(p);
        };
        const auto scalar=[](Row v) { return v&(Overflow ? 0x3fffffffu : 0x7fffffffu); };
        // Only one- and two-key codes have an empty suffix and need the bucket.
        const auto code_length=[&](Row row) {
            const auto low=word(row)>>22;
            return low ? 3+Row((low&31)!=0) : Row(detail::length(full_key(row)));
        };
        if (bucket(0)!=0 || bucket(1024)!=n_) return false;
        std::bitset<131072> seen;
        // Check every boundary and hint before using them in a binary search.
        for (Row b=0;b<1024;++b) {
            const auto begin=bucket(b),end=bucket(b+1);
            if (begin>end || end>n_) return false;
            if (begin==end) continue;
            const auto first=b>>5, second=b&31;
            if (!first) return false;
            starts_[0]|=1u<<(first-1);
            if (second) starts_[first]|=1u<<(second-1);
            // One-hot symbol masks. Bit zero marks a missing key.
            Row thirds=0,fourths=0,last=0;
            bool valid=true;
            for (Row i=begin;i<end;++i) {
                if (!(i%32) && hint(i/32)!=b) return false;
                const Row w=word(i),v=value(i);
                const Row low=w>>22,ord=((w>>7)&32767)|((v>>(Overflow ? 30 : 31))<<15),cp=scalar(v);
                if (ord>=n_) return false;
                // Suffix and order share one increasing rank within a bucket.
                const Row rank=low<<17|ord;
                valid&=i==begin || rank>last;
                valid&=!seen[ord] && cp-1<0x10ffff && cp-0xd800>=0x800;
                valid&=!low || low>=32;
                seen[ord]=true;
                last=rank;
                thirds|=1u<<(low>>5);
                fourths|=1u<<(low&31);
            }
            thirds>>=1;fourths>>=1;
            if (!valid || (thirds && !second)) return false;
            if (end==n_ && hint((n_+31)/32)!=b) return false;
            starts_[b]|=thirds;
            alphabet_|=1u<<(first-1)|(second ? 1u<<(second-1) : 0)|thirds|fourths;
            max_length_=std::max(max_length_,Row(fourths ? 4 : thirds ? 3 : second ? 2 : 1));
        }
        // Strictly increasing (text, length, row) also proves a permutation.
        std::uint64_t previous=0;
        bool ordered=true;
        for (Row i=0;i<n_;++i) {
            const auto a=Overflow ? detail::u32(reverse+4*i) : detail::u16(reverse+2*i);
            if (a>=n_) return false;
            const auto rank=std::uint64_t(scalar(value(a)))<<32 | code_length(a)<<20 | a;
            ordered&=rank>previous;
            previous=rank;
        }
        return ordered;
    }
    bool bind(Row descriptor,std::string_view& bytes,bool overflow) noexcept {
        overflow_=overflow;
        if (descriptor & (overflow ? 0x7ffe0000u : 0x7fff0000u)) return false;
        if (overflow && descriptor && !(descriptor>>31)) return false;
        n_=descriptor&131071;
        stride_=(descriptor>>31)?8:6;
        if (!n_) return descriptor==0;
        const Row width=overflow ? 4 : 2;
        const auto size=n_*stride_+width*(n_+1025)+2*((n_+31)/32+1);
        if (size>bytes.size()) return false;
        records_=reinterpret_cast<detail::Bytes>(bytes.data());
        reverse_=records_+n_*stride_;
        buckets_=reverse_+n_*width;
        hints_=buckets_+1025*width;
        if (!(overflow ? validate<true,8>() : stride_==8 ? validate<false,8>() : validate<false,6>())) return false;
        bytes.remove_prefix(size);
        return true;
    }
public:
    Row size() const { return n_; }
    Row alphabet_mask() const { return alphabet_; }
    Row max_length() const { return max_length_; }
    char32_t text(Row row) const { return value(row)&(overflow_ ? 0x3fffffffu : 0x7fffffffu); }
    Row order(Row row) const { return ((word(row)>>7)&32767) | ((value(row)>>(overflow_ ? 30 : 31))<<15); }
    Row frequency(Row row) const { return word(row)&127; }
    Row packed_code(Row row) const { return full_key(row); }
    std::array<char,5> ascii_code(Row row) const { return detail::unpack(full_key(row)); }
    std::string code(Row row) const { return ascii_code(row).data(); }
    Row reverse_row(Row i) const { return reference(reverse_,i); }
    Range exact(std::string_view code) const {
        const auto k=detail::pack(code);
        if (!k || !n_) return {};
        const auto lo=lower(k),limit=bucket((k>>10)+1);
        auto hi=lo;
        while (hi<limit && suffix(hi)==(k&1023)) ++hi;
        return {lo,hi};
    }
    // An assigned key always wins over an assist, even if the UI hides its rows.
    template<class Shown>
    Range typed(std::string_view code, Shown shown) const {
        auto r=exact(code);
        if (!r.empty() || code.size()<2) return r;
        auto at=std::string_view("vrsfwlcb").find(code.back());
        if (at==code.npos) return {};
        r=exact(code.substr(0,code.size()-1));
        auto skip=at+1;
        for (auto i=r.first;i<r.end;++i) {
            if (!shown(i)) continue;
            if (skip==0) return {i,i+1};
            --skip;
        }
        return {};
    }
    Range typed(std::string_view code) const {
        return typed(code,[](Row){return true;});
    }
    Range prefix(std::string_view code) const {
        if (code.empty()) return {0,n_};
        const auto k=detail::pack(code);
        if (!k) return {};
        return {lower(k),lower(k+(1u<<(5*(4-code.size()))))};
    }
    Row next(std::string_view code) const {
        if (code.size()>=4 || !n_) return 0;
        if (code.empty()) return starts_[0];
        const auto k=detail::pack(code);
        if (!k) return 0;
        if (code.size()==1) return starts_[k>>15];
        if (code.size()==2) return starts_[k>>10];
        Row mask=0;
        // Three keys leave just one suffix symbol to collect.
        const auto end=bucket((k>>10)+1);
        const auto base=k&1023;
        for (Row i=lower(k);i<end;) {
            const auto id=suffix(i)-base;
            if (id>31) break;
            if (id) mask|=1u<<(id-1);
            i=end-i>64 && suffix(i+64)==base+id ? lower(k+id+1) : i+1;
        }
        return mask;
    }
    // Android keeps the first code for each scalar, preferring shorter codes.
    template<class Emit>
    void wildcard_shortest(std::string_view pattern, Row limit, Emit emit) const {
        if (!limit) return;
        const auto range=prefix(pattern.substr(0,pattern.find('*')));
        const std::size_t minimum=std::count_if(pattern.begin(),pattern.end(),[](char c){return c!='*';});
        if (minimum>max_length_) return;
        // All codes of one scalar share its first reverse row, even for non-BMP text.
        std::bitset<131072> seen;
        for (Row length=static_cast<Row>(minimum);length<=max_length_;++length) {
            for (auto i=range.first;i<range.end;++i) {
                auto key=full_key(i);
                if (detail::length(key)!=length || !wildcard(pattern,detail::unpack(key).data(),'*',false)) continue;
                const auto id=reverse_lower(text(i));
                if (seen[id]) continue;
                seen[id]=true;
                emit(i,key);
                if (!--limit) return;
            }
        }
    }
private:
    Row reverse_lower(char32_t ch) const {
        Row lo=0,hi=n_;
        while (lo<hi) {
            auto mid=(lo+hi)/2;
            if (text(reverse_row(mid))<ch) lo=mid+1;
            else hi=mid;
        }
        return lo;
    }
public:
    Range reverse(char32_t ch) const {
        const auto lo=reverse_lower(ch);
        auto hi=lo;
        while (hi<n_ && text(reverse_row(hi))==ch) ++hi;
        return {lo,hi};
    }
};

class Index {
    std::array<Section,4> sections_;
    Index() = default;
    bool bind(std::string_view bytes,bool overflow=false) noexcept {
        using namespace detail;
        if (bytes.size()<32 || bytes.substr(0,8)!=(overflow ? "LKAI0002" : "LKAI0001")) return false;
        auto start=reinterpret_cast<Bytes>(bytes.data());
        if (u32(start+24)!=bytes.size()-32 || u32(start+28)!=checksum(bytes)) return false;
        bytes.remove_prefix(32);
        for (unsigned i=0;i<4;++i)
            if (!sections_[i].bind(u32(start+8+4*i),bytes,overflow)) return false;
        return bytes.empty();
    }
public:
    static std::optional<Index> parse(std::string_view bytes) noexcept {
        Index index;
        if (!index.bind(bytes)) return std::nullopt;
        return index;
    }
    static std::optional<Index> parse(std::string&&)=delete;
    static std::optional<Index> parse_overflow(std::string_view bytes) noexcept {
        Index index;
        if (!index.bind(bytes,true)) return std::nullopt;
        return index;
    }
    static std::optional<Index> parse_overflow(std::string&&)=delete;
#ifdef __cpp_exceptions
    explicit Index(std::string_view bytes) {
        if (!bind(bytes)) throw std::invalid_argument("invalid Liu-Kai lookup image");
    }
    Index(std::string&&)=delete;
    const Section& operator[](std::size_t i) const { return sections_.at(i); }
#endif
    const Section* find(std::size_t i) const noexcept {
        return i<sections_.size() ? &sections_[i] : nullptr;
    }
};

#ifdef __cpp_exceptions
// Stable storage for adapters that own a loaded image rather than a mapping.
class Image {
    const std::string bytes_,extra_bytes_;
public:
    const Index index;
    const std::optional<Index> overflow;
    explicit Image(std::string bytes,std::string extra={}):
        bytes_(std::move(bytes)), extra_bytes_(std::move(extra)), index(bytes_),
        overflow(Index::parse_overflow(extra_bytes_)) {}
    Image(const Image&)=delete;
    Image& operator=(const Image&)=delete;
};
#endif
} // namespace liukai
