#ifndef BOSHIAMY_ROOT_CHART_WINDOW_HPP
#define BOSHIAMY_ROOT_CHART_WINDOW_HPP
#include "root_chart.hpp"
#include "root_chart_glyphs.hpp"
#include "window_base.hpp"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <string_view>

namespace boshiamy {
/** 可捲動的字根表。 */
class RootChartWindow : public WindowBase {
public:
    explicit RootChartWindow(HINSTANCE instance) : WindowBase(instance) {
        for (const int width : kWidths) horizontal_.content += width;
        for (const RootChartRow& row : root_chart_rows) vertical_.content += row.height;
    }
    ~RootChartWindow() { destroy(); }

    bool create(HWND owner) {
        if (hwnd()) return true;
        MONITORINFO monitor{sizeof(monitor), {}, {0, 0, 1320, 820}, 0};
        GetMonitorInfoW(MonitorFromWindow(owner, MONITOR_DEFAULTTONEAREST), &monitor);
        const RECT& work = monitor.rcWork;
        // 置中於工作區並留邊；工作區太小時仍保留可用的最小尺寸。
        const int width = std::clamp<int>(work.right - work.left - 16, 100, 1320);
        const int height = std::clamp<int>(work.bottom - work.top - 16, 100, 820);
        const int x = work.left + std::max<int>(0, (work.right - work.left - width) / 2);
        const int y = work.top + std::max<int>(0, (work.bottom - work.top - height) / 2);
        return open(L"BoshiamyRootChartWindowClass", L"嘸蝦米字根表", WS_EX_TOOLWINDOW,
                    WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN | WS_VSCROLL | WS_HSCROLL, x, y, width, height, owner);
    }

private:
    struct Axis { int bar, content, position = 0; };
    static constexpr int kLeft = 12, kMarginWidth = 90, kLineStep = 32;
    static constexpr int kWidths[] = {54, 205, 320, 425, 62, 90};
    static constexpr RootChartRow kHeader{38, L"", L"形", L"音（含近音）", L"義", L""};
    static constexpr COLORREF kWhite = RGB(255, 255, 255), kYellow = RGB(255, 253, 227);
    static constexpr COLORREF kHeaderColors[] = {kWhite, RGB(220, 238, 216), RGB(248, 220, 228), RGB(211, 233, 247),
                                                 kWhite, kWhite};
    static constexpr UINT kCentered = DT_CENTER | DT_VCENTER | DT_SINGLELINE;

    Axis horizontal_{SB_HORZ, kLeft + kMarginWidth};
    Axis vertical_{SB_VERT, kHeader.height};

    LRESULT handle(UINT message, WPARAM wparam, LPARAM lparam) override {
        switch (message) {
        case WM_SIZE: update_scrollbars(); return 0;
        case WM_VSCROLL: scroll(vertical_, LOWORD(wparam)); return 0;
        case WM_HSCROLL: scroll(horizontal_, LOWORD(wparam)); return 0;
        case WM_MOUSEWHEEL: {
            // 倍率取自滾動量的低位元組，所以滾一格就會到頂或到底；這是一直以來的手感。
            const int lines = std::max(1, HIWORD(wparam) & 0xff);
            scroll_to(vertical_, vertical_.position - GET_WHEEL_DELTA_WPARAM(wparam) / WHEEL_DELTA * lines * kLineStep);
            return 0;
        }
        case WM_ERASEBKGND: return 1;
        case WM_PAINT: paint(); return 0;
        }
        return default_handle(message, wparam, lparam);
    }

    RECT client() const {
        RECT area{};
        GetClientRect(hwnd(), &area);
        return area;
    }
    /** 標頭不隨垂直捲動，不算在可見範圍內。 */
    static int page(const Axis& axis, const RECT& area) {
        return axis.bar == SB_HORZ ? area.right : std::max<int>(0, area.bottom - kHeader.height);
    }
    void update_scrollbars() {
        // 設定捲軸可能改變視窗大小並重入；兩軸都用進入時的大小計算。
        const RECT area = client();
        for (Axis* axis : {&vertical_, &horizontal_}) {
            const int visible = page(*axis, area);
            const SCROLLINFO info{sizeof(info), SIF_RANGE | SIF_PAGE | SIF_POS, 0, axis->content - 1,
                                  static_cast<UINT>(visible), axis->position, 0};
            SetScrollInfo(hwnd(), axis->bar, &info, TRUE);
            axis->position = std::min(axis->position, std::max(0, axis->content - visible));
            SetScrollPos(hwnd(), axis->bar, axis->position, TRUE);
        }
        ShowScrollBar(hwnd(), SB_HORZ, horizontal_.content > area.right);
    }
    void scroll_to(Axis& axis, int position) {
        position = std::clamp(position, 0, std::max(0, axis.content - page(axis, client())));
        if (position == axis.position) return;
        axis.position = position;
        SetScrollPos(hwnd(), axis.bar, position, TRUE);
        InvalidateRect(hwnd(), nullptr, TRUE);
    }
    /** 水平與垂直捲動的命令代碼數值相同。 */
    void scroll(Axis& axis, int command) {
        SCROLLINFO info{sizeof(info), SIF_ALL};
        GetScrollInfo(hwnd(), axis.bar, &info);
        int position = axis.position;
        switch (command) {
        case SB_LINEUP: position -= kLineStep; break;
        case SB_LINEDOWN: position += kLineStep; break;
        case SB_PAGEUP: position -= info.nPage; break;
        case SB_PAGEDOWN: position += info.nPage; break;
        case SB_THUMBTRACK:
        case SB_THUMBPOSITION: position = info.nTrackPos; break;
        case SB_TOP: position = 0; break;
        case SB_BOTTOM: position = axis.content; break;
        }
        scroll_to(axis, position);
    }

