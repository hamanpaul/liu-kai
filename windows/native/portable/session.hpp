#ifndef BOSHIAMY_PORTABLE_SESSION_HPP
#define BOSHIAMY_PORTABLE_SESSION_HPP
#include "../key_routing.hpp"
#include "../settings.hpp"
#include "../shift_toggle.hpp"

#include <bitset>

namespace boshiamy::portable {

/** 一個實體按鍵事件；修飾鍵是事件發生當下的狀態。 */
struct KeyEvent {
    unsigned key = 0;
    bool down = true;
    bool shift = false, control = false, alt = false, windows = false, caps = false;
    bool repeated = false;         // 按住不放的重複按下。
    bool other_shift_down = false; // 只有 Shift 事件會用到。
};

struct Reaction {
    bool eaten = false;   // 不讓應用程式看到這個按鍵。
    bool changed = false; // 畫面上的組字、候選、提示或模式可能不同了。
    std::string commit;   // 在按鍵放行之前送出的文字。
};

/**
 * 免安裝版的輸入狀態：把鍵盤事件變成「吃掉與否、要送出的文字」，不自己讀鍵盤或送字。
 * 按鍵規則全部來自 key_routing，與安裝版相同。
 */
class Session {
public:
    Session(Engine engine, const Settings& settings) : engine_(std::move(engine)) {
        apply(settings);
        modes_.set_english(settings.default_english);
        engine_.set_mode(settings.default_language);
    }

    const Outcome& outcome() const { return engine_.snapshot(); }
    const KeyboardModes& modes() const { return modes_; }
    bool composing() const { return !outcome().composition.empty(); }

    void apply(const Settings& settings) {
        shift_.set_enabled(settings.shift_toggle);
        preferences_ = {settings.shift_uppercase, settings.shift_lower_symbols};
        engine_.set_show_extensions(settings.show_extensions);
        engine_.set_speed_hint_only(settings.speed_hint_only);
        // 「相關字詞」沒有資料，與安裝版一樣當成建議碼。
        engine_.set_reverse_mode(settings.reverse_mode == ReverseMode::Associated ? ReverseMode::Recommended
                                                                                  : settings.reverse_mode);
    }
    /** 選單只在沒有組字時改模式。 */
    void set_mode(Mode mode) {
        if (!composing()) engine_.set_mode(mode);
    }
    void set_english(bool english) {
        if (!composing()) modes_.set_english(english);
    }
    void set_fullwidth(bool fullwidth) {
        if (!composing()) modes_.set_fullwidth(fullwidth);
    }

    /** 輸入位置換了：捨棄組字與提示，也不把按到一半的 Shift 算進新的地方。 */
    void leave() {
        engine_.key(Key::Escape);
        engine_.dismiss_hint();
        engine_.clear_phonetic_confirmation_key();
        shift_.reset();
    }

    Reaction handle(const KeyEvent& event) { return event.down ? press(event) : release(event); }

private:
    Engine engine_;
    KeyboardModes modes_;
    ShiftToggleTracker shift_;
    key_routing::Preferences preferences_;
    std::bitset<256> eaten_; // 按下已經吃掉的鍵，放開也要吃掉，應用程式才不會只看到一半。

    bool confirming(unsigned key) const {
        const char confirmation = engine_.phonetic_confirmation_key();
        return confirmation && key == static_cast<unsigned char>(confirmation);
    }
    Reaction eat(unsigned key, std::string commit = {}, bool changed = true) {
        eaten_.set(key & 0xff);
        return {true, changed, std::move(commit)};
    }

    Reaction press(const KeyEvent& event) {
        const unsigned key = event.key;
        const bool alt = event.alt || event.windows, modified = event.control || alt;
        eaten_.reset(key & 0xff);
        // 確認注音的那個鍵還沒放開時，重複的按下不可以再拿去選字。
        if (confirming(key) && !event.shift && !modified) return eat(key, {}, false);
        shift_.key_down(key, event.control, alt, composing(), event.repeated, event.other_shift_down);
        if (key_routing::finishes_preview(outcome(), key, modified))
            return {false, true, key_routing::finish_preview(engine_, key).commit};

        const bool hinted = !outcome().hint.empty();
        engine_.dismiss_hint();
        const key_routing::Press press{key, event.shift, event.control, alt, event.caps};
        if (!key_routing::handles(press, outcome(), modes_, modes_.english(), preferences_)) return {false, hinted, {}};
        if (key == key_routing::kLeft) return eat(key, {}, hinted);
        if (key == key_routing::kSpace && (event.control || event.shift)) {
            if (event.control) modes_.toggle_english();
            else modes_.toggle_fullwidth();
            return eat(key);
        }
        return eat(key, key_routing::type(engine_, press, modes_, preferences_).commit);
    }

    Reaction release(const KeyEvent& event) {
        const unsigned key = event.key;
        Reaction result;
        result.eaten = eaten_.test(key & 0xff);
        eaten_.reset(key & 0xff);
        if (confirming(key)) engine_.clear_phonetic_confirmation_key();
        // Shift 的放開一律放行，否則系統會以為它一直按著。
        if (!shift_.key_up(key, event.control, event.alt || event.windows, composing())) return result;
        if (composing()) result.commit = engine_.key(key_routing::toggle_action(outcome(), modes_.english())).commit;
        modes_.toggle_english();
        result.changed = true;
        return result;
    }
};

} // namespace boshiamy::portable
#endif
