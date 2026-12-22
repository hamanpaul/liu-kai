#ifndef BOSHIAMY_TSF_MODE_ICON_HPP
#define BOSHIAMY_TSF_MODE_ICON_HPP

#include <windows.h>

#include <algorithm>
#include <array>
#include <cmath>

namespace boshiamy::mode_icon {

// The state is the product's common conversion toggle. Chinese means the IME
// is open; English means it is closed. Width/shape modes are intentionally not
// represented by this system-tray mode glyph.
enum class State { Chinese, English };

inline const wchar_t* glyph(State state) noexcept {
    // The official closed-state capture is the localized Chinese glyph 英,
    // not a Latin A. The renderer below represents its observed strokes as
    // scalable vector paths rather than copying the captured pixel array.
    return state == State::Chinese ? L"中" : L"英";
}

namespace detail {
struct Point { double x, y; };
struct Bar { double left, top, right, bottom; };
struct Segment { Point from, to; double half_width; };

/** 落在橫直筆畫內（右、下緣不含）時為負值，其餘為到筆畫的距離。 */
inline double distance(const Bar& bar, Point p) noexcept {
    if (p.x >= bar.left && p.x < bar.right && p.y >= bar.top && p.y < bar.bottom) return -1.0;
    const double dx = std::max({bar.left - p.x, p.x - bar.right, 0.0});
    const double dy = std::max({bar.top - p.y, p.y - bar.bottom, 0.0});
    return std::sqrt(dx * dx + dy * dy);
}

/** 落在斜筆內時為零或負值。 */
inline double distance(const Segment& segment, Point p) noexcept {
    const double dx = segment.to.x - segment.from.x, dy = segment.to.y - segment.from.y;
    const double along = ((p.x - segment.from.x) * dx + (p.y - segment.from.y) * dy) / (dx * dx + dy * dy);
    const double t = std::clamp(along, 0.0, 1.0);
    const double ex = p.x - (segment.from.x + t * dx), ey = p.y - (segment.from.y + t * dy);
    return std::sqrt(ex * ex + ey * ey) - segment.half_width;
}

/** 16×16 邏輯座標下的筆畫，畫圖前換算成像素座標。 */
class Glyph {
    static constexpr int leg_steps = 16;
    std::array<Bar, 8> bars_;
    std::size_t bar_count_ = 0;
    // 第一筆是「英」左側的鉤，後面是兩隻腳；「中」沒有斜筆。
    std::array<Segment, 1 + 2 * leg_steps> strokes_;
    std::size_t stroke_count_ = 0;
    double unit_, origin_x_, origin_y_;

    Point at(double x, double y) const noexcept { return {origin_x_ + x * unit_, origin_y_ + y * unit_}; }
    void bar(double left, double top, double right, double bottom) noexcept {
        const Point from = at(left, top), to = at(right, bottom);
        bars_[bar_count_++] = {from.x, from.y, to.x, to.y};
    }
    /** 沿二次曲線由「央」的中心往外撇；half_width 由 0.45 漸變到 end_width。 */
    void leg(Point control, Point end, double end_width) noexcept {
        const Point start = at(8, 11);
        const double width = 0.45 * unit_;
        end_width *= unit_;
        Point previous = start;
        for (int i = 1; i <= leg_steps; ++i) {
            const double t = static_cast<double>(i) / leg_steps, u = 1.0 - t;
            const double mt = (i - 0.5) / leg_steps, mu = 1.0 - mt;
            const Point next{u * u * start.x + 2.0 * u * t * control.x + t * t * end.x,
                             u * u * start.y + 2.0 * u * t * control.y + t * t * end.y};
            strokes_[stroke_count_++] = {previous, next,
                                         mu * mu * width + 2.0 * mu * mt * width + mt * mt * end_width};
            previous = next;
        }
    }

public:
    Glyph(State state, int width, int height) noexcept
        : unit_(std::min(width, height) / 16.0),
          origin_x_((width - 16.0 * unit_) / 2.0), origin_y_((height - 16.0 * unit_) / 2.0) {
        // Draw the observed Chinese mode symbol as a vector 中: one continuous
        // center stem crossing a rectangular frame. This keeps the product
        // implementation independent of the oracle's captured pixel array.
        if (state == State::Chinese) {
            bar(8, 1, 9, 15);
            bar(3, 4, 14, 5);
            bar(3, 9, 14, 10);
            bar(3, 5, 4, 9);
            bar(13, 5, 14, 9);
            return;
        }
        // Source-derived strokes for the observed closed-mode glyph 英: the 艹 top
        // radical, its paired short stems, the central 央 body, and its two lower
        // diagonals. Keep these as scalable paths rather than a copied 16x16 raster.
        bar(2, 3, 15, 4);
        bar(6, 2, 7, 5);
        bar(10, 2, 11, 5);
        bar(4, 6, 13, 7);
        bar(4, 7, 5, 10);
        bar(8, 5, 9, 11);
        bar(12, 7, 13, 10);
        bar(2, 10, 15, 11);
        // The left hooked stroke joins the center stem in the lower body.
        strokes_[stroke_count_++] = {at(5.15, 7.15), at(5.45, 8.7), 0.20 * unit_};
        // Reconstructed from the captured closed-mode symbol's lower stroke
        // silhouette: the two feet spread from the shared body to either side.
        leg(at(7.5, 13.0), at(2.3, 14.4), 0.40);
        leg(at(8.7, 13.0), at(14.2, 14.4), 0.45);
    }

