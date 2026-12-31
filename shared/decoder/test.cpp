#include "index.hpp"
#include "formula.hpp"
#include "primary.hpp"
#include <algorithm>
#include <array>
#include <cassert>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>

using namespace liukai;
static std::string read(const char* path) {
    std::ifstream f(path, std::ios::binary);
    assert(f);
    return {std::istreambuf_iterator<char>(f), {}};
}
static void reject(const std::string& data) {
    assert(!Index::parse(data));
    try { Index index(data); (void)index; }
    catch (const std::invalid_argument&) {return;}
    throw std::logic_error("invalid image accepted");
}
static void reseal(std::string& data) {
    auto crc=detail::checksum(data);
    for (unsigned i=0;i<4;++i) data[28+i]=static_cast<char>(crc>>(i*8));
}
static void check_checksum(std::string_view data) {
    // Every block remainder must match the plain bitwise CRC-32.
    for (std::size_t size=32;size<=data.size() && size<32+50;++size) {
        Row expected=0xffffffffu;
        for (std::size_t i=0;i<size;++i) {
            if (i>=28 && i<32) continue;
            expected^=static_cast<unsigned char>(data[i]);
            for (unsigned j=0;j<8;++j) expected=(expected>>1)^((expected&1)?0xedb88320u:0u);
        }
        assert(detail::checksum(data.substr(0,size))==~expected);
    }
}
static void reject_resealed(std::string data) {
    reseal(data);
    reject(data);
}
static void check_lower(std::string data, Row buckets) {
    // Regroup the fixture's 11 compact rows into its first and last buckets.
    // These key lengths preserve the reverse order of 星, 河 and 海.
    const std::array<std::string_view,11> codes{
        "'[.]", "'[a", "'[a", "'[e", "'[y", "zza", "zza", "zzbg", "zzk", "zzzz", "zzzz"};
    auto put16=[&](Row offset, Row value) {
        data[offset]=static_cast<char>(value);
        data[offset+1]=static_cast<char>(value>>8);
    };
    for (Row i=0;i<codes.size();++i) {
        const auto offset=32+6*i+2;
        put16(offset,(data[offset]&63) | ((detail::pack(codes[i])&1023)<<6));
    }
    for (Row b=(detail::pack(codes.front())>>10)+1;b<1024;++b)
        put16(buckets+2*b,5);
    reseal(data);
    const Index index(data);
    // Check insertion points even for empty ranges, including the gap between buckets.
    for (std::string_view key:{"'['","'[.]","'[a","'[b","'[e","'[y","'[z","xab",
                              "zz'","zza","zzb","zzbg","zzh","zzk","zzzy","zzzz"}) {
        const auto bounds=std::equal_range(codes.begin(),codes.end(),key);
        const auto actual=index[0].exact(key);
        assert(actual.first==static_cast<Row>(bounds.first-codes.begin()));
        assert(actual.end==static_cast<Row>(bounds.second-codes.begin()));
    }
    const auto prefix=index[0].prefix("zzb");
    assert(prefix.first==7 && prefix.end==8);
    assert(index[0].next("zzb")==symbol_bit('g'));
}
static void check_terminal() {
    using formula::Point;
    using formula::terminal;
    auto check = [](char key, std::vector<Point> path) {
        for (double scale : {0.25, 1., 4.}) {
            std::vector<Point> dense;
            for (const auto& p : path) {
                Point q{scale*p.x+27, scale*p.y-32};
                if (!dense.empty())
                    dense.push_back({(dense.back().x+q.x)/2, (dense.back().y+q.y)/2});
                dense.push_back(q);
                dense.push_back(q);
            }
            assert(terminal(dense,'?') == key);
        }
        assert(terminal(path,'?') == key);
        for (char relation : std::string_view("ojx")) assert(terminal(path, relation) == relation);
    };
    // Upward-positive. Neither a short hook nor its length changes a vertical stem.
    check('i', {{0,100},{0,0},{-10,7}});
    check('i', {{0,100},{1,53},{2,0},{-7,12}});
    check('l', {{0,100},{0,0},{70,0},{70,12}});
    check('l', {{0,100},{0,0},{38,0}});
    check('k', {{0,100},{0,68},{45,68},{45,0}});
    check('y', {{0,100},{50,100},{50,0},{40,8}});
    check('y', {{0,100},{70,100},{25,25}});
    check('e', {{0,0},{35,25}});
    check('?', {{0,100},{60,0}});
    check('?', {{0,100},{-60,0}});
    check('?', {{0,0},{0,0}});
    check('?', {{0,100},{60,100},{60,50},{0,50},{0,0},{60,0}});
    check('?', {});
    assert(terminal({{0,100},{50,0}}, 'a') == 'a');
    assert(terminal({{0,100},{0,0},{70,0},{70,10}}, 'n') == 'l');
    // An unresolved curved sweep keeps the original hook evidence. A proven
    // relationship to a different stroke still overrides that heuristic.
    const std::vector<Point> curved{{0,80},{50,90},{10,40},{20,0},{80,20}};
    assert(terminal(curved, 'l', 'n') == 'l');
    assert(terminal(curved, 'l', 'j') == 'j');
    assert(terminal(curved, 'l', 'x') == 'x');
    assert(terminal(curved, 'l', 'o') == 'o');
}

