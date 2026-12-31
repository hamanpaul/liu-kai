#ifndef BOSHIAMY_KEY_ROUTING_HPP
#define BOSHIAMY_KEY_ROUTING_HPP
#include "engine.hpp"
#include "keyboard_modes.hpp"

/** 按鍵歸不歸輸入法、進到引擎後得到什麼。安裝版（TSF）與免安裝版都用這一份，不可各寫一套。 */
namespace boshiamy::key_routing {

/** Windows 虛擬鍵碼；不引入 windows.h，讓測試在任何平台都能編譯。 */
enum VirtualKey : unsigned {
    kBackspace = 0x08, kTab = 0x09, kEnter = 0x0d, kEscape = 0x1b, kSpace = 0x20, kPageUp = 0x21, kPageDown = 0x22,
    kLeft = 0x25, kUp = 0x26, kDown = 0x28, kFirstOem = 0xba,
};

struct Preferences {
    bool shift_uppercase = false;
    bool shift_lower_symbols = false;
};
struct Press {
    unsigned key = 0;
    bool shift = false, control = false, alt = false, caps = false;
};

/** 組字會用到的字元；數字鍵盤與其他按鍵是 0。 */
inline char input_symbol(unsigned key) {
    const bool typing = (key >= '0' && key <= 'Z') || key >= kFirstOem;
    const char symbol = typing ? printable_ascii(static_cast<int>(key), false, false).value_or(0) : 0;
    return std::string_view("=`\\<").find(symbol) == std::string_view::npos ? symbol : 0;
}

inline std::optional<Key> control_key(unsigned key) {
    static constexpr std::pair<unsigned, Key> table[] = {
        {kSpace, Key::Space}, {kEnter, Key::Enter}, {kBackspace, Key::Backspace}, {kEscape, Key::Escape},
        {kPageUp, Key::PageUp}, {kPageDown, Key::PageDown}, {kUp, Key::Up}, {kDown, Key::Down}};
    for (const auto& [code, action] : table)
        if (code == key) return action;
    return std::nullopt;
}

/** 輸入法是否處理這個按下。english 由呼叫端給，因為主機要求的切換可能還沒套用到 modes。 */
inline bool handles(const Press& press, const Outcome& state, const KeyboardModes& modes, bool english,
                    const Preferences& preferences) {
    const bool active = !state.composition.empty(), listed = !state.candidates.empty();
    if (press.alt) return false;
    if (press.control) return press.key == kSpace && !press.shift && !active;
    if (press.key == kSpace && press.shift) return true;
    if (english) return modes.fullwidth() && printable_ascii(static_cast<int>(press.key), press.shift, false);
    switch (press.key) {
    case kSpace:
    case kEnter:
    case kBackspace:
    case kEscape: return active;
    case kLeft: return !press.shift && state.query_preview;
    case kUp:
    case kDown: return !press.shift && listed && state.query == QueryStage::Homophones;
    case kPageUp:
    case kPageDown: return listed || (active && state.query == QueryStage::None);
    }
    const char symbol = input_symbol(press.key);
    if (symbol >= '0' && symbol <= '9') return active;
    if (symbol == ';' || symbol == '/' || symbol == '-') return active && !press.shift;
    if (symbol == ',' || symbol == '.') return !press.shift || listed || preferences.shift_lower_symbols;
    return symbol != 0;
}

/** 預覽中的字遇到 Tab 或數字：先結束預覽，按鍵本身仍交給應用程式。 */
inline bool finishes_preview(const Outcome& state, unsigned key, bool modified) {
    return state.query_preview && !modified && (key == kTab || (key >= '0' && key <= '9'));
}
inline Outcome finish_preview(Engine& next, unsigned key) {
    return key == kTab ? next.commit_query_preview() : next.key(Key::Escape);
}

/** 一般按鍵在引擎上的結果；呼叫前已確定這個按鍵由輸入法處理。 */
inline Outcome type(Engine& next, const Press& press, const KeyboardModes& modes, const Preferences& preferences,
                    bool observed = false) {
    const int key = static_cast<int>(press.key);
    if (modes.english()) {
        Outcome out = next.snapshot();
        out.commit = fullwidth_utf8(key, press.shift, press.caps);
        return out;
    }
    if (press.shift && press.key >= 'A' && press.key <= 'Z') {
        const std::string roots = next.is_phonetic_input() ? std::string{} : next.snapshot().composition;
        Outcome out = next.key(Key::Escape, false, observed);
        // Shift requests literal English in Chinese mode. CapsLock still controls
        // case; the explicit uppercase preference inverts that base consistently.
        const char literal = *printable_ascii(key, preferences.shift_uppercase, press.caps);
        if (!roots.empty()) out.commit = composition_display(roots) + literal;
        else if (modes.fullwidth()) out.commit = fullwidth_utf8(key, preferences.shift_uppercase, press.caps);
        else out.commit.assign(1, literal);
        return out;
    }
    if (const auto action = control_key(press.key)) return next.key(*action, false, observed);
    return next.key(input_symbol(press.key), press.shift, preferences.shift_lower_symbols, observed);
}

/** 組字中單按 Shift 切換：一般字根照原樣送出，查詢、預覽與日文則取消。 */
inline Key toggle_action(const Outcome& state, bool english) {
    const bool commit_roots = !english && state.mode != Mode::Japanese && state.query == QueryStage::None &&
        state.composition != "'" && !state.query_preview;
    return commit_roots ? Key::Enter : Key::Escape;
}

} // namespace boshiamy::key_routing
#endif
