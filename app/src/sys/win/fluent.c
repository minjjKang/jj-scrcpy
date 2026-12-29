#define UNICODE
#define _UNICODE
#include "fluent.h"

#include <dwmapi.h>
#include <gdiplus.h>

bool
sc_fluent_init(ULONG_PTR *token) {
    GdiplusStartupInput input = {
        .GdiplusVersion = 1,
        .SuppressExternalCodecs = TRUE,
    };
    return GdiplusStartup(token, &input, NULL) == Ok;
}

void
sc_fluent_shutdown(ULONG_PTR token) {
    if (token) {
        GdiplusShutdown(token);
    }
}

UINT
sc_fluent_dpi(HWND hwnd) {
    typedef UINT (WINAPI *dpi_fn)(HWND);
    dpi_fn get_dpi = (dpi_fn) (void *) GetProcAddress(
        GetModuleHandleW(L"user32.dll"), "GetDpiForWindow");
    UINT dpi = get_dpi ? get_dpi(hwnd) : 0;
    return dpi ? dpi : 96;
}

struct sc_fluent_colors
sc_fluent_colors(void) {
    HIGHCONTRASTW hc = {.cbSize = sizeof(hc)};
    if (SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(hc), &hc, 0)
            && (hc.dwFlags & HCF_HIGHCONTRASTON)) {
        COLORREF bg = GetSysColor(COLOR_WINDOW);
        COLORREF fg = GetSysColor(COLOR_WINDOWTEXT);
        COLORREF accent = GetSysColor(COLOR_HIGHLIGHT);
        return (struct sc_fluent_colors) {
            .background = bg, .canvas = bg, .surface = bg, .hover = bg,
            .pressed = bg, .stroke = fg, .text = fg, .secondary = fg,
            .disabled = GetSysColor(COLOR_GRAYTEXT), .accent = accent,
            .on_accent = GetSysColor(COLOR_HIGHLIGHTTEXT), .selected = accent,
            .success = fg, .error = fg, .error_bg = bg, .high_contrast = true,
        };
    }
    DWORD light = 1, size = sizeof(light);
    RegGetValueW(HKEY_CURRENT_USER,
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
        L"AppsUseLightTheme", RRF_RT_REG_DWORD, NULL, &light, &size);
    if (!light) {
        return (struct sc_fluent_colors) {
            .background = RGB(32, 32, 34), .canvas = RGB(39, 39, 42),
            .surface = RGB(51, 51, 54), .hover = RGB(62, 62, 66),
            .pressed = RGB(45, 45, 49), .stroke = RGB(68, 68, 73),
            .text = RGB(249, 249, 249), .secondary = RGB(196, 196, 203),
            .disabled = RGB(144, 144, 151), .accent = RGB(96, 205, 255),
            .on_accent = RGB(0, 30, 48), .selected = RGB(39, 64, 81),
            .success = RGB(108, 203, 131), .error = RGB(255, 153, 164),
            .error_bg = RGB(67, 35, 40), .dark = true,
        };
    }
    return (struct sc_fluent_colors) {
        .background = RGB(243, 244, 247), .canvas = RGB(251, 252, 254),
        .surface = RGB(255, 255, 255), .hover = RGB(234, 237, 242),
        .pressed = RGB(223, 227, 234), .stroke = RGB(219, 222, 228),
        .text = RGB(27, 29, 34), .secondary = RGB(86, 93, 105),
        .disabled = RGB(133, 138, 148), .accent = RGB(0, 103, 192),
        .on_accent = RGB(255, 255, 255), .selected = RGB(221, 236, 252),
        .success = RGB(15, 123, 15), .error = RGB(177, 14, 28),
        .error_bg = RGB(253, 231, 233),
    };
}

