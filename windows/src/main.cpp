#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#define WIN32_LEAN_AND_MEAN

#include <winsock2.h>
#include <windows.h>
#include <windowsx.h>
#include <dwmapi.h>
#include <objidl.h>
#include <gdiplus.h>
#include <shlobj.h>
#include <shellapi.h>

#include "camera_client.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

namespace {

constexpr UINT WM_APP_NEW_FRAME = WM_APP + 1;
constexpr int kHeaderH = 48;
constexpr int kDockZoneH = 74;
constexpr int kWinBtnW = 44;
constexpr int kWinBtnH = 34;

enum ActionId {
    ACT_NONE = 0,
    ACT_SNAPSHOT,
    ACT_ROTATE,
    ACT_MIRROR,
    ACT_CIRCLE,
    ACT_ZOOM,
    ACT_FOLDER,
    ACT_MINIMIZE,
    ACT_MAXIMIZE,
    ACT_CLOSE,
};

struct UiButton {
    ActionId id = ACT_NONE;
    Gdiplus::RectF rect{};
    std::wstring label;
    bool active = false;
    bool primary = false;
    bool is_win_ctrl = false;
};

struct AppState {
    CameraClient* client = nullptr;
    HWND hwnd = nullptr;
    HICON header_icon = nullptr;

    std::vector<uint8_t> current_jpeg;
    std::unique_ptr<Gdiplus::Bitmap> current_bmp;
    uint64_t rendered_seq = 0;

    int rotate_steps = 0;   // 0..3 -> 0/90/180/270 deg
    bool mirror_x = false;
    bool circle_mask = true;
    int zoom_mode = 0;      // 0=1.0x, 1=1.5x, 2=2.0x

    std::wstring toast_msg;
    ULONGLONG toast_until = 0;

    ActionId hover_id = ACT_NONE;
    ActionId pressed_id = ACT_NONE;
    bool mouse_tracked = false;
    std::vector<UiButton> buttons;
};

void add_round_rect(Gdiplus::GraphicsPath& path, const Gdiplus::RectF& r, float radius) {
    float d = radius * 2.0f;
    if (d > r.Width) d = r.Width;
    if (d > r.Height) d = r.Height;
    path.AddArc(r.X, r.Y, d, d, 180.0f, 90.0f);
    path.AddArc(r.X + r.Width - d, r.Y, d, d, 270.0f, 90.0f);
    path.AddArc(r.X + r.Width - d, r.Y + r.Height - d, d, d, 0.0f, 90.0f);
    path.AddArc(r.X, r.Y + r.Height - d, d, d, 90.0f, 90.0f);
    path.CloseFigure();
}

std::wstring get_snapshots_dir() {
    PWSTR pics = nullptr;
    std::wstring dir;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Pictures, 0, nullptr, &pics)) && pics) {
        dir = std::wstring(pics) + L"\\WaxCam";
        CoTaskMemFree(pics);
    } else {
        dir = L".\\Snapshots";
    }
    CreateDirectoryW(dir.c_str(), nullptr);
    return dir;
}

std::unique_ptr<Gdiplus::Bitmap> decode_jpeg_from_memory(const uint8_t* data, size_t size, int rotate_steps, bool mirror_x) {
    if (!data || size == 0) return nullptr;
    HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE, size);
    if (!hMem) return nullptr;
    void* ptr = GlobalLock(hMem);
    if (!ptr) {
        GlobalFree(hMem);
        return nullptr;
    }
    std::memcpy(ptr, data, size);
    GlobalUnlock(hMem);

    IStream* stream = nullptr;
    if (FAILED(CreateStreamOnHGlobal(hMem, TRUE, &stream)) || !stream) {
        GlobalFree(hMem);
        return nullptr;
    }

    auto src = std::unique_ptr<Gdiplus::Bitmap>(Gdiplus::Bitmap::FromStream(stream));
    stream->Release();
    if (!src || src->GetLastStatus() != Gdiplus::Ok) return nullptr;

    UINT w = src->GetWidth();
    UINT h = src->GetHeight();
    if (w == 0 || h == 0) return nullptr;

    auto bmp = std::make_unique<Gdiplus::Bitmap>(w, h, PixelFormat32bppPARGB);
    if (!bmp || bmp->GetLastStatus() != Gdiplus::Ok) return nullptr;

    {
        Gdiplus::Graphics g(bmp.get());
        g.DrawImage(src.get(), 0, 0, static_cast<INT>(w), static_cast<INT>(h));
    }

    if (mirror_x) {
        Gdiplus::Rect rc(0, 0, static_cast<INT>(w), static_cast<INT>(h));
        Gdiplus::BitmapData bd{};
        if (bmp->LockBits(&rc, Gdiplus::ImageLockModeRead | Gdiplus::ImageLockModeWrite, PixelFormat32bppPARGB, &bd) == Gdiplus::Ok) {
            if (bd.Stride == static_cast<INT>(w * 4)) {
                asm_mirror_bgra32(static_cast<uint32_t*>(bd.Scan0), static_cast<int>(w), static_cast<int>(h));
            }
            bmp->UnlockBits(&bd);
        }
    }

    switch (rotate_steps & 3) {
        case 1: bmp->RotateFlip(Gdiplus::Rotate90FlipNone); break;
        case 2: bmp->RotateFlip(Gdiplus::Rotate180FlipNone); break;
        case 3: bmp->RotateFlip(Gdiplus::Rotate270FlipNone); break;
        default: break;
    }

    return bmp;
}

