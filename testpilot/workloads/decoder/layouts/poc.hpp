#pragma once
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#define _WIN32_WINNT 0x0A00
#include <windows.h>
#include <psapi.h>
#include <algorithm>
#include <array>
#include <bitset>
#include <chrono>
#include <cstring>
#include <fstream>
#include <iostream>
#include <map>
#include <numeric>
#include <random>
#include <string>
#include <vector>
#include "dictionary.hpp"

namespace poc {
using namespace std;
using u8 = uint8_t;
using u16 = uint16_t;
using u32 = uint32_t;
using u64 = uint64_t;
using Bytes = const u8 *;
inline void require(bool condition, const char *msg) {
    if (!condition)
        throw runtime_error(msg);
}
constexpr string_view alphabet = "',.[]abcdefghijklmnopqrstuvwxyz";
constexpr array<string_view, 7> names = {"sorted", "prefix", "tight", "mph", "trie", "hint", "tsv"};
enum Kind { Sorted, Prefix, Tight, Mph, Trie, Hint, Tsv };
constexpr array<u8, 256> ids = [] {
    array<u8, 256> t{};
    for (size_t i = 0; i < alphabet.size(); ++i)
        t[u8(alphabet[i])] = i + 1;
    return t;
}();
inline u32 key(string_view x) {
    if (x.empty() || x.size() > 4)
        return 0;
    u32 bits = 0;
    for (unsigned char c : x) {
        if (!ids[c])
            return 0;
        bits = (bits << 5) | ids[c];
    }
    return bits << (20 - x.size() * 5);
}
inline u32 ascii(u32 k) {
    u32 a = 0;
    for (int i = 0; i < 4; ++i) {
        auto x = (k >> (15 - 5 * i)) & 31;
        if (!x)
            break;
        a |= u32(alphabet[x - 1]) << (8 * i);
    }
    return a;
}
inline u32 bytes(string_view x) {
    require(x.size() <= 4, "packed value overflow");
    u32 a = 0;
    for (size_t i = 0; i < x.size(); ++i)
        a |= u32(u8(x[i])) << (8 * i);
    return a;
}
inline u32 utf8(u32 cp) {
    if (cp < 128)
        return cp;
    if (cp < 2048)
        return (192 | (cp >> 6)) | ((128 | (cp & 63)) << 8);
    return (224 | (cp >> 12)) | ((128 | ((cp >> 6) & 63)) << 8) | ((128 | (cp & 63)) << 16);
}
inline u32 scalar(string_view x) {
    size_t i = 0;
    char32_t cp = 0;
    return boshiamy::decode_utf8_scalar(x, i, cp) && i == x.size() ? cp : 0;
}
template <class T> inline T readval(Bytes p) {
    T v;
    memcpy(&v, p, sizeof v);
    return v;
}
inline u32 mix(u32 x) {
    x = (x ^ (x >> 16)) * 0x7feb352dU;
    x = (x ^ (x >> 15)) * 0x846ca68bU;
    return x ^ (x >> 16);
}
// Local experiment: read only images from compile_tables.py. Not a parser for untrusted inputs.
struct Mapped {
    HANDLE h = INVALID_HANDLE_VALUE, map = nullptr;
    Bytes ptr = nullptr;
    u32 length = 0;
    explicit Mapped(const string &name) {
        h = CreateFileA(name.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr,
                        OPEN_EXISTING, 0, nullptr);
        require(h != INVALID_HANDLE_VALUE, "open image");
        length = GetFileSize(h, nullptr);
        map = CreateFileMappingW(h, nullptr, PAGE_READONLY, 0, 0, nullptr);
        require(map != nullptr, "map image");
        ptr = static_cast<Bytes>(MapViewOfFile(map, FILE_MAP_READ, 0, 0, 0));
        require(ptr && length >= 128 && !memcmp(ptr, "LKPOC002", 8) &&
                    !memcmp(ptr + 8, alphabet.data(), 31),
                "image header");
    }
    Mapped(const Mapped &) = delete;
    ~Mapped() {
        if (ptr)
            UnmapViewOfFile(ptr);
        if (map)
            CloseHandle(map);
        if (h != INVALID_HANDLE_VALUE)
            CloseHandle(h);
    }
};
struct Result {
    array<u32, 64> v{};
    u32 n = 0;
    void put(u32 x) {
        if (n >= v.size())
            throw runtime_error("result overflow");
        v[n++] = x;
    }
    u64 digest() const {
        u64 d = n;
        for (u32 i = 0; i < n; ++i)
            d = (d * 0x100000001b3ULL) ^ v[i];
        return d;
    }
    bool operator==(const Result &b) const {
        return n == b.n && equal(v.begin(), v.begin() + n, b.v.begin());
    }
};
template <Kind K> struct View {
    static constexpr bool packed = K == Tight || K == Hint;
    static constexpr u32 stride = packed ? 6 : 8;
    u32 n;
    Bytes rows, rev, aux;
    void init(Bytes base, int s) {
        Bytes h = base + 40 + s * 16;
        n = readval<u32>(h);
        rows = base + readval<u32>(h + 4);
        rev = base + readval<u32>(h + 8);
        aux = base + readval<u32>(h + 12);
    }
    u32 at(u32 i) const { return readval<u32>(rows + i * stride); }
    u32 cp(u32 i) const { return readval<u16>(rows + i * stride + 4); }
    u32 weight(u32 i) const { return at(i) & (packed ? 127 : 255); }
    u32 ord(u32 i) const { return packed ? (at(i) >> 7) & 32767 : readval<u16>(rows + i * stride + 6); }
    u32 boundary(u32 i) const { return readval<u16>(aux + 2 * i); }
    u32 fullkey(u32 i) const {
        if constexpr (!packed)
            return at(i) >> 8;
        // Upper bound over the first two symbols. Empty ranges may repeat.
        u32 lo = 0, hi = 1024;
        if constexpr (K == Hint) {
            lo = boundary(1025 + (i >> 5));
            hi = 1 + boundary(1026 + (i >> 5));
        }
        while (lo + 1 < hi) {
            u32 m = (lo + hi) / 2;
            if (boundary(m) <= i)
                lo = m;
            else
                hi = m;
        }
        return (lo << 10) | (at(i) >> 22);
    }
    u32 comparekey(u32 i) const { return packed ? at(i) >> 22 : at(i) >> 8; }
    u32 slot(u32 k, u32 &end) const {
        u32 lo = 0;
        end = n;
        if constexpr (K == Mph) {
            u32 nb = readval<u16>(aux), m = readval<u16>(aux + 2);
            u32 b = mix(k ^ readval<u32>(aux + 4)) % nb, d = readval<u16>(aux + 8 + 2 * b);
            if (!d)
                return end;
            u32 pos = d & 32768 ? d & 32767 : mix(k ^ (d * 0x9e3779b9U)) % m;
            return readval<u16>(aux + 8 + 2 * (nb + pos));
        }
        if constexpr (K == Trie) {
            u32 idx = 0;
            for (int level = 0; level < 4; ++level) {
                Bytes node = aux + readval<u32>(aux + level * 4) + idx * 6;
                u32 mask = readval<u32>(node), bit = 1U << ((k >> (15 - level * 5)) & 31);
                if (!(mask & bit))
                    return end;
                idx = readval<u16>(node + 4) + u32(bitset<32>(mask & (bit - 1)).count());
            }
            return readval<u16>(aux + readval<u32>(aux + 16) + idx * 2);
        }
        if constexpr (K == Prefix || packed) {
            lo = boundary(k >> 10);
            end = boundary((k >> 10) + 1);
        }
        if constexpr (packed)
            k &= 1023;
        u32 hi = end;
        while (lo < hi) {
            u32 m = (lo + hi) / 2;
            if (comparekey(m) < k)
                lo = m + 1;
            else
                hi = m;
        }
        return lo;
    }
    void forward(string_view code, Result &out) const {
        u32 k = key(code);
        if (!k)
            return;
        u32 end = 0, i = slot(k, end);
        u32 match = packed ? k & 1023 : k;
        // Membership check is mandatory for non-keys in a perfect hash.
        while (i < end && comparekey(i) == match) {
            out.put(utf8(cp(i)));
            ++i;
        }
    }
    void reverse(string_view ch, Result &out) const {
        u32 target = scalar(ch);
        auto row = [&](u32 j) { return readval<u16>(rev + j * 2); };
        u32 lo = 0, hi = n;
        while (lo < hi) {
            u32 m = (lo + hi) / 2;
            if (cp(row(m)) < target)
                lo = m + 1;
            else
                hi = m;
        }
        for (; lo < n && cp(row(lo)) == target; ++lo)
            out.put(ascii(fullkey(row(lo))));
    }
};
template <Kind K> struct Decoder {
    Mapped file;
    array<View<K>, 4> section;
    Decoder(const string &dir, bool) : file(dir + "/" + string(names[K]) + ".bin") {
        require(file.ptr[39] == K, "wrong decoder");
        for (int s = 0; s < 4; s++)
            section[s].init(file.ptr, s);
    }
    void forward(int s, string_view x, Result &out) const { section[s].forward(x, out); }
    void reverse(int s, string_view x, Result &out) const { section[s].reverse(x, out); }
};
template <> struct Decoder<Tsv> {
    boshiamy::Dictionary dict;
    array<const boshiamy::CodeTable *, 4> section{};
    Decoder(const string &path, bool trad) {
        ifstream f(path, ios::binary);
        require(f.good(), "open TSV");
        dict = boshiamy::load_dictionary(boshiamy::source_of(f), trad ? optional<size_t>(0) : nullopt);
        for (int s = 0; s < (trad ? 1 : 4); ++s)
            section[s] = &dict.sections[s].get();
    }
    void forward(int s, string_view x, Result &out) const {
        auto &t = *section[s];
        for (u32 i : t.with_code(x))
            out.put(bytes(t.text(i)));
    }
    void reverse(int s, string_view x, Result &out) const {
        auto &t = *section[s];
        for (u32 i : t.with_text(x))
            out.put(bytes(t.code(i)));
    }
};
} // namespace poc