void
sc_fluent_apply_frame(HWND hwnd, const struct sc_fluent_colors *c) {
    // Older versions of DWM ignore unsupported Windows 11 attributes.
    enum { USE_IMMERSIVE_DARK_MODE = 20, CORNER_PREFERENCE = 33,
           CAPTION_COLOR = 35 };
    BOOL dark = c->dark;
    DWORD round = 2;
    COLORREF caption = c->high_contrast ? 0xffffffff : c->background;
    DwmSetWindowAttribute(hwnd, USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));
    DwmSetWindowAttribute(hwnd, CORNER_PREFERENCE, &round, sizeof(round));
    DwmSetWindowAttribute(hwnd, CAPTION_COLOR, &caption, sizeof(caption));
}

static HFONT
make_font(UINT dpi, const wchar_t *face, int height, int weight) {
    return CreateFontW(-MulDiv(height, dpi, 96), 0, 0, 0, weight, FALSE,
                       FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                       CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH,
                       face);
}

void
sc_fluent_set_dpi(struct sc_fluent_theme *t, UINT dpi) {
    t->dpi = dpi;
    t->body = make_font(dpi, L"Segoe UI", 14, FW_NORMAL);
    t->heading = make_font(dpi, L"Segoe UI", 16, FW_SEMIBOLD);
    t->caption = make_font(dpi, L"Segoe UI", 12, FW_NORMAL);
    t->mono = make_font(dpi, L"Consolas", 14, FW_NORMAL);

    const wchar_t *icons = L"Segoe Fluent Icons";
    t->icon = make_font(dpi, icons, 16, FW_NORMAL);
    HDC dc = CreateCompatibleDC(NULL);
    HFONT old = SelectObject(dc, t->icon);
    wchar_t face[LF_FACESIZE];
    bool available = GetTextFaceW(dc, LF_FACESIZE, face)
                  && !lstrcmpiW(face, icons);
    SelectObject(dc, old);
    DeleteDC(dc);
    if (!available) {
        icons = L"Segoe MDL2 Assets";
        DeleteObject(t->icon);
        t->icon = make_font(dpi, icons, 16, FW_NORMAL);
    }
    t->small_icon = make_font(dpi, icons, 12, FW_NORMAL);
}

void
sc_fluent_destroy_fonts(struct sc_fluent_theme *t) {
    DeleteObject(t->body);
    DeleteObject(t->heading);
    DeleteObject(t->caption);
    DeleteObject(t->mono);
    DeleteObject(t->icon);
    DeleteObject(t->small_icon);
}

HBRUSH
sc_fluent_brush(HDC dc, COLORREF color) {
    SetDCBrushColor(dc, color);
    return GetStockObject(DC_BRUSH);
}

void
sc_fluent_text(HDC dc, HFONT font, COLORREF color, RECT rect,
               const wchar_t *text, UINT alignment) {
    HFONT old = SelectObject(dc, font);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, color);
    DrawTextW(dc, text, -1, &rect, alignment | DT_VCENTER | DT_SINGLELINE
                                  | DT_NOPREFIX | DT_END_ELLIPSIS);
    SelectObject(dc, old);
}

static ARGB
argb(COLORREF color) {
    return 0xff000000u | RGB(GetBValue(color), GetGValue(color), GetRValue(color));
}

static GpPath *
rounded_path(float x, float y, float w, float h, float radius) {
    GpPath *path = NULL;
    if (GdipCreatePath(FillModeWinding, &path) != Ok) {
        return NULL;
    }
    float d = radius * 2;
    GdipAddPathArc(path, x, y, d, d, 180, 90);
    GdipAddPathArc(path, x + w - d, y, d, d, 270, 90);
    GdipAddPathArc(path, x + w - d, y + h - d, d, d, 0, 90);
    GdipAddPathArc(path, x, y + h - d, d, d, 90, 90);
    GdipClosePathFigure(path);
    return path;
}

