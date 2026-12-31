// 同一串按鍵分別送進安裝版（真正的 TSF 服務）與免安裝版，逐鍵比對吃鍵、出字、組字、候選、提示與模式。
// 用法：portable_parity_tests <結果.json>；字表放在執行檔旁邊，不註冊輸入法，也不攔截鍵盤。
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <msctf.h>
#include "../tsf/service.cpp"
#include "../portable/session.hpp"
#include "tsf_test_manager.hpp"

#include <fstream>
#include <iostream>
#include <random>

namespace {
#define CHECK(x) do { if (!(x)) { std::cerr << #x << " line " << __LINE__ << '\n'; return 1; } } while (0)
namespace com = boshiamy::com;
using boshiamy::com::Ref;
using boshiamy::load_engine_from;
using boshiamy::portable::KeyEvent;
using boshiamy::portable::Session;

struct Tap {
    unsigned key;
    bool shift = false, control = false, caps = false;
    int repeats = 0;
};

/** 文件全文；兩版送出的文字都累積在這裡比對。 */
std::wstring read_all(ITfContext* context, TfClientId client) {
    std::wstring value;
    const auto read = com::edit_session([&](TfEditCookie cookie) {
        Ref<ITfRange> start, end;
        HRESULT hr = context->GetStart(cookie, start.out());
        if (SUCCEEDED(hr)) hr = context->GetEnd(cookie, end.out());
        if (SUCCEEDED(hr)) hr = start->ShiftEndToRange(cookie, end, TF_ANCHOR_END);
        std::vector<wchar_t> buffer(65536);
        ULONG count = 0;
        if (SUCCEEDED(hr)) hr = start->GetText(cookie, 0, buffer.data(), buffer.size(), &count);
        if (SUCCEEDED(hr)) value.assign(buffer.data(), count);
        return hr;
    });
    HRESULT session = E_FAIL;
    context->RequestEditSession(client, read, TF_ES_SYNC | TF_ES_READ, &session);
    return value;
}

bool same(const boshiamy::Outcome& a, const boshiamy::Outcome& b) {
    const auto rows = [](const auto& x, const auto& y) {
        return std::equal(x.begin(), x.end(), y.begin(), y.end(), [](const auto& p, const auto& q) {
            return p.text == q.text && p.reverse_code == q.reverse_code;
        });
    };
    return a.composition == b.composition && a.hint == b.hint && a.hint_kind == b.hint_kind && a.mode == b.mode &&
        a.query == b.query && a.page == b.page && a.query_preview == b.query_preview &&
        a.candidate_selection == b.candidate_selection && rows(a.candidates, b.candidates);
}

std::vector<Tap> typed(std::string_view text) {
    std::vector<Tap> taps;
    for (const char c : text) switch (c) {
    case '*': taps.back().repeats = 2; break; // 前一個鍵按住不放。
    case ' ': taps.push_back({VK_SPACE}); break;
    case '#': taps.push_back({VK_RETURN}); break;
    case '~': taps.push_back({VK_BACK}); break;
    case '%': taps.push_back({VK_ESCAPE}); break;
    case '>': taps.push_back({VK_NEXT}); break;
    case '<': taps.push_back({VK_PRIOR}); break;
    case '!': taps.push_back({VK_DOWN}); break;
    case '^': taps.push_back({VK_UP}); break;
    case '&': taps.push_back({VK_LSHIFT}); break; // 單按 Shift。
    case '=': taps.push_back({VK_TAB}); break;
    case '\'': taps.push_back({VK_OEM_7}); break;
    case ';': taps.push_back({VK_OEM_1}); break;
    case ',': taps.push_back({VK_OEM_COMMA}); break;
    case '.': taps.push_back({VK_OEM_PERIOD}); break;
    case '/': taps.push_back({VK_OEM_2}); break;
    case '-': taps.push_back({VK_OEM_MINUS}); break;
    case '[': taps.push_back({VK_OEM_4}); break;
    case ']': taps.push_back({VK_OEM_6}); break;
    default:
        if (c >= 'A' && c <= 'Z') taps.push_back({static_cast<unsigned>(c), true});
        else taps.push_back({static_cast<unsigned>(c >= 'a' ? c - 'a' + 'A' : c)});
    }
    return taps;
}

std::vector<Tap> random_taps(unsigned seed, int count) {
    static constexpr unsigned others[] = {VK_SPACE, VK_SPACE, VK_SPACE, VK_RETURN, VK_BACK, VK_ESCAPE, VK_NEXT,
        VK_PRIOR, VK_UP, VK_DOWN, VK_LEFT, VK_TAB, VK_LSHIFT, VK_RSHIFT, VK_OEM_1, VK_OEM_7, VK_OEM_7, VK_OEM_COMMA,
        VK_OEM_PERIOD, VK_OEM_2, VK_OEM_4, VK_OEM_6, VK_OEM_MINUS, VK_OEM_PLUS, VK_OEM_3, VK_OEM_5, VK_NUMPAD1,
        VK_HOME, VK_DELETE, VK_F5};
    std::mt19937 random(seed);
    const auto below = [&](unsigned n) { return static_cast<unsigned>(random() % n); };
    std::vector<Tap> taps;
    while (static_cast<int>(taps.size()) < count) {
        const unsigned kind = below(20);
        Tap tap{kind < 11 ? 'A' + below(26) : kind < 13 ? '0' + below(10)
                                                        : others[below(static_cast<unsigned>(std::size(others)))]};
        if (tap.key != VK_LSHIFT && tap.key != VK_RSHIFT) {
            tap.shift = below(12) == 0;
            tap.control = below(40) == 0;
            tap.repeats = below(25) == 0 ? 2 : 0;
        }
        tap.caps = below(30) == 0;
        taps.push_back(tap);
    }
    return taps;
}

/** 測試只讀安裝版的引擎狀態；明確具現化可以取得私有成員，不必為測試放寬正式程式。 */
auto engine_member();
template <auto Member> struct Reveal {
    friend auto engine_member() { return Member; }
};
template struct Reveal<&Service::engine>;

class Pair {
public:
    Pair(ITfThreadMgr* manager, TfClientId client, const boshiamy::Settings& settings, const std::filesystem::path& path)
        : manager_(manager), client_(client), adapter_(manager, client),
          session_(*load_engine_from(dll_directory(), [] { return std::filesystem::path{}; }), settings) {
        settings.save(path);
        TfEditCookie cookie = 0;
        ready_ = SUCCEEDED(manager->CreateDocumentMgr(document_.out())) &&
            SUCCEEDED(document_->CreateContext(client, 0, nullptr, context_.out(), &cookie)) &&
            SUCCEEDED(document_->Push(context_)) && SUCCEEDED(manager->SetFocus(document_));
        service_ = com::adopt(new Service([](const std::filesystem::path&) { return S_OK; }, path));
        ready_ = ready_ && service_->ActivateEx(adapter_.get(), client, TF_TMAE_UIELEMENTENABLEDONLY) == S_OK;
    }
    ~Pair() {
        if (service_) service_->Deactivate();
        service_.reset();
        if (document_) document_->Pop(TF_POPF_ALL);
    }
    bool ready() const { return ready_; }
    void set_mode(boshiamy::Mode mode) {
        tap({VK_ESCAPE});
        tap({VK_ESCAPE});
        service_->menu_command(static_cast<boshiamy::MenuCommand>(
            static_cast<UINT>(boshiamy::MenuCommand::Traditional) + static_cast<UINT>(mode)));
        service_->menu_command(boshiamy::MenuCommand::Chinese);
        session_.set_mode(mode);
        session_.set_english(false);
    }
    /** 一次完整的按放，含修飾鍵與按住不放的重複；兩版不同時回傳 false。 */
    bool tap(const Tap& tap) {
        const bool is_shift = tap.key == VK_LSHIFT || tap.key == VK_RSHIFT;
        if (is_shift) return down(tap.key, tap) && up(tap.key, tap);
        const Tap bare{tap.key, false, false, tap.caps}, controlled{tap.key, false, tap.control, tap.caps};
        if (tap.control && !down(VK_LCONTROL, bare)) return false;
        if (tap.shift && !down(VK_LSHIFT, controlled)) return false;
        for (int i = 0; i <= tap.repeats; ++i)
            if (!down(tap.key, tap, i > 0)) return false;
        return up(tap.key, tap) && (!tap.shift || up(VK_LSHIFT, tap)) && (!tap.control || up(VK_LCONTROL, tap));
    }
    unsigned events = 0, commits = 0, eaten = 0;

private:
    Ref<ITfThreadMgr> manager_;
    TfClientId client_;
    TsfTestManager adapter_;
    Session session_;
    Ref<ITfDocumentMgr> document_;
    Ref<ITfContext> context_;
    Ref<Service> service_;
    std::string sent_;
    bool ready_ = false;

