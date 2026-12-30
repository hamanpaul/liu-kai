// Real product images. Check every original row and all eight assists.
#include "../../../shared/decoder/layers.hpp"
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>

using namespace liukai;
static void check(bool ok) { if (!ok) throw std::runtime_error("layer contract"); }
static std::string read(const char* file) {
    std::ifstream f(file,std::ios::binary);
    check(bool(f));
    return {std::istreambuf_iterator<char>(f),{}};
}
int main(int argc,char** argv) {
    check(argc==3);
    const auto a=read(argv[1]);
    auto b=read(argv[2]);
    const Index base(a);
    const auto extra=Index::parse_overflow(b);
    check(extra && !Index::parse(b) && !Index::parse_overflow(a));
    unsigned rows=0,keys=0,assists=0,new_keys=0,appended=0;
    for (unsigned mode=0;mode<4;++mode) {
        const auto& first=base[mode];
        const auto& second=(*extra)[mode];
        const Layers merged(first,&second);
        for (Row i=0;i<first.size();) {
            const auto key=first.code(i);
            const auto before=first.exact(key);
            const auto now=merged.exact(key);
            check(before.first==i && before.size()==now.first.size() && now.size()<=20);
            for (Row j=0;j<before.size();++j) check(now[j]==i+j && merged.text(now[j])==first.text(i+j));
            for (char suffix:std::string_view("vrsfwlcb")) {
                const auto typed=key+suffix;
                auto prior=first.typed(typed);
                const auto hits=merged.typed(typed,[](Row){return true;});
                if (!prior.empty() && first.exact(typed).empty()) {
                    check(hits.size()==1 && hits[0]==prior.first);
                    ++assists;
                }
            }
            ++keys;
            rows+=before.size();
            i=before.end;
        }
        for (Row i=0;i<second.size();) {
            const auto key=second.code(i);
            const auto hits=merged.exact(key);
            check(hits.size()<=20 && !hits.extra.empty() && hits.extra.first==first.size()+i);
            if (hits.first.empty()) {
                check(first.typed(key).empty());
                ++new_keys;
            } else ++appended;
            for (Row j=0;j<hits.extra.size();++j) {
                const auto row=hits[hits.first.size()+j];
                check(merged.text(row)==second.text(i+j) && merged.code(row)==key);
                const auto cp=merged.text(row);
                const auto codes=merged.reverse(cp);
                check(!codes.empty() && (merged.reverse_row(codes.first)<first.size())==!first.reverse(cp).empty());
            }
            for (std::size_t j=0;j<key.size();++j)
                check(merged.has_prefix(key.substr(0,j)) && (merged.next(key.substr(0,j))&symbol_bit(key[j])));
            i+=hits.extra.size();
        }
    }
    check(rows==71897 && new_keys && appended && assists);
    b.back()^=1;
    check(!Index::parse_overflow(b));
    std::cout << "base_rows=" << rows << " base_keys=" << keys << " assists=" << assists
              << " extra_only_keys=" << new_keys << " appended_keys=" << appended << '\n';
}