void
sc_fluent_round_rect(HDC dc, RECT rect, int radius, COLORREF fill,
                     COLORREF stroke) {
    GpGraphics *g;
    if (GdipCreateFromHDC(dc, &g) != Ok) {
        FillRect(dc, &rect, sc_fluent_brush(dc, fill));
        return;
    }
    GdipSetSmoothingMode(g, SmoothingModeAntiAlias);
    GdipSetPixelOffsetMode(g, PixelOffsetModeHalf);
    GpPath *path = rounded_path(rect.left + .5f, rect.top + .5f,
                                rect.right - rect.left - 1,
                                rect.bottom - rect.top - 1, radius);
    if (path) {
        GpSolidFill *brush;
        if (GdipCreateSolidFill(argb(fill), &brush) == Ok) {
            GdipFillPath(g, (GpBrush *) brush, path);
            GdipDeleteBrush((GpBrush *) brush);
        }
        GpPen *pen;
        if (GdipCreatePen1(argb(stroke), 1, UnitPixel, &pen) == Ok) {
            GdipDrawPath(g, pen, path);
            GdipDeletePen(pen);
        }
        GdipDeletePath(path);
    }
    GdipDeleteGraphics(g);
}


static void
gradient_box(GpGraphics *g, int x, int y, int w, int h, int r,
             ARGB start, ARGB end) {
    GpPath *path = rounded_path(x, y, w, h, r);
    if (!path) {
        return;
    }
    GpPoint from = {x, y}, to = {x + w, y + h};
    GpLineGradient *brush;
    if (GdipCreateLineBrushI(&from, &to, start, end, WrapModeTile, &brush) == Ok) {
        GdipFillPath(g, (GpBrush *) brush, path);
        GdipDeleteBrush((GpBrush *) brush);
    }
    GdipDeletePath(path);
}

// The illustration and text are rasterized together once per state or DPI change.
static void
draw_devices(HDC dc, UINT dpi, bool dark) {
    GpGraphics *g;
    if (GdipCreateFromHDC(dc, &g) != Ok) {
        return;
    }
    float scale = dpi / 96.f;
    GdipScaleWorldTransform(g, scale, scale, MatrixOrderAppend);
    GdipSetSmoothingMode(g, SmoothingModeAntiAlias);
    GdipSetPixelOffsetMode(g, PixelOffsetModeHalf);

    GpSolidFill *brush;
    if (GdipCreateSolidFill(dark ? 0x184ebaff : 0x155899ff, &brush) == Ok) {
        GdipFillEllipseI(g, (GpBrush *) brush, 82, 2, 136, 136);
        GdipFillEllipseI(g, (GpBrush *) brush, 73, 113, 153, 13);
        GdipDeleteBrush((GpBrush *) brush);
    }

    // Display stand, frame, and overlapping bands of light on the screen.
    gradient_box(g, 122, 92, 24, 21, 2, 0xff6986bb, 0xffaaccf5);
    gradient_box(g, 108, 110, 52, 5, 2, 0xffb3d8ff, 0xff547ab0);
    gradient_box(g, 75, 28, 118, 73, 8, 0xff81baff, 0xff213b81);
    gradient_box(g, 79, 32, 110, 64, 5, 0xff8fefff, 0xff1471ee);
    GpPath *clip = rounded_path(79, 32, 110, 64, 5);
    if (clip) {
        GdipSetClipPath(g, clip, CombineModeReplace);
        GdipRotateWorldTransform(g, -28, MatrixOrderPrepend);
        gradient_box(g, 11, 133, 180, 86, 43, 0xff38dffa, 0xff2843db);
        gradient_box(g, 1, 149, 176, 88, 44, 0xff147bff, 0xff4435cc);
        GdipResetClip(g);
        GdipResetWorldTransform(g);
        GdipScaleWorldTransform(g, scale, scale, MatrixOrderAppend);
        GdipDeletePath(clip);
    }

    gradient_box(g, 173, 47, 48, 78, 10, 0x381a286a, 0x101a286a);
    gradient_box(g, 177, 45, 45, 78, 9, 0xff4269c0, 0xff15275e);
    gradient_box(g, 180, 48, 39, 72, 6, 0xffc1f7ff, 0xff008cde);
    gradient_box(g, 193, 50, 13, 3, 1, 0xff386095, 0xff386095);
    gradient_box(g, 191, 115, 17, 2, 1, 0xffffffff, 0xffcefaff);

    if (GdipCreateSolidFill(0xfff5ffff, &brush) == Ok) {
        const GpPoint bolt[] = {{203, 69}, {190, 86}, {198, 86},
                                {195, 98}, {209, 81}, {201, 81}};
        GdipFillPolygon2I(g, (GpBrush *) brush, bolt, 6);
        GdipSetSolidFillColor(brush, 0xff62baff);
        GdipFillEllipseI(g, (GpBrush *) brush, 55, 70, 6, 6);
        GdipFillEllipseI(g, (GpBrush *) brush, 226, 36, 5, 5);
        GdipFillEllipseI(g, (GpBrush *) brush, 234, 83, 9, 9);
        GdipDeleteBrush((GpBrush *) brush);
    }
    GdipDeleteGraphics(g);
}