static void check_primary() {
    using formula::primary;
    for (char tail : std::string_view("aeijklnopxy")) {
        assert(primary(U'甲',"z",tail,'x','y',false)==std::string("z")+tail);
        assert(primary(U'甲',"az",'z',tail,'y',false)==std::string("az")+tail);
        assert(primary(U'甲',"az",'?','z',tail,false)==std::string("az")+tail);
        assert(primary(U'甲',"az",tail,'x','y',true)=="azo");
    }
    const std::u32string_view digits=U"〇一二三四五六七八九十";
    const std::string_view keys="oersfwlcbkj";
    for (std::size_t i=0;i<digits.size();++i) {
        assert(primary(digits[i],"?",'z','?','?',true)==std::string(1,keys[i]));
        assert(primary(digits[i],"",'a','e','i',false)==std::string(1,keys[i]));
        const auto parts=std::string("z")+keys[i];
        assert(primary(U'甲',parts,'x','?','?',false)==parts+"x");
    }
    for (char invalid : std::string_view("z?0A"))
        assert(primary(U'甲',"ab",invalid,invalid,invalid,false).empty());
    for (const char* invalid : {"","?","a?","?a","A","a1","?bcd","ab?d","abcd?"})
        assert(primary(U'甲',invalid,'a','e','i',true).empty());
    assert(primary(U'甲',"abc",'?','?','?',true)=="abc");
    assert(primary(U'甲',"abcdez",'a','e','i',true)=="abcz");
    assert(primary(U'甲',"ta",'a','e','o',false)=="taa");
    assert(primary(U'甲',"ta",'?','e','o',false)=="tae");
    assert(primary(U'甲',"ta",'?','z','o',false)=="tao");
    assert(primary(U'甲',"ta",'a','e','o',true)=="tao");
    const std::vector<formula::Point> folded{{0,100},{0,0},{70,0},{70,10}};
    assert(primary(U'甲',"ta",'?','?','n',false,folded)=="tal");
    assert(primary(U'甲',"ta",'?','?','x',false,folded)=="tax");
    assert(primary(U'甲',"ta",'?','?','l',false,folded,'j')=="taj");
    assert(primary(U'甲',"ta",'?','e','n',false,folded)=="tae");
    assert(primary(U'甲',"ta",'a','e','n',false,folded)=="taa");
    assert(primary(U'甲',"ta",'?','?','n',true,folded)=="tao");
    assert(primary(U'三',"ta",'?','?','n',false,folded)=="s");
    assert(primary(U'甲',"tac",'?','?','n',false,folded)=="tac");
}
int main(int argc, char** argv) {
    assert(argc == 2);
    using namespace formula;
    check_terminal();
    check_primary();
    assert(compose("v",'e') == "ve");
    assert(expand("v",0,"pyy",'e') == "pyy");
    assert(expand("av",1,"pyy",'e') == "apyy");
    assert(expand("abcde",3,"xx",'e').empty());
    assert(expand("abcde",4,"xy",'e') == "abcy");
    assert(expand("x",1,"xy",'e').empty());
    assert(compose("e",'e',true) == "e");
    assert(compose("ab",'j') == "abj");
    assert(compose("abc",0) == "abc");
    assert(compose("abcd",'x') == "abcd");
    assert(compose("abcde",'x') == "abce");
    assert(compose("abc??z",0) == "abcz");
    for (const char *invalid : {"?bcdz", "a?cdz", "ab?dz", "abcd?"})
        assert(compose(invalid,'x').empty());
    assert(compose("ab",0).empty() && compose("",'o').empty());
    auto bytes = read(argv[1]);
    // Include every trailing byte count and ensure the stored CRC is skipped.
    for (std::size_t n=32;n<48;++n) {
        Row crc=0xffffffffu;
        for (std::size_t i=0;i<n;++i) {
            if (i>=28 && i<32) continue;
            crc^=static_cast<unsigned char>(bytes[i]);
            for (unsigned j=0;j<8;++j) crc=(crc>>1)^((crc&1)?0xedb88320u:0u);
        }
        assert(detail::checksum(std::string_view(bytes).substr(0,n))==~crc);
    }
    const Index index(bytes);
    auto& t = index[0];
    assert(t.size() == 11);
    const auto x = t.exact("x");
    assert(x.size() == 3);
    assert(t.text(x.first) == U'星' && t.order(x.first) == 1 && t.frequency(x.first) == 30);
    assert(t.text(x.first+1) == U'河' && t.text(x.first+2) == U'雲');
    assert(t.text(t.exact("'[.]").first) == U'。');
    assert(t.text(t.exact("zzzz").first) == U'天');
    assert(t.exact("x").first != t.exact("xv").first);
    assert(t.exact("").empty() && t.exact("X").empty() && t.exact("xxxxx").empty());
    assert(t.next("")==(symbol_bit('x')|symbol_bit('z')|symbol_bit('\'')));
    assert(t.next("z")==(symbol_bit('z')|symbol_bit('\'')));
    assert(t.next("zz")==symbol_bit('z') && t.next("zzz")==symbol_bit('z'));
    assert(!t.next("zzy") && !t.next("zz'")); // The next row belongs to zzz.
    assert(t.next("xa")==symbol_bit('z') && !t.next("xay") && !t.next("xaz"));
    assert(t.next("xr")==symbol_bit('a') && !t.next("xra") && !t.next("xrb"));
    assert(t.next("'[")==symbol_bit('.') && t.next("'[.")==symbol_bit(']'));
    assert(!t.next("xv") && !t.next("zzzz") && !t.next("a") && !t.next("X"));
    assert(!t.next("a.") && !t.next("x?") && !t.next("\xff"));
    assert(!Section{}.next("") && !Section{}.next("z"));
    assert(!Section{}.next("zz") && !Section{}.next("zzz"));
    assert(t.prefix("x").size() == 7 && t.prefix("xr").size() == 1);
    assert(t.prefix("").size()==11 && t.prefix("x#").empty());
    assert(t.next("x") == (symbol_bit('a')|symbol_bit('r')|symbol_bit('v')|symbol_bit('z')));
    assert(t.next("zzzz") == 0 && t.next("xx") == 0);
    const auto keys = t.reverse(U'海');
    assert(keys.size()==2 && t.code(t.reverse_row(keys.first))=="z");
    assert(t.code(t.reverse_row(keys.first+1))=="xz" && t.reverse(U'雁').empty());
    assert(t.exact("xr").empty());
    assert(t.text(t.typed("xr").first)==U'雲' && t.typed("xv").first==t.exact("xv").first);
    assert(t.typed("xs").empty() && t.typed("xx").empty() && t.typed("v").empty());
    assert(t.typed("xr",[&](auto i){return t.text(i)!=U'河';}).empty());
    auto matches=[&](std::string_view pattern,Row limit) {
        std::vector<Row> result;
        t.wildcard_shortest(pattern,limit,[&](Row row,Row packed) {
            assert(packed==detail::pack(t.code(row)));
            result.push_back(row);
        });
        return result;
    };
    assert(matches("*",0).empty());
    assert(matches("xxxxx",1).empty());
    const auto hits=matches("*z",3);
    assert(hits.size()==3 && t.code(hits[0])=="z" && t.code(hits[1])=="xaz" && t.code(hits[2])=="zzzz");
    assert(index[1].text(index[1].exact("x").first)==U'云');
    assert(index[2].text(index[2].exact(".").first)==U'齿');
    const auto pair=index[3].reverse(U'𠮷');
    assert(pair.size()==2 && index[3].code(index[3].reverse_row(pair.first))=="a");
    assert(index[3].frequency(index[3].reverse_row(pair.first+1))==127);
    assert(wildcard("x*z","xz") && wildcard("x*z","xaz") && !wildcard("x?z","xz"));
    assert(wildcard("x?z","xaz") && !wildcard("x?z","xaz",'*',false));
    assert(wildcard("**","x") && !wildcard("xx","x"));
    for (auto n: {0u, 7u, 20u, 31u, 32u, unsigned(bytes.size()-1)}) reject(bytes.substr(0,n));
    for (auto n: {0u, 8u, 24u, 28u, 32u, unsigned(bytes.size()-1)}) {
        auto bad=bytes; bad[n]^=1; reject(bad);
    }
    // A correct checksum alone cannot authorize out-of-bounds indices or invalid text.
    const auto reverse=32+6*t.size(), buckets=reverse+2*t.size();
    check_lower(bytes,buckets);
    for (auto n: {10u,reverse,buckets,buckets+2048u,buckets+2050u}) {
        auto bad=bytes; bad[n]=static_cast<char>(255); reject_resealed(bad);
    }
    check_checksum(bytes);
    // Every row must appear exactly once in each order.
    auto repeated=bytes;
    repeated.replace(reverse+2,2,repeated,reverse,2);
    reject_resealed(repeated);
    auto surrogate=bytes;
    surrogate[37]=static_cast<char>(0xd8);
    reject_resealed(surrogate);
    std::cout<<"shared decoder tests passed\n";
}