std::wstring save_snapshot(const std::vector<uint8_t>& jpeg) {
    if (jpeg.empty()) return L"No video frame yet";

    std::wstring dir = get_snapshots_dir();
    SYSTEMTIME st{};
    GetLocalTime(&st);
    wchar_t name[260];
    swprintf_s(name, L"%s\\waxcam_%04d%02d%02d_%02d%02d%02d.jpg",
               dir.c_str(), st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);

    HANDLE hFile = CreateFileW(name, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hFile == INVALID_HANDLE_VALUE) return L"Snapshot save failed";

    DWORD written = 0;
    BOOL ok = WriteFile(hFile, jpeg.data(), static_cast<DWORD>(jpeg.size()), &written, nullptr);
    CloseHandle(hFile);
    return ok ? L"Saved to Pictures\\WaxCam" : L"Snapshot write failed";
}

void show_toast(AppState* st, const std::wstring& msg) {
    if (!st) return;
    st->toast_msg = msg;
    st->toast_until = GetTickCount64() + 2200;
}

void refresh_frame(AppState* st) {
    if (!st || !st->client) return;
    std::vector<uint8_t> jpeg;
    uint64_t seq = 0;
    if (st->client->copy_latest_frame(jpeg, seq) && seq != st->rendered_seq) {
        auto bmp = decode_jpeg_from_memory(jpeg.data(), jpeg.size(), st->rotate_steps, st->mirror_x);
        if (bmp) {
            st->current_jpeg = std::move(jpeg);
            st->current_bmp = std::move(bmp);
            st->rendered_seq = seq;
        }
    }
}

void rebuild_decoded_bitmap(AppState* st) {
    if (!st || st->current_jpeg.empty()) return;
    auto bmp = decode_jpeg_from_memory(st->current_jpeg.data(), st->current_jpeg.size(), st->rotate_steps, st->mirror_x);
    if (bmp) st->current_bmp = std::move(bmp);
}