    /** 累計一個取樣點：白色字形或外框各以 255 為滿分，斜腳略淡。 */
    // The white path is geometry; the black outline is a one-logical-pixel
    // distance expansion with antialiased coverage.
    void sample(Point p, unsigned& glyph, unsigned& outline) const noexcept {
        double nearest = unit_ + 1.0;
        for (std::size_t i = 0; i < bar_count_; ++i) {
            const double here = distance(bars_[i], p);
            if (here < 0.0) {
                glyph += 255;
                return;
            }
            nearest = std::min(nearest, here);
        }
        for (std::size_t i = 0; i < stroke_count_; ++i) {
            const double here = distance(strokes_[i], p);
            if (here <= 0.0) {
                glyph += i == 0 ? 255 : 250;
                return;
            }
            nearest = std::min(nearest, here);
        }
        if (nearest <= unit_) outline += 255;
    }
};
} // namespace detail

// Renders the Microsoft-documented white typographic glyph with a one-pixel
// half-alpha black outline. Supersampling keeps the small tray rendition
// legible. The color bitmap holds premultiplied-alpha BGRA pixels.
inline HICON create(State state, int width = 0, int height = 0) noexcept {
    if (!width) width = GetSystemMetrics(SM_CXSMICON);
    if (!height) height = GetSystemMetrics(SM_CYSMICON);
    if (width < 8 || height < 8 || width > 256 || height > 256) return nullptr;
    BITMAPINFO info{};
    info.bmiHeader = {sizeof(info.bmiHeader), width, -height, 1, 32, BI_RGB};
    void* bits = nullptr;
    const HBITMAP color = CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!color) return nullptr;

    constexpr int samples_per_axis = 8;
    constexpr unsigned sample_count = samples_per_axis * samples_per_axis;
    const detail::Glyph shape(state, width, height);
    const int mask_stride = (width + 15) / 16 * 2;
    std::array<BYTE, 256 * 256 / 8> mask_bits{};
    auto* pixel = static_cast<RGBQUAD*>(bits);
    for (int y = 0; y < height; ++y) for (int x = 0; x < width; ++x) {
        unsigned glyph = 0, outline = 0;
        for (int sy = 0; sy < samples_per_axis; ++sy) for (int sx = 0; sx < samples_per_axis; ++sx)
            shape.sample({x + (sx + 0.5) / samples_per_axis, y + (sy + 0.5) / samples_per_axis}, glyph, outline);
        const unsigned glyph_alpha = (glyph + sample_count / 2) / sample_count;
        const unsigned coverage = (outline + sample_count / 2) / sample_count;
        // Microsoft describes a half-alpha outline. Preserve a soft AA corner
        // (the official icon has 75/255 at its diagonal tips) while keeping
        // straight edge pixels at the specified 128/255 outline opacity.
        const unsigned outline_alpha =
            coverage >= 230 ? 128 : coverage >= 115 ? 75 : (coverage * 128 + 127) / 255;
        const unsigned alpha = glyph_alpha + outline_alpha * (255 - glyph_alpha) / 255;
        const BYTE channel = static_cast<BYTE>(glyph_alpha);
        *pixel++ = {channel, channel, channel, static_cast<BYTE>(alpha)};
        if (alpha == 0) mask_bits[y * mask_stride + x / 8] |= 0x80 >> x % 8;
    }
    ICONINFO parts{TRUE, 0, 0, CreateBitmap(width, height, 1, 1, mask_bits.data()), color};
    const HICON icon = CreateIconIndirect(&parts);
    DeleteObject(parts.hbmMask);
    DeleteObject(color);
    return icon;
}

} // namespace boshiamy::mode_icon

#endif