enum {
    VIEW_WIDTH = 300,
    VIEW_HEIGHT = 236,
    TITLE_TOP = 152,
    TITLE_BOTTOM = 184,
    BAR_TOP = 186,
    BAR_LEFT = 48,
    BAR_HEIGHT = 4,
};

SDL_Texture *
sc_fluent_waiting_texture(SDL_Renderer *renderer, UINT dpi,
                          const struct sc_fluent_colors *c,
                          enum sc_waiting_view view) {
    int w = MulDiv(VIEW_WIDTH, dpi, 96), h = MulDiv(VIEW_HEIGHT, dpi, 96);
    BITMAPINFO bmi = {
        .bmiHeader = {
            .biSize = sizeof(BITMAPINFOHEADER), .biWidth = w, .biHeight = -h,
            .biPlanes = 1, .biBitCount = 32, .biCompression = BI_RGB,
        },
    };
    HDC dc = CreateCompatibleDC(NULL);
    if (!dc) {
        return NULL;
    }
    void *bits;
    HBITMAP dib = CreateDIBSection(dc, &bmi, DIB_RGB_COLORS, &bits, NULL, 0);
    if (!dib) {
        DeleteDC(dc);
        return NULL;
    }
    HGDIOBJ old = SelectObject(dc, dib);
    RECT rc = {0, 0, w, h};
    FillRect(dc, &rc, sc_fluent_brush(dc, c->canvas));
    draw_devices(dc, dpi, c->dark);
    HFONT title = make_font(dpi, L"Segoe UI", 22, FW_SEMIBOLD);
    HFONT body = make_font(dpi, L"Segoe UI", 14, FW_NORMAL);
    rc.top = MulDiv(TITLE_TOP, dpi, 96);
    rc.bottom = MulDiv(TITLE_BOTTOM, dpi, 96);
    static const struct {
        const wchar_t *title, *line1, *line2;
    } messages[] = {
        [SC_VIEW_IDLE] = {
            L"Connect a device", L"Enable USB debugging on your phone,",
            L"then connect it to this PC.",
        },
        [SC_VIEW_CONNECTING] = {
            L"Connecting\u2026", L"Checking the ADB connection.",
            L"Allow access on your phone if prompted.",
        },
        [SC_VIEW_ROOTING] = {
            L"Connecting\u2026", L"Waiting for ADB root access.", L"",
        },
        [SC_VIEW_PUSH] = {
            L"Connecting\u2026", L"Sending the server to your device.", L"",
        },
        [SC_VIEW_TUNNEL] = {
            L"Connecting\u2026", L"Opening the ADB tunnel.", L"",
        },
        [SC_VIEW_START] = {
            L"Connecting\u2026", L"Starting the server on your device.", L"",
        },
        [SC_VIEW_FIRST_FRAME] = {
            L"Connecting\u2026", L"Waiting for the first video frame.", L"",
        },
        [SC_VIEW_ROOT_FAILED] = {
            L"Auto Root failed", L"Could not verify ADB root access.",
            L"Reconnect or turn off Auto Root.",
        },
    };
    sc_fluent_text(dc, title, c->text, rc, messages[view].title, DT_CENTER);
    bool loading = sc_waiting_view_loading(view);
    if (loading) {
        RECT track = {
            MulDiv(BAR_LEFT, dpi, 96), MulDiv(BAR_TOP, dpi, 96),
            w - MulDiv(BAR_LEFT, dpi, 96),
            MulDiv(BAR_TOP + BAR_HEIGHT, dpi, 96),
        };
        FillRect(dc, &track, sc_fluent_brush(dc, c->stroke));
    }
    int top = loading ? 195 : 191;
    rc.top = MulDiv(top, dpi, 96);
    rc.bottom = MulDiv(top + 20, dpi, 96);
    sc_fluent_text(dc, body, c->secondary, rc, messages[view].line1, DT_CENTER);
    OffsetRect(&rc, 0, MulDiv(20, dpi, 96));
    sc_fluent_text(dc, body, c->secondary, rc, messages[view].line2, DT_CENTER);
    GdiFlush();

    SDL_Texture *tex = NULL;
    SDL_Surface *surface = SDL_CreateSurfaceFrom(w, h, SDL_PIXELFORMAT_XRGB8888,
                                                 bits, w * 4);
    if (surface) {
        tex = SDL_CreateTextureFromSurface(renderer, surface);
        SDL_DestroySurface(surface);
    }
    SelectObject(dc, old);
    DeleteObject(title);
    DeleteObject(body);
    DeleteObject(dib);
    DeleteDC(dc);
    return tex;
}