void trigger_action(HWND hwnd, AppState* st, ActionId id) {
    if (!st) return;
    switch (id) {
        case ACT_SNAPSHOT:
            show_toast(st, save_snapshot(st->current_jpeg));
            break;
        case ACT_ROTATE:
            st->rotate_steps = (st->rotate_steps + 1) & 3;
            rebuild_decoded_bitmap(st);
            show_toast(st, L"Rotated " + std::to_wstring(st->rotate_steps * 90) + L"\u00B0");
            break;
        case ACT_MIRROR:
            st->mirror_x = !st->mirror_x;
            rebuild_decoded_bitmap(st);
            show_toast(st, st->mirror_x ? L"Mirror: On" : L"Mirror: Off");
            break;
        case ACT_CIRCLE:
            st->circle_mask = !st->circle_mask;
            show_toast(st, st->circle_mask ? L"View: Otoscope Circle" : L"View: Full Frame");
            break;
        case ACT_ZOOM:
            st->zoom_mode = (st->zoom_mode + 1) % 3;
            show_toast(st, st->zoom_mode == 0 ? L"Zoom: 1.0x" : (st->zoom_mode == 1 ? L"Zoom: 1.5x" : L"Zoom: 2.0x"));
            break;
        case ACT_FOLDER: {
            std::wstring dir = get_snapshots_dir();
            ShellExecuteW(hwnd, L"open", dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            break;
        }
        case ACT_MINIMIZE:
            ShowWindow(hwnd, SW_MINIMIZE);
            return;
        case ACT_MAXIMIZE:
            ShowWindow(hwnd, IsZoomed(hwnd) ? SW_RESTORE : SW_MAXIMIZE);
            return;
        case ACT_CLOSE:
            PostMessageW(hwnd, WM_CLOSE, 0, 0);
            return;
        default:
            break;
    }
    InvalidateRect(hwnd, nullptr, FALSE);
}

void layout_buttons(AppState* st, int win_w, int win_h) {
    st->buttons.clear();

    // Top-right merged window control buttons
    float wx = static_cast<float>(win_w) - 8.0f;
    float wy = 7.0f;
    UiButton btn_close{ ACT_CLOSE, Gdiplus::RectF(wx - kWinBtnW, wy, static_cast<float>(kWinBtnW), static_cast<float>(kWinBtnH)), L"", false, false, true };
    wx -= kWinBtnW;
    UiButton btn_max{ ACT_MAXIMIZE, Gdiplus::RectF(wx - kWinBtnW, wy, static_cast<float>(kWinBtnW), static_cast<float>(kWinBtnH)), L"", false, false, true };
    wx -= kWinBtnW;
    UiButton btn_min{ ACT_MINIMIZE, Gdiplus::RectF(wx - kWinBtnW, wy, static_cast<float>(kWinBtnW), static_cast<float>(kWinBtnH)), L"", false, false, true };
    st->buttons.push_back(btn_min);
    st->buttons.push_back(btn_max);
    st->buttons.push_back(btn_close);

    // Bottom floating dock buttons
    wchar_t rot_lbl[32];
    swprintf_s(rot_lbl, L"Rotate %d\u00B0", st->rotate_steps * 90);
    const wchar_t* zoom_lbl = (st->zoom_mode == 0) ? L"Zoom 1x" : (st->zoom_mode == 1 ? L"Zoom 1.5x" : L"Zoom 2x");

    struct Spec { ActionId id; std::wstring label; float w; bool active; bool primary; };
    std::vector<Spec> specs = {
        { ACT_SNAPSHOT, L"Snapshot",                         104.0f, false, true  },
        { ACT_ROTATE,   rot_lbl,                              96.0f, st->rotate_steps != 0, false },
        { ACT_MIRROR,   L"Mirror",                            82.0f, st->mirror_x, false },
        { ACT_CIRCLE,   st->circle_mask ? L"Circle" : L"Full", 82.0f, st->circle_mask, false },
        { ACT_ZOOM,     zoom_lbl,                             92.0f, st->zoom_mode != 0, false },
        { ACT_FOLDER,   L"Captures",                          90.0f, false, false },
    };

    constexpr float gap = 8.0f;
    constexpr float btn_h = 36.0f;
    float total_w = 0.0f;
    for (size_t i = 0; i < specs.size(); ++i) {
        total_w += specs[i].w + (i + 1 < specs.size() ? gap : 0.0f);
    }

    float start_x = (static_cast<float>(win_w) - total_w) * 0.5f;
    float btn_y = static_cast<float>(win_h - kDockZoneH) + (static_cast<float>(kDockZoneH) - btn_h) * 0.5f;

    float x = start_x;
    for (const auto& s : specs) {
        UiButton b{};
        b.id = s.id;
        b.label = s.label;
        b.rect = Gdiplus::RectF(x, btn_y, s.w, btn_h);
        b.active = s.active;
        b.primary = s.primary;
        st->buttons.push_back(std::move(b));
        x += s.w + gap;
    }
}

void draw_pill(Gdiplus::Graphics& g, const Gdiplus::RectF& r, float radius,
               Gdiplus::Color fill, Gdiplus::Color border, float border_w = 1.0f) {
    Gdiplus::GraphicsPath p;
    add_round_rect(p, r, radius);
    Gdiplus::SolidBrush br(fill);
    g.FillPath(&br, &p);
    if (border_w > 0.0f) {
        Gdiplus::Pen pen(border, border_w);
        g.DrawPath(&pen, &p);
    }
}

void draw_text_centered(Gdiplus::Graphics& g, const std::wstring& txt, const Gdiplus::Font& font,
                        Gdiplus::Color color, const Gdiplus::RectF& rect) {
    Gdiplus::SolidBrush br(color);
    Gdiplus::StringFormat fmt;
    fmt.SetAlignment(Gdiplus::StringAlignmentCenter);
    fmt.SetLineAlignment(Gdiplus::StringAlignmentCenter);
    fmt.SetTrimming(Gdiplus::StringTrimmingEllipsisCharacter);
    g.DrawString(txt.c_str(), -1, &font, rect, &fmt, &br);
}

void draw_win_controls(Gdiplus::Graphics& g, const AppState* st, HWND hwnd) {
    bool zoomed = IsZoomed(hwnd) != FALSE;
    for (const auto& b : st->buttons) {
        if (!b.is_win_ctrl) continue;
        bool hover = (st->hover_id == b.id);
        bool pressed = (st->pressed_id == b.id);

        if (hover || pressed) {
            Gdiplus::Color bg = (b.id == ACT_CLOSE)
                ? (pressed ? Gdiplus::Color(255, 185, 28, 28) : Gdiplus::Color(255, 220, 38, 38))
                : (pressed ? Gdiplus::Color(255, 42, 52, 72) : Gdiplus::Color(255, 30, 38, 54));
            draw_pill(g, b.rect, 8.0f, bg, Gdiplus::Color(0, 0, 0, 0), 0.0f);
        }

        Gdiplus::Color fg = (hover && b.id == ACT_CLOSE)
            ? Gdiplus::Color(255, 255, 255, 255)
            : Gdiplus::Color(255, 194, 206, 226);
        Gdiplus::Pen pen(fg, 1.4f);

        float cx = b.rect.X + b.rect.Width * 0.5f;
        float cy = b.rect.Y + b.rect.Height * 0.5f;

        if (b.id == ACT_MINIMIZE) {
            g.DrawLine(&pen, cx - 5.0f, cy, cx + 5.0f, cy);
        } else if (b.id == ACT_MAXIMIZE) {
            if (zoomed) {
                g.DrawRectangle(&pen, cx - 4.0f, cy - 3.0f, 8.0f, 8.0f);
                g.DrawLine(&pen, cx - 2.0f, cy - 5.0f, cx + 6.0f, cy - 5.0f);
                g.DrawLine(&pen, cx + 6.0f, cy - 5.0f, cx + 6.0f, cy + 3.0f);
            } else {
                g.DrawRectangle(&pen, cx - 5.0f, cy - 5.0f, 10.0f, 10.0f);
            }
        } else if (b.id == ACT_CLOSE) {
            g.DrawLine(&pen, cx - 4.5f, cy - 4.5f, cx + 4.5f, cy + 4.5f);
            g.DrawLine(&pen, cx + 4.5f, cy - 4.5f, cx - 4.5f, cy + 4.5f);
        }
    }
}

void paint_window(HWND hwnd, AppState* st) {
    PAINTSTRUCT ps{};
    HDC hdc = BeginPaint(hwnd, &ps);

    RECT rc{};
    GetClientRect(hwnd, &rc);
    int win_w = rc.right - rc.left;
    int win_h = rc.bottom - rc.top;
    if (win_w <= 0 || win_h <= 0) {
        EndPaint(hwnd, &ps);
        return;
    }

    layout_buttons(st, win_w, win_h);

    HDC mem_dc = CreateCompatibleDC(hdc);
    HBITMAP mem_bmp = CreateCompatibleBitmap(hdc, win_w, win_h);
    HGDIOBJ old_bmp = SelectObject(mem_dc, mem_bmp);

    {
        Gdiplus::Graphics g(mem_dc);
        g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        g.SetTextRenderingHint(Gdiplus::TextRenderingHintClearTypeGridFit);
        g.SetInterpolationMode(Gdiplus::InterpolationModeHighQualityBilinear);

        Gdiplus::FontFamily ff(L"Segoe UI");
        Gdiplus::Font font_brand(&ff, 15.0f, Gdiplus::FontStyleBold, Gdiplus::UnitPixel);
        Gdiplus::Font font_ui(&ff, 12.5f, Gdiplus::FontStyleBold, Gdiplus::UnitPixel);
        Gdiplus::Font font_sub(&ff, 12.0f, Gdiplus::FontStyleRegular, Gdiplus::UnitPixel);
        Gdiplus::Font font_hero(&ff, 15.0f, Gdiplus::FontStyleRegular, Gdiplus::UnitPixel);

        // 1. Unified seamless canvas (zero separate black header bar!)
        {
            Gdiplus::LinearGradientBrush bg(
                Gdiplus::Point(0, 0), Gdiplus::Point(0, win_h),
                Gdiplus::Color(255, 11, 15, 24), Gdiplus::Color(255, 17, 23, 36));
            g.FillRectangle(&bg, 0, 0, win_w, win_h);

            // Subtle 1px outer border when not maximized so window edges stay crisp
            if (!IsZoomed(hwnd)) {
                Gdiplus::Pen edge_pen(Gdiplus::Color(255, 36, 46, 66), 1.0f);
                g.DrawRectangle(&edge_pen, 0, 0, win_w - 1, win_h - 1);
            }
        }

        CameraTelemetry tel = st->client ? st->client->get_telemetry() : CameraTelemetry{};

        // 2. Merged Top Strip: Brand icon + "WaxCam" + Status Pill (left)
        if (st->header_icon) {
            DrawIconEx(mem_dc, 16, 12, st->header_icon, 24, 24, 0, nullptr, DI_NORMAL);
        }
        {
            Gdiplus::SolidBrush txt_br(Gdiplus::Color(255, 240, 245, 255));
            Gdiplus::StringFormat lfmt;
            lfmt.SetAlignment(Gdiplus::StringAlignmentNear);
            lfmt.SetLineAlignment(Gdiplus::StringAlignmentCenter);
            g.DrawString(L"WaxCam", -1, &font_brand,
                         Gdiplus::RectF(48.0f, 0.0f, 84.0f, static_cast<float>(kHeaderH)), &lfmt, &txt_br);
        }
        {
            Gdiplus::RectF pill(128.0f, 11.0f, tel.connected ? 74.0f : 114.0f, 26.0f);
            Gdiplus::Color fill = tel.connected ? Gdiplus::Color(40, 34, 197, 94) : Gdiplus::Color(38, 245, 158, 11);
            Gdiplus::Color border = tel.connected ? Gdiplus::Color(150, 34, 197, 94) : Gdiplus::Color(135, 245, 158, 11);
            Gdiplus::Color dot_col = tel.connected ? Gdiplus::Color(255, 74, 222, 128) : Gdiplus::Color(255, 251, 191, 36);
            draw_pill(g, pill, 13.0f, fill, border);
            Gdiplus::SolidBrush dot_br(dot_col);
            g.FillEllipse(&dot_br, pill.X + 10.0f, pill.Y + 9.0f, 8.0f, 8.0f);

            Gdiplus::SolidBrush tbr(dot_col);
            Gdiplus::StringFormat lfmt;
            lfmt.SetAlignment(Gdiplus::StringAlignmentNear);
            lfmt.SetLineAlignment(Gdiplus::StringAlignmentCenter);
            g.DrawString(tel.connected ? L"LIVE" : L"SEARCHING", -1, &font_ui,
                         Gdiplus::RectF(pill.X + 23.0f, pill.Y, pill.Width - 26.0f, pill.Height), &lfmt, &tbr);
        }

        // Merged Top Strip: Telemetry + Battery + Window Controls (right)
        {
            float right_x = static_cast<float>(win_w) - (kWinBtnW * 3.0f) - 20.0f;

            float bat_w = 100.0f;
            if (right_x - bat_w > 245.0f) {
                Gdiplus::RectF bat_pill(right_x - bat_w, 11.0f, bat_w, 26.0f);
                draw_pill(g, bat_pill, 13.0f, Gdiplus::Color(200, 22, 29, 44), Gdiplus::Color(255, 42, 54, 76));

                Gdiplus::RectF bat_body(bat_pill.X + 10.0f, bat_pill.Y + 7.5f, 20.0f, 11.0f);
                Gdiplus::Pen bat_pen(Gdiplus::Color(255, 148, 163, 184), 1.3f);
                g.DrawRectangle(&bat_pen, bat_body);
                Gdiplus::SolidBrush tip_br(Gdiplus::Color(255, 148, 163, 184));
                g.FillRectangle(&tip_br, bat_body.X + bat_body.Width + 1.0f, bat_body.Y + 3.0f, 2.2f, 5.0f);

                int pct = tel.battery_percent;
                float fill_frac = (pct >= 0) ? (std::clamp(pct, 0, 100) / 100.0f) : 0.0f;
                Gdiplus::Color bat_col = Gdiplus::Color(255, 74, 222, 128);
                if (tel.charging) bat_col = Gdiplus::Color(255, 56, 189, 248);
                else if (pct >= 0 && pct <= 20) bat_col = Gdiplus::Color(255, 248, 113, 113);
                if (fill_frac > 0.0f) {
                    Gdiplus::SolidBrush fill_br(bat_col);
                    g.FillRectangle(&fill_br, bat_body.X + 2.0f, bat_body.Y + 2.0f,
                                    (bat_body.Width - 4.0f) * fill_frac, bat_body.Height - 4.0f);
                }

                wchar_t bat_txt[24] = L"--";
                if (tel.battery_full) swprintf_s(bat_txt, L"FULL");
                else if (tel.charging) swprintf_s(bat_txt, L"CHG");
                else if (pct >= 0) swprintf_s(bat_txt, L"%d%%", pct);
                draw_text_centered(g, bat_txt, font_ui, Gdiplus::Color(255, 226, 232, 240),
                                   Gdiplus::RectF(bat_pill.X + 34.0f, bat_pill.Y, bat_pill.Width - 38.0f, bat_pill.Height));

                right_x -= (bat_w + 8.0f);
            }

            if (tel.connected) {
                UINT vw = st->current_bmp ? st->current_bmp->GetWidth() : tel.width;
                UINT vh = st->current_bmp ? st->current_bmp->GetHeight() : tel.height;
                wchar_t stats_txt[64];
                swprintf_s(stats_txt, L"%ux%u  \u2022  %.1f fps  \u2022  %s",
                           vw, vh, tel.fps, (tel.packet_mode == 2) ? L"0x66" : L"UDP");
                float stats_w = 194.0f;
                if (right_x - stats_w > 225.0f) {
                    Gdiplus::RectF sp(right_x - stats_w, 11.0f, stats_w, 26.0f);
                    draw_pill(g, sp, 13.0f, Gdiplus::Color(200, 22, 29, 44), Gdiplus::Color(255, 42, 54, 76));
                    draw_text_centered(g, stats_txt, font_sub, Gdiplus::Color(255, 168, 183, 206), sp);
                }
            } else {
                float host_w = 144.0f;
                if (right_x - host_w > 255.0f) {
                    Gdiplus::RectF hp(right_x - host_w, 11.0f, host_w, 26.0f);
                    draw_pill(g, hp, 13.0f, Gdiplus::Color(200, 22, 29, 44), Gdiplus::Color(255, 42, 54, 76));
                    draw_text_centered(g, L"192.168.0.10:8032", font_sub, Gdiplus::Color(255, 140, 155, 180), hp);
                }
            }

            draw_win_controls(g, st, hwnd);
        }

        // 3. Camera Viewport
        int view_x = 20;
        int view_y = kHeaderH + 8;
        int view_w = win_w - 40;
        int view_h = win_h - kHeaderH - kDockZoneH - 12;

        if (st->current_bmp && view_w > 40 && view_h > 40) {
            UINT iw = st->current_bmp->GetWidth();
            UINT ih = st->current_bmp->GetHeight();
            double sx = static_cast<double>(view_w) / iw;
            double sy = static_cast<double>(view_h) / ih;
            double base_scale = (sx < sy) ? sx : sy;
            double zoom_mult = (st->zoom_mode == 1) ? 1.5 : (st->zoom_mode == 2 ? 2.0 : 1.0);

            int draw_w = static_cast<int>(iw * base_scale * zoom_mult);
            int draw_h = static_cast<int>(ih * base_scale * zoom_mult);
            int draw_x = view_x + (view_w - draw_w) / 2;
            int draw_y = view_y + (view_h - draw_h) / 2;

            if (st->circle_mask) {
                int fit_w = static_cast<int>(iw * base_scale);
                int fit_h = static_cast<int>(ih * base_scale);
                int side = (fit_w < fit_h) ? fit_w : fit_h;
                float cx = static_cast<float>(view_x + (view_w - side) / 2);
                float cy = static_cast<float>(view_y + (view_h - side) / 2);

                Gdiplus::Pen halo_pen(Gdiplus::Color(45, 56, 189, 248), 8.0f);
                g.DrawEllipse(&halo_pen, cx - 2.0f, cy - 2.0f, static_cast<float>(side) + 4.0f, static_cast<float>(side) + 4.0f);

                Gdiplus::GraphicsPath clip;
                clip.AddEllipse(cx, cy, static_cast<float>(side), static_cast<float>(side));
                g.SetClip(&clip);
                g.DrawImage(st->current_bmp.get(), draw_x, draw_y, draw_w, draw_h);
                g.ResetClip();

                Gdiplus::Pen ring_pen(Gdiplus::Color(220, 56, 189, 248), 2.0f);
                g.DrawEllipse(&ring_pen, cx, cy, static_cast<float>(side), static_cast<float>(side));
            } else {
                int box_w = static_cast<int>(iw * base_scale);
                int box_h = static_cast<int>(ih * base_scale);
                float bx = static_cast<float>(view_x + (view_w - box_w) / 2);
                float by = static_cast<float>(view_y + (view_h - box_h) / 2);
                Gdiplus::RectF box(bx, by, static_cast<float>(box_w), static_cast<float>(box_h));

                Gdiplus::GraphicsPath clip;
                add_round_rect(clip, box, 14.0f);
                g.SetClip(&clip);
                g.DrawImage(st->current_bmp.get(), draw_x, draw_y, draw_w, draw_h);
                g.ResetClip();

                Gdiplus::Pen frame_pen(Gdiplus::Color(200, 48, 63, 88), 1.5f);
                g.DrawPath(&frame_pen, &clip);
            }
        } else if (view_w > 120 && view_h > 100) {
            int side = std::min(view_w, view_h) * 68 / 100;
            if (side > 380) side = 380;
            float cx = static_cast<float>(view_x + (view_w - side) / 2);
            float cy = static_cast<float>(view_y + (view_h - side) / 2);

            Gdiplus::SolidBrush disk(Gdiplus::Color(255, 17, 23, 36));
            g.FillEllipse(&disk, cx, cy, static_cast<float>(side), static_cast<float>(side));

            Gdiplus::Pen ring1(Gdiplus::Color(110, 56, 189, 248), 2.0f);
            g.DrawEllipse(&ring1, cx, cy, static_cast<float>(side), static_cast<float>(side));
            Gdiplus::Pen ring2(Gdiplus::Color(45, 56, 189, 248), 1.2f);
            g.DrawEllipse(&ring2, cx + 16.0f, cy + 16.0f, static_cast<float>(side) - 32.0f, static_cast<float>(side) - 32.0f);

            Gdiplus::RectF text_rc(cx + 28.0f, cy + 28.0f, static_cast<float>(side) - 56.0f, static_cast<float>(side) - 56.0f);
            draw_text_centered(g,
                               L"Waiting for Otoscope Signal\n\n"
                               L"1. Power on your WaxCam device\n"
                               L"2. Connect Windows Wi-Fi to its hotspot\n"
                               L"3. Live video starts automatically",
                               font_hero, Gdiplus::Color(255, 185, 198, 220), text_rc);
        }

        // 4. Floating Toast Notification
        if (!st->toast_msg.empty() && GetTickCount64() < st->toast_until) {
            float tw = 230.0f;
            float th = 30.0f;
            Gdiplus::RectF tr((static_cast<float>(win_w) - tw) * 0.5f, static_cast<float>(kHeaderH + 14), tw, th);
            draw_pill(g, tr, 15.0f, Gdiplus::Color(235, 22, 30, 46), Gdiplus::Color(200, 56, 189, 248), 1.2f);
            draw_text_centered(g, st->toast_msg, font_ui, Gdiplus::Color(255, 240, 246, 255), tr);
        }

        // 5. Bottom Floating Control Dock
        const UiButton* dock_first = nullptr;
        const UiButton* dock_last = nullptr;
        for (const auto& b : st->buttons) {
            if (b.is_win_ctrl) continue;
            if (!dock_first) dock_first = &b;
            dock_last = &b;
        }
        if (dock_first && dock_last) {
            float left = dock_first->rect.X - 10.0f;
            float right = dock_last->rect.X + dock_last->rect.Width + 10.0f;
            float top = dock_first->rect.Y - 8.0f;
            float h = dock_first->rect.Height + 16.0f;
            Gdiplus::RectF dock(left, top, right - left, h);
            draw_pill(g, dock, 16.0f, Gdiplus::Color(240, 18, 24, 36), Gdiplus::Color(255, 38, 49, 69), 1.0f);

            for (const auto& b : st->buttons) {
                if (b.is_win_ctrl) continue;
                bool hover = (st->hover_id == b.id);
                bool pressed = (st->pressed_id == b.id);

                Gdiplus::Color fill(255, 29, 37, 54);
                Gdiplus::Color border(255, 48, 60, 84);
                Gdiplus::Color txt(255, 218, 228, 244);

                if (b.primary) {
                    fill = pressed ? Gdiplus::Color(255, 29, 78, 216)
                                   : (hover ? Gdiplus::Color(255, 59, 130, 246) : Gdiplus::Color(255, 37, 99, 235));
                    border = Gdiplus::Color(255, 96, 165, 250);
                    txt = Gdiplus::Color(255, 255, 255, 255);
                } else if (b.active) {
                    fill = pressed ? Gdiplus::Color(255, 22, 60, 96)
                                   : (hover ? Gdiplus::Color(255, 28, 78, 120) : Gdiplus::Color(255, 21, 56, 86));
                    border = Gdiplus::Color(255, 56, 189, 248);
                    txt = Gdiplus::Color(255, 186, 230, 253);
                } else if (hover || pressed) {
                    fill = pressed ? Gdiplus::Color(255, 36, 46, 66) : Gdiplus::Color(255, 42, 53, 76);
                    border = Gdiplus::Color(255, 76, 94, 128);
                }

                draw_pill(g, b.rect, 10.0f, fill, border, 1.0f);
                draw_text_centered(g, b.label, font_ui, txt, b.rect);
            }
        }
    }

    BitBlt(hdc, 0, 0, win_w, win_h, mem_dc, 0, 0, SRCCOPY);
    SelectObject(mem_dc, old_bmp);
    DeleteObject(mem_bmp);
    DeleteDC(mem_dc);
    EndPaint(hwnd, &ps);
}

ActionId hit_test_button(const AppState* st, int x, int y) {
    if (!st) return ACT_NONE;
    Gdiplus::PointF pt(static_cast<float>(x), static_cast<float>(y));
    for (const auto& b : st->buttons) {
        if (b.rect.Contains(pt)) return b.id;
    }
    return ACT_NONE;
}

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto* st = reinterpret_cast<AppState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));

    switch (msg) {
        case WM_CREATE: {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
            st = static_cast<AppState*>(cs->lpCreateParams);
            st->hwnd = hwnd;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(st));

            DWORD corner_pref = 2; // DWMWCP_ROUND
            DwmSetWindowAttribute(hwnd, 33 /*DWMWA_WINDOW_CORNER_PREFERENCE*/, &corner_pref, sizeof(corner_pref));
            MARGINS shadow{ 0, 0, 1, 0 };
            DwmExtendFrameIntoClientArea(hwnd, &shadow);

            SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
                         SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);

            SetTimer(hwnd, 1, 500, nullptr);
            return 0;
        }
        case WM_NCCALCSIZE: {
            if (wParam == TRUE) {
                auto* ncp = reinterpret_cast<NCCALCSIZE_PARAMS*>(lParam);
                if (IsZoomed(hwnd)) {
                    int fx = GetSystemMetrics(SM_CXSIZEFRAME) + GetSystemMetrics(SM_CXPADDEDBORDER);
                    int fy = GetSystemMetrics(SM_CYSIZEFRAME) + GetSystemMetrics(SM_CXPADDEDBORDER);
                    ncp->rgrc[0].left += fx;
                    ncp->rgrc[0].right -= fx;
                    ncp->rgrc[0].top += fy;
                    ncp->rgrc[0].bottom -= fy;
                }
                return 0;
            }
            break;
        }
        case WM_NCHITTEST: {
            POINT pt{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
            ScreenToClient(hwnd, &pt);
            RECT rc{};
            GetClientRect(hwnd, &rc);

            if (!IsZoomed(hwnd)) {
                constexpr int kBorder = 6;
                bool l = pt.x < kBorder;
                bool r = pt.x >= rc.right - kBorder;
                bool t = pt.y < kBorder;
                bool b = pt.y >= rc.bottom - kBorder;
                if (t && l) return HTTOPLEFT;
                if (t && r) return HTTOPRIGHT;
                if (b && l) return HTBOTTOMLEFT;
                if (b && r) return HTBOTTOMRIGHT;
                if (l) return HTLEFT;
                if (r) return HTRIGHT;
                if (t) return HTTOP;
                if (b) return HTBOTTOM;
            }

            if (pt.y < kHeaderH) {
                ActionId hit = hit_test_button(st, pt.x, pt.y);
                if (hit != ACT_NONE) return HTCLIENT;
                return HTCAPTION;
            }
            return HTCLIENT;
        }
        case WM_GETMINMAXINFO: {
            auto* mmi = reinterpret_cast<MINMAXINFO*>(lParam);
            mmi->ptMinTrackSize.x = 640;
            mmi->ptMinTrackSize.y = 500;
            return 0;
        }
        case WM_SIZE:
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        case WM_MOUSEMOVE: {
            if (!st) break;
            if (!st->mouse_tracked) {
                TRACKMOUSEEVENT tme{ sizeof(tme), TME_LEAVE, hwnd, 0 };
                TrackMouseEvent(&tme);
                st->mouse_tracked = true;
            }
            int x = GET_X_LPARAM(lParam);
            int y = GET_Y_LPARAM(lParam);
            ActionId hit = hit_test_button(st, x, y);
            if (hit != st->hover_id) {
                st->hover_id = hit;
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        }
        case WM_MOUSELEAVE:
            if (st) {
                st->mouse_tracked = false;
                if (st->hover_id != ACT_NONE || st->pressed_id != ACT_NONE) {
                    st->hover_id = ACT_NONE;
                    st->pressed_id = ACT_NONE;
                    InvalidateRect(hwnd, nullptr, FALSE);
                }
            }
            return 0;
        case WM_LBUTTONDOWN:
            if (st) {
                int x = GET_X_LPARAM(lParam);
                int y = GET_Y_LPARAM(lParam);
                ActionId hit = hit_test_button(st, x, y);
                if (hit != ACT_NONE) {
                    st->pressed_id = hit;
                    SetCapture(hwnd);
                    InvalidateRect(hwnd, nullptr, FALSE);
                }
            }
            return 0;
        case WM_LBUTTONUP:
            if (st && st->pressed_id != ACT_NONE) {
                ReleaseCapture();
                int x = GET_X_LPARAM(lParam);
                int y = GET_Y_LPARAM(lParam);
                ActionId hit = hit_test_button(st, x, y);
                ActionId fired = (hit == st->pressed_id) ? hit : ACT_NONE;
                st->pressed_id = ACT_NONE;
                if (fired != ACT_NONE) {
                    trigger_action(hwnd, st, fired);
                } else {
                    InvalidateRect(hwnd, nullptr, FALSE);
                }
            }
            return 0;
        case WM_KEYDOWN:
            if (st) {
                switch (wParam) {
                    case VK_SPACE:
                    case 'S': trigger_action(hwnd, st, ACT_SNAPSHOT); break;
                    case 'R': trigger_action(hwnd, st, ACT_ROTATE); break;
                    case 'M': trigger_action(hwnd, st, ACT_MIRROR); break;
                    case 'C': trigger_action(hwnd, st, ACT_CIRCLE); break;
                    case 'Z': trigger_action(hwnd, st, ACT_ZOOM); break;
                    case 'F': trigger_action(hwnd, st, ACT_FOLDER); break;
                }
            }
            return 0;
        case WM_SETCURSOR:
            if (LOWORD(lParam) == HTCLIENT && st) {
                ActionId hit = st->hover_id;
                bool hand = (hit != ACT_NONE && hit != ACT_MINIMIZE && hit != ACT_MAXIMIZE && hit != ACT_CLOSE);
                SetCursor(LoadCursorW(nullptr, hand ? IDC_HAND : IDC_ARROW));
                return TRUE;
            }
            break;
        case WM_APP_NEW_FRAME:
            refresh_frame(st);
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        case WM_TIMER:
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT:
            if (st) paint_window(hwnd, st);
            return 0;
        case WM_DESTROY:
            KillTimer(hwnd, 1);
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

} // namespace

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, PWSTR lpCmdLine, int nCmdShow) {
    SetProcessDPIAware();

    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        MessageBoxW(nullptr, L"Winsock initialization failed.", L"WaxCam", MB_ICONERROR);
        return 1;
    }

    bool debug_log = false;
    std::string target_ip = "192.168.0.10";
    if (lpCmdLine && *lpCmdLine && wcsstr(lpCmdLine, L"--debug") != nullptr) {
        debug_log = true;
        AllocConsole();
        FILE* f = nullptr;
        freopen_s(&f, "CONOUT$", "w", stdout);
    }

    Gdiplus::GdiplusStartupInput gdi_in{};
    ULONG_PTR gdi_token = 0;
    Gdiplus::GdiplusStartup(&gdi_token, &gdi_in, nullptr);

    CameraClient client(target_ip, 8032, 50000);
    AppState state{};
    state.client = &client;
    state.header_icon = static_cast<HICON>(LoadImageW(hInstance, MAKEINTRESOURCEW(1), IMAGE_ICON, 24, 24, LR_DEFAULTCOLOR));

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInstance;
    wc.hIcon = LoadIconW(hInstance, MAKEINTRESOURCEW(1));
    wc.hIconSm = static_cast<HICON>(LoadImageW(hInstance, MAKEINTRESOURCEW(1), IMAGE_ICON, 16, 16, LR_DEFAULTCOLOR));
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = L"WaxCamWnd";
    RegisterClassExW(&wc);

    HWND hwnd = CreateWindowExW(
        0, wc.lpszClassName, L"WaxCam",
        WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, CW_USEDEFAULT, CW_USEDEFAULT, 880, 720,
        nullptr, nullptr, hInstance, &state
    );

    if (!hwnd) {
        Gdiplus::GdiplusShutdown(gdi_token);
        WSACleanup();
        return 1;
    }

    client.start([hwnd]() {
        PostMessageW(hwnd, WM_APP_NEW_FRAME, 0, 0);
    }, debug_log);

    ShowWindow(hwnd, nCmdShow);
    UpdateWindow(hwnd);

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    client.stop();
    if (state.header_icon) DestroyIcon(state.header_icon);
    Gdiplus::GdiplusShutdown(gdi_token);
    WSACleanup();
    return 0;
}
