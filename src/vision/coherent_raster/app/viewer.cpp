#include "viewer.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <windowsx.h>

#include <algorithm>
#include <cmath>
#include <cwchar>
#include <exception>
#include <stdexcept>
#include <string>

namespace vision::coherent::app {
namespace {

constexpr wchar_t class_name[] = L"Corona.CoherentRaster";
constexpr COLORREF surface = RGB(23, 28, 36), canvas = RGB(11, 14, 19);
constexpr COLORREF muted = RGB(179, 190, 205), bright = RGB(242, 245, 248), mint = RGB(93, 226, 191);
constexpr int header = 60, footer = 90, margin = 32;

void fill(HDC dc, int l, int t, int r, int b, COLORREF color) {
    RECT bounds{l, t, r, b};
    SetDCBrushColor(dc, color);
    FillRect(dc, &bounds, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
}

void text(HDC dc, int x, int y, const std::wstring &s, COLORREF color = bright) {
    SetTextColor(dc, color);
    TextOutW(dc, x, y, s.c_str(), int(s.size()));
}

HFONT font(int height, int weight) {
    return CreateFontW(-height, 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                       OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                       DEFAULT_PITCH, L"Microsoft YaHei UI");
}

struct Viewer {
    const Draw &source;
    const Panel &p;
    Rig original, rig;
    unsigned index;
    bool interlaced;
    unsigned cluster;
    bool dirty{true}, playing{}, full{}, dragging{}, scrubbing{};
    int direction{1}, last_x{}, last_y{};
    float yaw{}, pitch{}, zoom{1.f};
    HWND window{};
    WINDOWPLACEMENT placement{sizeof(WINDOWPLACEMENT)};
    HFONT title{font(21, FW_BOLD)}, body{font(15, FW_NORMAL)};
    std::vector<float> rgb;
    std::vector<uint32_t> pixels;
    Stats stats{};
    std::exception_ptr error;

    ~Viewer() {
        if (window && IsWindow(window)) DestroyWindow(window);
        DeleteObject(body);
        DeleteObject(title);
    }

    void render() {
        if (!dirty) return;
        stats = source(rig, interlaced, index, rgb);
        if (rgb.size() != size_t(p.width) * p.height * 3) throw std::runtime_error("Incomplete RGB frame");
        pixels.resize(rgb.size() / 3);
        auto byte = [](float v) { return uint32_t(std::clamp(v, 0.f, 1.f) * 255.f + .5f); };
        for (size_t i = 0; i < pixels.size(); ++i)
            pixels[i] = byte(rgb[i * 3]) << 16 | byte(rgb[i * 3 + 1]) << 8 | byte(rgb[i * 3 + 2]);
        dirty = false;
    }

    void draw(HDC dc, int w, int h) const {
        fill(dc, 0, 0, w, h, canvas);
        const int top = full ? 0 : header;
        const int room = full ? h : h - header - footer;
        const double fit = std::min(double(w) / p.width, double(room) / p.height);
        const int pw = int(std::lround(p.width * fit)), ph = int(std::lround(p.height * fit));
        BITMAPINFO bmp{};
        bmp.bmiHeader = {sizeof(BITMAPINFOHEADER), LONG(p.width), -LONG(p.height), 1, 32, BI_RGB};
        SetStretchBltMode(dc, interlaced ? COLORONCOLOR : HALFTONE);
        SetBrushOrgEx(dc, 0, 0, nullptr);
        StretchDIBits(dc, (w - pw) / 2, top + (room - ph) / 2, pw, ph,
                      0, 0, p.width, p.height, pixels.data(), &bmp, DIB_RGB_COLORS, SRCCOPY);
        if (full) return;

        fill(dc, 0, 0, w, header, surface);
        fill(dc, 0, h - footer, w, h, surface);
        SetBkMode(dc, TRANSPARENT);
        const auto old = SelectObject(dc, title);
        fill(dc, 20, 21, 24, 40, mint);
        text(dc, 34, 15, L"CoherentRaster");
        SelectObject(dc, body);
        text(dc, 223, 20, std::to_wstring(p.width) + L" × " + std::to_wstring(p.height) +
             L"    /    " + std::to_wstring(p.views) + L" 视点    /    簇大小 " + std::to_wstring(cluster), muted);
        auto button = [&](int x, int y, const wchar_t *label, bool active) {
            fill(dc, x, y, x + 92, y + 32, active ? mint : RGB(43, 51, 63));
            text(dc, x + 16, y + 6, label, active ? canvas : bright);
        };
        button(w - 216, 14, L"单视点图", !interlaced);
        button(w - 118, 14, L"屏幕交织", interlaced);

        if (!interlaced) {
            const int y = h - 65;
            const int x = margin + (w - 2 * margin) * index / std::max(1u, p.views - 1);
            fill(dc, margin, y - 1, w - margin, y + 2, RGB(68, 80, 95));
            fill(dc, margin, y - 1, x, y + 2, mint);
            for (unsigned j = 0; j < p.views; j += cluster) {
                const int m = margin + (w - 2 * margin) * j / std::max(1u, p.views - 1);
                fill(dc, m, y - 4, m + 1, y + 5, muted);
            }
            fill(dc, x - 4, y - 9, x + 5, y + 10, mint);
        } else {
            text(dc, margin, h - 77, L"交织图按屏幕标定分配 RGB 子像素。请在对应光场屏上用 F11 原分辨率显示。", mint);
        }
        text(dc, margin, h - 40, interlaced ? L"光场输出" :
             L"视点 " + std::to_wstring(index + 1) + L" / " + std::to_wstring(p.views), mint);
        text(dc, 151, h - 40, L"拖动旋转   滚轮缩放   ← → 切换   空格 模式   R 复位   F11 全屏", muted);
        wchar_t latency[48];
        std::swprintf(latency, 48, L"渲染  %.1f ms", stats.render_ms);
        text(dc, w - 144, h - 40, latency);
        if (w >= 940) text(dc, w - 258, h - 40, playing ? L"A 暂停巡览" : L"A 自动巡览", playing ? mint : muted);
        SelectObject(dc, old);
    }

    void update_camera() {
        const Camera base = make_cameras(Panel{1, 1, 1}, original).front();
        const Vec3 delta = original.target - original.eye;
        const Vec3 axis = base.forward * std::cos(yaw) - base.right * std::sin(yaw);
        const Vec3 dir = axis * std::cos(pitch) + base.down * std::sin(pitch);
        rig.eye = rig.target - dir * (std::sqrt(dot(delta, delta)) * zoom);
        rig.up = base.down * -1.f;
    }

    void fullscreen() {
        full = !full;
        if (full) {
            GetWindowPlacement(window, &placement);
            MONITORINFO info{sizeof(MONITORINFO)};
            GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &info);
            const auto &r = info.rcMonitor;
            SetWindowLongPtrW(window, GWL_STYLE, WS_POPUP | WS_VISIBLE);
            SetWindowPos(window, HWND_TOP, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_FRAMECHANGED);
        } else {
            SetWindowLongPtrW(window, GWL_STYLE, WS_OVERLAPPEDWINDOW | WS_VISIBLE);
            SetWindowPlacement(window, &placement);
            SetWindowPos(window, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_FRAMECHANGED);
        }
    }

    void play(bool enable) {
        playing = enable && p.views > 1;
        if (playing) {
            interlaced = false;
            SetTimer(window, 1, 65, nullptr);
        } else {
            KillTimer(window, 1);
        }
    }

    void step(int delta) {
        interlaced = false;
        index = std::clamp(int(index) + delta, 0, int(p.views) - 1);
    }

    LRESULT handle(UINT msg, WPARAM key, LPARAM pos) {
        RECT area{};
        GetClientRect(window, &area);
        const int w = area.right, h = area.bottom;
        const int x = GET_X_LPARAM(pos), y = GET_Y_LPARAM(pos);
        switch (msg) {
        case WM_GETMINMAXINFO:
            reinterpret_cast<MINMAXINFO *>(pos)->ptMinTrackSize = {816, 510};
            return 0;
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT: {
            if (!IsIconic(window) && w && h > header + footer) render();
            PAINTSTRUCT paint{};
            HDC dst = BeginPaint(window, &paint);
            if (dst && !pixels.empty() && w && h > header + footer) {
                HDC dc = CreateCompatibleDC(dst);
                auto bitmap = CreateCompatibleBitmap(dst, w, h);
                auto old = SelectObject(dc, bitmap);
                draw(dc, w, h);
                BitBlt(dst, 0, 0, w, h, dc, 0, 0, SRCCOPY);
                SelectObject(dc, old);
                DeleteObject(bitmap);
                DeleteDC(dc);
            }
            EndPaint(window, &paint);
            return 0;
        }
        case WM_LBUTTONDOWN:
            play(false);
            if (!full && y < header) {
                if (x >= w - 216 && x < w - 26) interlaced = x >= w - 118;
                break;
            }
            last_x = x;
            last_y = y;
            scrubbing = !full && y >= h - footer && !interlaced;
            dragging = !scrubbing && (full || y < h - footer);
            if (scrubbing || dragging) SetCapture(window);
            [[fallthrough]];
        case WM_MOUSEMOVE:
            if (scrubbing) {
                const double v = double(x - margin) / std::max(1, w - 2 * margin);
                index = unsigned(std::lround(std::clamp(v, 0., 1.) * (p.views - 1)));
            } else if (dragging) {
                yaw += .005f * (last_x - x);
                pitch = std::clamp(pitch + .005f * (y - last_y), -1.38f, 1.38f);
                last_x = x;
                last_y = y;
                update_camera();
            } else return 0;
            break;
        case WM_LBUTTONUP:
            if (GetCapture() == window) ReleaseCapture();
            [[fallthrough]];
        case WM_CAPTURECHANGED:
            dragging = scrubbing = false;
            return 0;
        case WM_MOUSEWHEEL:
            zoom = std::clamp(zoom * std::pow(.9f, float(GET_WHEEL_DELTA_WPARAM(key)) / WHEEL_DELTA), .18f, 6.f);
            update_camera();
            break;
        case WM_TIMER:
            if (!playing || IsIconic(window)) return 0;
            if (!index) direction = 1;
            if (index + 1 == p.views) direction = -1;
            step(direction);
            break;
        case WM_KEYDOWN:
            switch (key) {
            case VK_ESCAPE:
                if (full) fullscreen();
                else DestroyWindow(window);
                return 0;
            case VK_F11:
                if (!(pos & (1ll << 30))) fullscreen();
                return 0;
            case VK_SPACE: play(false); interlaced = !interlaced; break;
            case VK_LEFT: play(false); step(-1); break;
            case VK_RIGHT: play(false); step(1); break;
            case 'A': play(!playing); break;
            case 'R':
            case VK_HOME:
                play(false);
                pitch = yaw = 0;
                zoom = 1;
                rig = original;
                index = p.views / 2;
                interlaced = false;
                break;
            default: return 0;
            }
            break;
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
        default:
            return DefWindowProcW(window, msg, key, pos);
        }
        dirty = true;
        InvalidateRect(window, nullptr, FALSE);
        return 0;
    }

    static LRESULT CALLBACK dispatch(HWND hwnd, UINT msg, WPARAM key, LPARAM pos) noexcept {
        auto *self = reinterpret_cast<Viewer *>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (msg == WM_NCCREATE) {
            self = static_cast<Viewer *>(reinterpret_cast<CREATESTRUCTW *>(pos)->lpCreateParams);
            self->window = hwnd;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        }
        if (!self) return DefWindowProcW(hwnd, msg, key, pos);
        try {
            return self->handle(msg, key, pos);
        } catch (...) {
            self->error = std::current_exception();
            PostQuitMessage(1);
            return 0;
        }
    }

    void open() {
        SetProcessDPIAware();
        WNDCLASSW cls{};
        cls.style = CS_HREDRAW | CS_VREDRAW;
        cls.hInstance = GetModuleHandleW(nullptr);
        cls.lpfnWndProc = dispatch;
        cls.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
        cls.lpszClassName = class_name;
        if (!RegisterClassW(&cls) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
            throw std::runtime_error("Cannot register Win32 presentation class");
        if (!CreateWindowW(class_name, L"CoronaEngine   /   CoherentRaster", WS_OVERLAPPEDWINDOW,
                           CW_USEDEFAULT, CW_USEDEFAULT, std::min(1280, GetSystemMetrics(SM_CXSCREEN) - 64),
                           std::min(870, GetSystemMetrics(SM_CYSCREEN) - 96), nullptr, nullptr, cls.hInstance, this))
            throw std::runtime_error("Cannot create the preview window");
    }
};

} // namespace

void show_viewer(const Draw &draw, const Panel &panel, const Rig &rig,
                 unsigned index, bool interlaced, unsigned cluster) {
    Viewer v{draw, panel, rig, rig, index, interlaced, cluster};
    v.open();
    ShowWindow(v.window, SW_SHOW);
    MSG msg{};
    for (;;) {
        const auto status = GetMessageW(&msg, nullptr, 0, 0);
        if (status == -1) throw std::runtime_error("Could not read a window message");
        if (!status) break;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    if (v.error) std::rethrow_exception(v.error);
}

} // namespace vision::coherent::app
