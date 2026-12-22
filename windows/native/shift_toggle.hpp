#pragma once

namespace boshiamy {

/** 判斷單獨按放一次 Shift。composing 參數保留給呼叫端；取消組字由文字服務處理。 */
class ShiftToggleTracker {
public:
    void set_enabled(bool value) {
        enabled_ = value;
        if (!enabled_) reset();
    }
    bool enabled() const { return enabled_; }
    void reset() { held_ = armed_ = 0; }
    bool pending() const { return held_ != 0; }

    void key_down(unsigned key, bool control, bool alt, bool /*composing*/,
                  bool repeated = false, bool other_shift_down_at_message = false) {
        const unsigned side = side_of(key);
        if (!side) {
            // Any other key press makes this a chord, even when the key is passed through.
            armed_ = 0;
            return;
        }
        // A fresh press with no other Shift held when this key message
        // was generated proves that pending state missed a release.
        if (!repeated && !other_shift_down_at_message) reset();
        if (held_ & side) return;
        armed_ = held_ || !enabled_ || control || alt || repeated ? 0 : side;
        held_ |= side;
    }

    bool would_toggle(unsigned key, bool control, bool alt, bool /*composing*/) const {
        return armed_ && armed_ == released_side(key) && !control && !alt;
    }

    bool key_up(unsigned key, bool control, bool alt, bool composing) {
        const bool toggle = would_toggle(key, control, alt, composing);
        held_ &= ~released_side(key);
        armed_ = 0;
        return toggle;
    }

private:
    enum Side : unsigned { kGeneric = 1, kLeft = 2, kRight = 4 };

    static unsigned side_of(unsigned key) {
        if (key == 0x10) return kGeneric;
        return key == 0xa0 ? kLeft : key == 0xa1 ? kRight : Side{};
    }

    // Match generic and side-specific edges only when the tracked key is unique.
    unsigned released_side(unsigned key) const {
        const unsigned side = side_of(key);
        const bool matched = side == kGeneric ? held_ == kLeft || held_ == kRight : side && held_ == kGeneric;
        return matched ? held_ : side;
    }

    bool enabled_ = false;
    unsigned held_ = 0;
    unsigned armed_ = 0; // 單獨按下、放開後會切換的那一個 Shift。
};

} // namespace boshiamy