    static void fill(HDC dc, const RECT& box, COLORREF color) {
        SetDCBrushColor(dc, color);
        FillRect(dc, &box, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
    }
    static void draw_text(HDC dc, std::wstring_view text, RECT box, UINT flags) {
        if (!text.empty()) DrawTextW(dc, text.data(), static_cast<int>(text.size()), &box, flags | DT_NOPREFIX);
    }
    static const RootChartGlyph* glyph_of(wchar_t character) {
        const unsigned index = character - 0xE000u;
        return index < std::size(root_chart_glyphs) ? &root_chart_glyphs[index] : nullptr;
    }

    /** 依原圖比例放大色塊；邊界一律進位，相鄰色塊之間才不會有縫。 */
    static void draw_glyph(HDC dc, const RootChartGlyph& glyph, int left, int top, int box_width, int box_height) {
        const int width = std::min(box_width, box_height * glyph.width / glyph.height);
        const int height = width * glyph.height / glyph.width;
        left += (box_width - width) / 2;
        top += (box_height - height) / 2;
        const auto x = [&](int column) { return left + (column * width + glyph.width - 1) / glyph.width; };
        const auto y = [&](int row) { return top + (row * height + glyph.height - 1) / glyph.height; };
        const RootChartInkRun* const runs = root_chart_ink_runs + glyph.first_run;
        std::for_each(runs, runs + glyph.run_count, [&](const RootChartInkRun& run) {
            fill(dc, {x(run.x0), y(run.y), x(run.x1), y(run.y + 1)}, RGB(run.r, run.g, run.b));
        });
    }

    /** 逐字排版夾雜字根圖的文字；同一行的字根用同一倍率，以免高的字根超出列高。 */
    static void draw_shapes(HDC dc, std::wstring_view text, const RECT& box) {
        const int line_count = 1 + static_cast<int>(std::count(text.begin(), text.end(), L'\n'));
        const int box_height = box.bottom - box.top;
        const int line_height = std::max(18, box_height / line_count);
        TEXTMETRICW metrics{};
        GetTextMetricsW(dc, &metrics);
        int y = box.top + (box_height - line_count * line_height) / 2;
        for (std::size_t at = 0; at <= text.size(); y += line_height) {
            const std::wstring_view line = text.substr(at, text.find(L'\n', at) - at);
            at += line.size() + 1;
            double scale = (metrics.tmHeight - metrics.tmInternalLeading) / 11.0;
            for (const wchar_t character : line)
                if (const auto* glyph = glyph_of(character))
                    scale = std::min(scale, static_cast<double>(line_height - 5) / glyph->height);
            int x = box.left;
            for (const wchar_t character : line) {
                if (character == L' ') {
                    x += 7;
                } else if (const auto* glyph = glyph_of(character)) {
                    const int width = static_cast<int>(std::ceil(glyph->width * scale));
                    const int height = static_cast<int>(std::ceil(glyph->height * scale));
                    draw_glyph(dc, *glyph, x + 1, y + (line_height - height) / 2, width, height);
                    x += width + 2;
                } else {
                    SIZE size{};
                    GetTextExtentPoint32W(dc, &character, 1, &size);
                    TextOutW(dc, x, y + std::max<int>(0, (line_height - size.cy) / 2), &character, 1);
                    x += std::max<int>(8, size.cx);
                }
            }
        }
    }

    void draw_row(HDC dc, const RootChartRow& row, int y, COLORREF background) const {
        const bool header = !*row.key;
        const std::wstring_view texts[] = {row.key, row.shape, row.sound, row.meaning, row.supplement, L""};
        int x = kLeft - horizontal_.position;
        for (std::size_t column = 0; column < std::size(kWidths); ++column) {
            const std::wstring_view text = texts[column];
            const RECT cell{x, y, x + kWidths[column], y + row.height};
            RECT inner = cell;
            InflateRect(&inner, -5, -2);
            fill(dc, cell, header ? kHeaderColors[column] : background);
            if (header || column == 0) draw_text(dc, text, inner, kCentered);
            else if (column == 1 || std::any_of(text.begin(), text.end(), glyph_of)) draw_shapes(dc, text, inner);
            else draw_text(dc, text, inner, DT_LEFT | DT_VCENTER | DT_WORDBREAK);
            FrameRect(dc, &cell, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
            x = cell.right;
        }
        draw_text(dc, row.margin, {x, y, x + kMarginWidth, y + row.height}, DT_CENTER | DT_VCENTER | DT_WORDBREAK);
    }

    void paint() {
        PAINTSTRUCT paint{};
        const HDC dc = BeginPaint(hwnd(), &paint);
        const RECT area = client();
        fill(dc, area, kWhite);
        SetBkMode(dc, TRANSPARENT);
        const HFONT font = CreateFontW(18, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_TT_PRECIS,
                                       CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE,
                                       L"Microsoft JhengHei UI");
        const HGDIOBJ previous = SelectObject(dc, font);
        draw_row(dc, kHeader, 0, kWhite);
        int y = kHeader.height - vertical_.position;
        COLORREF background = kWhite;
        for (const RootChartRow& row : root_chart_rows) {
            if (y + row.height >= kHeader.height && y < area.bottom) draw_row(dc, row, y, background);
            y += row.height;
            background = background == kWhite ? kYellow : kWhite;
        }
        SelectObject(dc, previous);
        DeleteObject(font);
        EndPaint(hwnd(), &paint);
    }
};
} // namespace boshiamy
#endif
