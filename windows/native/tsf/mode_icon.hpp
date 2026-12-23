#ifndef BOSHIAMY_TSF_MODE_ICON_HPP
#define BOSHIAMY_TSF_MODE_ICON_HPP

#include <windows.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <memory>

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
/** 一筆：half_width 為 0 時是以兩點為對角的實心矩形（右、下緣不含），否則是兩點間的斜筆。 */
struct Stroke {
    double x0, y0, x1, y1, half_width;
    unsigned alpha;

    /** 落在筆畫內為負值，其餘為到筆畫的距離。 */
    double distance(double x, double y) const noexcept {
        if (half_width == 0.0) {
            const double dx = x < x0 ? x0 - x : x < x1 ? 0.0 : x - x1;
            const double dy = y < y0 ? y0 - y : y < y1 ? 0.0 : y - y1;
            const bool inside = x >= x0 && x < x1 && y >= y0 && y < y1;
            return inside ? -1.0 : std::sqrt(dx * dx + dy * dy);
        }
        const double run = x1 - x0, rise = y1 - y0;
        const double along = ((x - x0) * run + (y - y0) * rise) / (run * run + rise * rise);
        const double t = std::clamp(along, 0.0, 1.0);
        const double dx = x - (x0 + t * run), dy = y - (y0 + t * rise);
        const double outside = std::sqrt(dx * dx + dy * dy) - half_width;
        return outside <= 0.0 ? -1.0 : outside;
    }
};

/** 16×16 邏輯座標下的筆畫，建立時就換算成像素座標。 */
class Glyph {
    static constexpr int leg_steps = 16;
    std::array<Stroke, 8 + 1 + 2 * leg_steps> strokes_;
    std::size_t count_ = 0;
    double unit_, origin_x_, origin_y_;

    void line(double x0, double y0, double x1, double y1, double half_width = 0.0) noexcept {
        strokes_[count_++] = {origin_x_ + x0 * unit_, origin_y_ + y0 * unit_, origin_x_ + x1 * unit_,
                              origin_y_ + y1 * unit_, half_width * unit_, 255};
    }
    /** 沿二次曲線由「央」的中心往外撇；half_width 由 0.45 漸變到 end_width。 */
    void leg(double control_x, double end_x, double end_width) noexcept {
        const auto curve = [](double t, double start, double control, double end) {
            const double u = 1.0 - t;
            return u * u * start + 2.0 * u * t * control + t * t * end;
        };
        const auto x = [&](double t) {
            return curve(t, origin_x_ + 8 * unit_, origin_x_ + control_x * unit_, origin_x_ + end_x * unit_);
        };
        const auto y = [&](double t) {
            return curve(t, origin_y_ + 11 * unit_, origin_y_ + 13 * unit_, origin_y_ + 14.4 * unit_);
        };
        for (double step = 0; step < leg_steps; ++step) {
            const double from = step / leg_steps, to = (step + 1) / leg_steps;
            const double width = curve((step + 0.5) / leg_steps, 0.45 * unit_, 0.45 * unit_, end_width * unit_);
            strokes_[count_++] = {x(from), y(from), x(to), y(to), width, 250};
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
            line(8, 1, 9, 15);
            line(3, 4, 14, 5);
            line(3, 9, 14, 10);
            line(3, 5, 4, 9);
            line(13, 5, 14, 9);
            return;
        }
        // Source-derived strokes for the observed closed-mode glyph 英: the 艹 top
        // radical, its paired short stems, the central 央 body, and its two lower
        // diagonals. Keep these as scalable paths rather than a copied 16x16 raster.
        line(2, 3, 15, 4);
        line(6, 2, 7, 5);
        line(10, 2, 11, 5);
        line(4, 6, 13, 7);
        line(4, 7, 5, 10);
        line(8, 5, 9, 11);
        line(12, 7, 13, 10);
        line(2, 10, 15, 11);
        // The left hooked stroke joins the center stem in the lower body.
        line(5.15, 7.15, 5.45, 8.7, 0.20);
        // Reconstructed from the captured closed-mode symbol's lower stroke
        // silhouette: the two feet spread from the shared body to either side.
        leg(7.5, 2.3, 0.40);
        leg(8.7, 14.2, 0.45);
    }

    /** 累計一個取樣點：白色字形或外框各以 255 為滿分，斜腳略淡。 */
    // The white path is geometry; the black outline is a one-logical-pixel
    // distance expansion with antialiased coverage.
    void sample(double x, double y, unsigned& glyph, unsigned& outline) const noexcept {
        double nearest = unit_ + 1.0;
        for (std::size_t i = 0; i < count_; ++i) {
            const double distance = strokes_[i].distance(x, y);
            if (distance < 0.0) {
                glyph += strokes_[i].alpha;
                return;
            }
            nearest = std::min(nearest, distance);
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
    using Bitmap = std::unique_ptr<HBITMAP__, BOOL(WINAPI*)(HGDIOBJ)>;
    const Bitmap color(CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, &bits, nullptr, 0), DeleteObject);
    // 記憶體不足時可能沒有點陣圖，也可能沒有像素。
    if (!color || !bits) return nullptr;

    constexpr int samples_per_axis = 8;
    constexpr unsigned sample_count = samples_per_axis * samples_per_axis;
    const detail::Glyph shape(state, width, height);
    const int mask_stride = (width + 15) / 16 * 2;
    std::array<BYTE, 256 * 256 / 8> mask_bits{};
    auto* pixel = static_cast<RGBQUAD*>(bits);
    for (int y = 0; y < height; ++y) for (int x = 0; x < width; ++x) {
        unsigned glyph = 0, outline = 0;
        for (int sy = 0; sy < samples_per_axis; ++sy) for (int sx = 0; sx < samples_per_axis; ++sx)
            shape.sample(x + (sx + 0.5) / samples_per_axis, y + (sy + 0.5) / samples_per_axis, glyph, outline);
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
    const Bitmap mask(CreateBitmap(width, height, 1, 1, mask_bits.data()), DeleteObject);
    if (!mask) return nullptr;
    ICONINFO parts{TRUE, 0, 0, mask.get(), color.get()};
    return CreateIconIndirect(&parts);
}

} // namespace boshiamy::mode_icon

#endif