    static WPARAM message_key(unsigned key) {
        return key == VK_LSHIFT || key == VK_RSHIFT ? VK_SHIFT : key == VK_LCONTROL ? VK_CONTROL : key;
    }
    static LPARAM message_flags(unsigned key, bool repeated) {
        const LPARAM scan = key == VK_LSHIFT ? 0x2a : key == VK_RSHIFT ? 0x36 : 0;
        return scan << 16 | 1 | (repeated ? 1 << 30 : 0);
    }
    bool down(unsigned key, const Tap& state, bool repeated = false) {
        const bool shift = state.shift || key == VK_LSHIFT || key == VK_RSHIFT;
        const bool control = state.control || key == VK_LCONTROL;
        const auto flags = message_flags(key, repeated);
        BOOL tested = FALSE, taken = FALSE;
        service_->test_key_down_for_state(context_, message_key(key), flags, shift, control, false, &tested);
        if (tested) service_->key_down_for_state(context_, message_key(key), shift, control, false, &taken,
                                                 state.caps, flags);
        // 攔截鍵盤時，修飾鍵自己的狀態還是按下之前的樣子。
        KeyEvent event{key, true, state.shift, state.control, false, false, state.caps, repeated};
        const auto reaction = session_.handle(event);
        return agree(key, "down", reaction, (taken != FALSE) == reaction.eaten);
    }
    bool up(unsigned key, const Tap& state) {
        const auto flags = message_flags(key, true) | static_cast<LPARAM>(1u << 31);
        BOOL tested = FALSE, taken = FALSE;
        service_->OnTestKeyUp(context_, message_key(key), flags, &tested);
        if (tested) service_->OnKeyUp(context_, message_key(key), flags, &taken);
        // 放開是否吃掉的理由不同：安裝版只擋切換，免安裝版要讓按放成對，所以這裡不比。
        KeyEvent event{key, false, state.shift && key != VK_LSHIFT, false, false, false, state.caps};
        return agree(key, "up", session_.handle(event), true);
    }
    bool agree(unsigned key, const char* edge, const boshiamy::portable::Reaction& reaction, bool same_eaten) {
        ++events;
        commits += !reaction.commit.empty();
        eaten += reaction.eaten;
        sent_ += reaction.commit;
        const auto& theirs = ((*service_).*engine_member())->snapshot();
        const auto& ours = session_.outcome();
        const auto& bar = service_->language_bar_item()->display_state();
        const auto text = read_all(context_, client_);
        const auto expected = to_wide(sent_ + boshiamy::composition_display(ours.composition));
        const bool matched = same_eaten && same(theirs, ours) && text == expected &&
            bar.english == session_.modes().english() && bar.fullwidth == session_.modes().fullwidth();
        // 文件只留最近的內容，長時間重播才不會愈讀愈慢；組字中不能清。
        if (matched && ours.composition.empty() && sent_.size() > 600) clear_document();
        if (!matched)
            std::cerr << "mismatch after " << events << " events: key " << key << ' ' << edge << " same_eaten "
                      << same_eaten << "\n  tsf  [" << theirs.composition << "] hint [" << theirs.hint << "] rows "
                      << theirs.candidates.size() << " english " << bar.english << "\n  ours ["
                      << ours.composition << "] hint [" << ours.hint << "] rows " << ours.candidates.size()
                      << " english " << session_.modes().english() << " commit [" << reaction.commit << "]\n  text "
                      << text.size() << " expected " << expected.size() << '\n';
        return matched;
    }
    void clear_document() {
        const auto clear = com::edit_session([&](TfEditCookie cookie) {
            Ref<ITfRange> start, end;
            context_->GetStart(cookie, start.out());
            context_->GetEnd(cookie, end.out());
            start->ShiftEndToRange(cookie, end, TF_ANCHOR_END);
            return start->SetText(cookie, 0, L"", 0);
        });
        HRESULT session = E_FAIL;
        context_->RequestEditSession(client_, clear, TF_ES_SYNC | TF_ES_READWRITE, &session);
        sent_.clear();
    }
};
} // namespace