void
sc_fluent_render_waiting(SDL_Renderer *renderer, SDL_Texture *texture,
                         const SDL_Color *accent) {
    int w, h;
    if (!SDL_GetCurrentRenderOutputSize(renderer, &w, &h) || w <= 0 || h <= 0) {
        return;
    }
    SDL_FRect src = {0, 0, texture->w, texture->h};
    float scale = SDL_min(1.f, (w * .96f) / src.w);
    // In short windows, drop the illustration before shrinking the text.
    if (h < src.h * scale * .8f) {
        src.y = MulDiv(TITLE_TOP, texture->h, VIEW_HEIGHT);
        src.h -= src.y;
        if (h < src.h * scale * .85f) {
            // Keep the bar and status together when dropping the hint.
            int bottom = accent ? 215 : TITLE_BOTTOM;
            src.h = MulDiv(bottom - TITLE_TOP, texture->h, VIEW_HEIGHT);
        }
    }
    scale = SDL_min(scale, h / src.h);
    SDL_FRect dst = {
        .x = (int) ((w - src.w * scale) / 2),
        .y = (int) ((h - src.h * scale) / 2),
        .w = src.w * scale,
        .h = src.h * scale,
    };
    SDL_RenderTexture(renderer, texture, &src, &dst);
    if (accent) {
        float unit = dst.w / VIEW_WIDTH;
        float width = (VIEW_WIDTH - 2 * BAR_LEFT) * unit;
        float phase = (SDL_GetTicks() % 1600) / 1600.f;
        float position = .5f - .5f * SDL_cosf(phase * 2 * SDL_PI_F);
        SDL_FRect bar = {
            .x = dst.x + BAR_LEFT * unit + position * width * .7f,
            .y = dst.y + BAR_TOP * unit - src.y * scale,
            .w = width * .3f,
            .h = BAR_HEIGHT * unit,
        };
        SDL_SetRenderDrawColor(renderer, accent->r, accent->g, accent->b, 255);
        SDL_RenderFillRect(renderer, &bar);
    }
}