int wmain(int argc, wchar_t** argv) {
    CHECK(argc == 2);
    SetConsoleOutputCP(CP_UTF8);
    const auto directory = dll_directory();
    // 診斷資料只寫在測試目錄，不碰使用者的設定。
    CHECK(SetEnvironmentVariableW(L"LOCALAPPDATA", (directory / L"local").c_str()));
    CHECK(load_engine_from(directory, [] { return std::filesystem::path{}; }) != nullptr);
    CHECK(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED) == S_OK);
    unsigned events = 0, commits = 0, eaten = 0;
    {
        Ref<ITfThreadMgr> manager;
        CHECK(CoCreateInstance(CLSID_TF_ThreadMgr, nullptr, CLSCTX_INPROC_SERVER, IID_ITfThreadMgr,
                               reinterpret_cast<void**>(manager.out())) == S_OK);
        Ref<ITfThreadMgrEx> extended;
        CHECK(com::query(manager, IID_ITfThreadMgrEx, extended) == S_OK);
        TfClientId client = 0;
        CHECK(extended->ActivateEx(&client, TF_TMAE_NOACTIVATETIP | TF_TMAE_UIELEMENTENABLEDONLY) == S_OK);

        static constexpr std::string_view scripts[] = {
            "a oek ", "av ar as ", "abcdefghijklmnop#", "ab~~~a ", "ab%a ", "a>< ", "a1a2", "'a !!^#", "'a 1", "'oek a ",
            "';vu8 !#", "';vu83", "';vu4 ", "';vu8 =", "'a =", "'a a ", "'a 5", "ab&&", "'&&", "'a &&", "';vu&&", "a&&a ",
            "aBa ", "A", "&abc&a ", "zzzzz #", ",,c a ,,j a ,,ct a ,,sp a ,,t a ", ",.[]'", "a;/-", ". , ", "';vu83*",
            "';u4*", "';u4*2", "';u *", "';u * 3", "';vu8 * #", "a*~*", "'a *", "ab *"};
        const auto path = directory / L"settings.conf";
        for (int variant = 0; variant < 6; ++variant) {
            boshiamy::Settings settings;
            settings.inherit_system = false;
            settings.default_english = variant == 1;
            settings.default_language = variant == 2 ? boshiamy::Mode::Japanese : boshiamy::Mode::Traditional;
            settings.shift_toggle = variant != 3;
            settings.show_extensions = variant != 4;
            settings.shift_uppercase = variant == 1 || variant == 5;
            settings.shift_lower_symbols = variant == 2 || variant == 5;
            settings.speed_hint_only = variant == 3 || variant == 5;
            settings.reverse_mode = static_cast<boshiamy::ReverseMode>(variant % 4);
            Pair pair(manager, client, settings, path);
            CHECK(pair.ready());
            for (const auto mode : {boshiamy::Mode::Traditional, boshiamy::Mode::Simplified,
                                    boshiamy::Mode::TradToSimplified, boshiamy::Mode::Japanese, boshiamy::Mode::Fast}) {
                for (const auto script : scripts) {
                    pair.set_mode(mode);
                    for (const Tap& tap : typed(script)) {
                        if (pair.tap(tap)) continue;
                        std::cerr << "variant " << variant << " mode " << static_cast<int>(mode) << " script " << script
                                  << '\n';
                        return 1;
                    }
                }
                pair.set_mode(mode);
                const unsigned seed = 1000u * variant + static_cast<unsigned>(mode);
                for (const Tap& tap : random_taps(seed, 700)) {
                    if (pair.tap(tap)) continue;
                    std::cerr << "variant " << variant << " seed " << seed << '\n';
                    return 1;
                }
            }
            events += pair.events;
            commits += pair.commits;
            eaten += pair.eaten;
        }
        CHECK(manager->Deactivate() == S_OK);
    }
    CoUninitialize();
    CHECK(events > 0 && commits > 0 && eaten > 0);
    std::ofstream out{std::filesystem::path(argv[1])};
    out << "{\"events\":" << events << ",\"commits\":" << commits << ",\"eaten\":" << eaten << ",\"verified\":1}\n";
    out.close();
    CHECK(out);
    return 0;
}
