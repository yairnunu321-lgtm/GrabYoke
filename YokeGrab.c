/* Yoke Grab - grab and drag the yoke with the mouse in MSFS 2020 / 2024.
 *
 * Build (mingw-w64):
 *   x86_64-w64-mingw32-gcc -O2 -municode -mwindows -static -o YokeGrab.exe YokeGrab.c -lgdi32 -luser32
 * Needs SimConnect.dll next to the exe.
 */
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#define _WIN32_WINNT 0x0A00
#include <windows.h>
#include <windowsx.h>
#include <math.h>
#include <wchar.h>

#define WM_APP_SHOWMENU (WM_APP + 1)
#define WM_APP_TOGGLE   (WM_APP + 2)
#define WM_APP_SPOTDONE (WM_APP + 3)
#define KEY_COLOR RGB(255, 0, 255)

typedef struct {
    int enabled, autocenter, rudder, throttle, circle;
    int inv_pitch, inv_roll, inv_rudder;
    int sens;    /* 25..300 percent */
    int radius;  /* grab circle radius, pixels */
    int zx, zy;  /* grab circle center, 0..10000 of the sim window */
} Settings;

static Settings S = {1, 1, 1, 1, 1, 0, 0, 0, 100, 130, 5000, 7500};

/* shared with the SimConnect thread, guarded by cs */
static CRITICAL_SECTION cs;
static float roll, pitch, rud; /* -1..1 */
static int grabbing, notches, force_center;

/* main thread only */
static int ruddering, swallow_lup, swallow_rup, spot_mode, key_swallowed, wheel_acc;
static int anchor_x, anchor_y, travel = 130;
static float a_roll, a_pitch, a_rud;
static HWND hMenu, hOverlay;
static float scale = 1.0f;
static HFONT fTitle, fBody, fSmall, fBold;

static volatile LONG running = 1;
static volatile LONG conn_state = 0; /* 0 waiting, 1 connected, 2 dll missing */

static void beside_exe(wchar_t *out, const wchar_t *name) {
    GetModuleFileNameW(NULL, out, MAX_PATH);
    wchar_t *s = wcsrchr(out, L'\\');
    if (s) s[1] = 0; else out[0] = 0;
    wcscat(out, name);
}

/* ---------- settings ---------- */

typedef struct { const wchar_t *key; int *val; int lo, hi; } Field;
static Field fields[] = {
    {L"enabled", &S.enabled, 0, 1},       {L"autocenter", &S.autocenter, 0, 1},
    {L"rudder", &S.rudder, 0, 1},         {L"throttle", &S.throttle, 0, 1},
    {L"circle", &S.circle, 0, 1},         {L"invert_pitch", &S.inv_pitch, 0, 1},
    {L"invert_roll", &S.inv_roll, 0, 1},  {L"invert_rudder", &S.inv_rudder, 0, 1},
    {L"sensitivity", &S.sens, 25, 300},   {L"circle_size", &S.radius, 40, 400},
    {L"yoke_x", &S.zx, 0, 10000},         {L"yoke_y", &S.zy, 0, 10000},
};

static void load_settings(void) {
    wchar_t ini[MAX_PATH];
    beside_exe(ini, L"YokeGrab.ini");
    for (size_t i = 0; i < sizeof fields / sizeof *fields; i++) {
        int v = (int)GetPrivateProfileIntW(L"YokeGrab", fields[i].key, *fields[i].val, ini);
        if (v < fields[i].lo) v = fields[i].lo;
        if (v > fields[i].hi) v = fields[i].hi;
        *fields[i].val = v;
    }
}

static void save_settings(void) {
    wchar_t ini[MAX_PATH], num[32];
    beside_exe(ini, L"YokeGrab.ini");
    for (size_t i = 0; i < sizeof fields / sizeof *fields; i++) {
        swprintf(num, 32, L"%d", *fields[i].val);
        WritePrivateProfileStringW(L"YokeGrab", fields[i].key, num, ini);
    }
}

/* ---------- finding the sim ---------- */

static int is_sim(HWND h) {
    static HWND last;
    static int last_res;
    if (!h) return 0;
    if (h == last) return last_res;
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    int res = 0;
    HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (p) {
        wchar_t path[MAX_PATH];
        DWORD n = MAX_PATH;
        if (QueryFullProcessImageNameW(p, 0, path, &n)) {
            wchar_t *b = wcsrchr(path, L'\\');
            b = b ? b + 1 : path;
            res = _wcsnicmp(b, L"FlightSimulator", 15) == 0;
        }
        CloseHandle(p);
    }
    last = h;
    last_res = res;
    return res;
}

static void sim_rect(HWND h, RECT *r) {
    GetClientRect(h, r);
    MapWindowPoints(h, NULL, (POINT *)r, 2);
}

static POINT zone_center(const RECT *r) {
    POINT c;
    c.x = r->left + (int)((long long)(r->right - r->left) * S.zx / 10000);
    c.y = r->top + (int)((long long)(r->bottom - r->top) * S.zy / 10000);
    return c;
}

/* ---------- SimConnect thread ---------- */

typedef HRESULT(WINAPI *pOpen)(HANDLE *, LPCSTR, HWND, DWORD, HANDLE, DWORD);
typedef HRESULT(WINAPI *pClose)(HANDLE);
typedef HRESULT(WINAPI *pMap)(HANDLE, DWORD, const char *);
typedef HRESULT(WINAPI *pSend)(HANDLE, DWORD, DWORD, DWORD, DWORD, DWORD);
typedef HRESULT(WINAPI *pNext)(HANDLE, void **, DWORD *);

static int to_axis(float v) {
    if (v > 1) v = 1;
    if (v < -1) v = -1;
    return (int)lroundf(v * 16383.0f);
}

static DWORD WINAPI worker(void *unused) {
    (void)unused;
    wchar_t path[MAX_PATH];
    beside_exe(path, L"SimConnect.dll");
    HMODULE dll = LoadLibraryW(path);
    if (!dll) { conn_state = 2; return 0; }
    pOpen Open = (pOpen)(void *)GetProcAddress(dll, "SimConnect_Open");
    pClose Close = (pClose)(void *)GetProcAddress(dll, "SimConnect_Close");
    pMap Map = (pMap)(void *)GetProcAddress(dll, "SimConnect_MapClientEventToSimEvent");
    pSend Send = (pSend)(void *)GetProcAddress(dll, "SimConnect_TransmitClientEvent");
    pNext Next = (pNext)(void *)GetProcAddress(dll, "SimConnect_GetNextDispatch");
    if (!Open || !Close || !Map || !Send || !Next) { conn_state = 2; return 0; }

    static const char *names[] = {"AXIS_ELEVATOR_SET", "AXIS_AILERONS_SET", "AXIS_RUDDER_SET",
                                  "THROTTLE_INCR", "THROTTLE_DECR"};
    HANDLE h = NULL;
    ULONGLONG last_try = 0, prev = GetTickCount64();
    int sent[3] = {0, 0, 0};

    while (running) {
        ULONGLONG now = GetTickCount64();
        float dt = (now - prev) / 1000.0f;
        prev = now;

        if (!h) {
            if (!last_try || now - last_try > 2000) {
                last_try = now;
                if (SUCCEEDED(Open(&h, "Yoke Grab", NULL, 0, NULL, 0)) && h) {
                    for (int i = 0; i < 5; i++) Map(h, i + 1, names[i]);
                    EnterCriticalSection(&cs);
                    roll = pitch = rud = 0;
                    notches = 0;
                    LeaveCriticalSection(&cs);
                    sent[0] = sent[1] = sent[2] = 0;
                    conn_state = 1;
                } else {
                    h = NULL;
                }
            }
            Sleep(50);
            continue;
        }

        int lost = 0;
        void *msg;
        DWORD cb;
        for (int i = 0; i < 100 && SUCCEEDED(Next(h, &msg, &cb)); i++)
            if (((DWORD *)msg)[2] == 3) { lost = 1; break; } /* sim quit */

        EnterCriticalSection(&cs);
        if (!grabbing && S.autocenter) {
            float k = expf(-dt * 8.0f);
            roll *= k; pitch *= k; rud *= k;
            if (fabsf(roll) < 0.004f) roll = 0;
            if (fabsf(pitch) < 0.004f) pitch = 0;
            if (fabsf(rud) < 0.004f) rud = 0;
        }
        int centering = force_center;
        if (centering) { roll = pitch = rud = 0; force_center = 0; }
        int out[3] = {to_axis(S.inv_pitch ? -pitch : pitch),
                      to_axis(S.inv_roll ? -roll : roll),
                      to_axis(S.inv_rudder ? -rud : rud)};
        int n = notches;
        notches = 0;
        LeaveCriticalSection(&cs);

        for (int i = 0; i < 3 && !lost; i++) {
            if (out[i] == sent[i] && !centering) continue;
            if (FAILED(Send(h, 0, i + 1, (DWORD)out[i], 1, 0x10))) { lost = 1; break; }
            sent[i] = out[i];
        }
        for (; n != 0 && !lost; n += n > 0 ? -1 : 1)
            if (FAILED(Send(h, 0, n > 0 ? 4 : 5, 0, 1, 0x10))) lost = 1;

        if (lost) {
            Close(h);
            h = NULL;
            conn_state = 0;
            continue;
        }
        Sleep(10);
    }
    if (h) {
        for (int i = 0; i < 3; i++)
            if (sent[i]) Send(h, 0, i + 1, 0, 1, 0x10);
        Close(h);
    }
    return 0;
}

/* ---------- mouse + keyboard ---------- */

static float clamp1(float v) { return v < -1 ? -1 : v > 1 ? 1 : v; }

static void end_grab(void) {
    EnterCriticalSection(&cs);
    grabbing = 0;
    LeaveCriticalSection(&cs);
    ruddering = 0;
    wheel_acc = 0;
}

static LRESULT CALLBACK mouse_hook(int code, WPARAM wp, LPARAM lp) {
    if (code != HC_ACTION) return CallNextHookEx(NULL, code, wp, lp);
    MSLLHOOKSTRUCT *m = (MSLLHOOKSTRUCT *)lp;
    POINT pt = m->pt;

    switch (wp) {
    case WM_LBUTTONDOWN: {
        swallow_lup = 0;
        if (grabbing) return 1;
        if (spot_mode) {
            HWND under = GetAncestor(WindowFromPoint(pt), GA_ROOT);
            if (is_sim(under)) {
                RECT r;
                sim_rect(under, &r);
                if (PtInRect(&r, pt)) {
                    S.zx = (int)((long long)(pt.x - r.left) * 10000 / (r.right - r.left));
                    S.zy = (int)((long long)(pt.y - r.top) * 10000 / (r.bottom - r.top));
                    spot_mode = 0;
                    swallow_lup = 1;
                    PostMessageW(hMenu, WM_APP_SPOTDONE, 0, 0);
                    return 1;
                }
            }
            break;
        }
        HWND fg = GetForegroundWindow();
        if (S.enabled && !IsWindowVisible(hMenu) && is_sim(fg)) {
            RECT r;
            sim_rect(fg, &r);
            POINT c = zone_center(&r);
            long long dx = pt.x - c.x, dy = pt.y - c.y;
            if (PtInRect(&r, pt) && dx * dx + dy * dy <= (long long)S.radius * S.radius) {
                travel = (int)((r.bottom - r.top) * 0.18f * 100.0f / S.sens);
                if (travel < 40) travel = 40;
                anchor_x = pt.x;
                anchor_y = pt.y;
                EnterCriticalSection(&cs);
                grabbing = 1;
                a_roll = roll; a_pitch = pitch; a_rud = rud;
                LeaveCriticalSection(&cs);
                return 1;
            }
        }
        break;
    }
    case WM_LBUTTONUP:
        if (grabbing) { end_grab(); return 1; }
        if (swallow_lup) { swallow_lup = 0; return 1; }
        break;
    case WM_RBUTTONDOWN:
        if (grabbing && S.rudder) {
            ruddering = 1;
            swallow_rup = 1;
            anchor_x = pt.x;
            EnterCriticalSection(&cs);
            a_rud = rud;
            LeaveCriticalSection(&cs);
            return 1;
        }
        break;
    case WM_RBUTTONUP:
        if (swallow_rup) {
            swallow_rup = 0;
            if (ruddering) {
                ruddering = 0;
                anchor_x = pt.x;
                EnterCriticalSection(&cs);
                a_roll = roll;
                LeaveCriticalSection(&cs);
            }
            return 1;
        }
        break;
    case WM_MOUSEWHEEL:
        if (grabbing && S.throttle) {
            wheel_acc += GET_WHEEL_DELTA_WPARAM(m->mouseData);
            int n = wheel_acc / WHEEL_DELTA;
            wheel_acc -= n * WHEEL_DELTA;
            EnterCriticalSection(&cs);
            notches += n;
            LeaveCriticalSection(&cs);
            return 1;
        }
        break;
    case WM_MOUSEMOVE:
        if (grabbing) {
            EnterCriticalSection(&cs);
            float dx = (float)(pt.x - anchor_x) / travel;
            if (ruddering) rud = clamp1(a_rud + dx);
            else roll = clamp1(a_roll + dx);
            pitch = clamp1(a_pitch + (float)(pt.y - anchor_y) / travel);
            LeaveCriticalSection(&cs);
        }
        break;
    }
    return CallNextHookEx(NULL, code, wp, lp);
}

static LRESULT CALLBACK key_hook(int code, WPARAM wp, LPARAM lp) {
    if (code == HC_ACTION) {
        KBDLLHOOKSTRUCT *k = (KBDLLHOOKSTRUCT *)lp;
        /* match the physical key right of P, so it works on Hebrew and English layouts */
        int is_key = (k->scanCode == 0x1A && !(k->flags & LLKHF_EXTENDED)) ||
                     (k->scanCode == 0 && k->vkCode == VK_OEM_4);
        if (is_key) {
            if (wp == WM_KEYDOWN || wp == WM_SYSKEYDOWN) {
                if (key_swallowed) return 1; /* key repeat */
                if (is_sim(GetForegroundWindow())) {
                    key_swallowed = 1;
                    PostMessageW(hMenu, WM_APP_TOGGLE, 0, 0);
                    return 1;
                }
            } else if (key_swallowed) {
                key_swallowed = 0;
                return 1;
            }
        }
    }
    return CallNextHookEx(NULL, code, wp, lp);
}

/* ---------- menu ---------- */

#define MENU_W 340
#define MENU_H 648

typedef struct { const wchar_t *label; int *val; int y; } Toggle;
static Toggle toggles[] = {
    {L"Yoke grab", &S.enabled, 96},
    {L"Auto-center when you let go", &S.autocenter, 130},
    {L"Rudder (right click while grabbing)", &S.rudder, 164},
    {L"Throttle (scroll while grabbing)", &S.throttle, 198},
    {L"Show grab circle", &S.circle, 232},
    {L"Invert up / down", &S.inv_pitch, 306},
    {L"Invert left / right", &S.inv_roll, 340},
    {L"Invert rudder", &S.inv_rudder, 374},
};
#define N_TOGGLES (int)(sizeof toggles / sizeof *toggles)

typedef struct { const wchar_t *label; int *val; int lo, hi, y; const wchar_t *unit; } Slider;
static Slider sliders[] = {
    {L"Sensitivity", &S.sens, 25, 300, 420, L"%"},
    {L"Grab circle size", &S.radius, 40, 400, 470, L" px"},
};
static int drag_slider = -1;

#define BTN_SET_Y    528
#define BTN_SMALL_Y  574

static int px(int v) { return (int)(v * scale + 0.5f); }

static void box(HDC dc, int x, int y, int w, int h, int r, COLORREF col) {
    HBRUSH b = CreateSolidBrush(col);
    HPEN p = CreatePen(PS_SOLID, 1, col);
    HGDIOBJ ob = SelectObject(dc, b), op = SelectObject(dc, p);
    RoundRect(dc, px(x), px(y), px(x + w), px(y + h), px(r), px(r));
    SelectObject(dc, ob);
    SelectObject(dc, op);
    DeleteObject(b);
    DeleteObject(p);
}

static void text(HDC dc, HFONT f, COLORREF col, int x, int y, int w, int h, UINT fl, const wchar_t *s) {
    RECT r = {px(x), px(y), px(x + w), px(y + h)};
    SelectObject(dc, f);
    SetTextColor(dc, col);
    DrawTextW(dc, s, -1, &r, fl | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
}

static void paint_menu(HWND hw) {
    PAINTSTRUCT ps;
    HDC wdc = BeginPaint(hw, &ps);
    RECT cr;
    GetClientRect(hw, &cr);
    HDC dc = CreateCompatibleDC(wdc);
    HBITMAP bm = CreateCompatibleBitmap(wdc, cr.right, cr.bottom);
    HGDIOBJ obm = SelectObject(dc, bm);
    HBRUSH bg = CreateSolidBrush(RGB(20, 24, 31));
    FillRect(dc, &cr, bg);
    DeleteObject(bg);
    SetBkMode(dc, TRANSPARENT);

    const COLORREF white = RGB(233, 237, 243), grey = RGB(132, 143, 158),
                   blue = RGB(47, 129, 247), off = RGB(58, 66, 78);

    text(dc, fTitle, white, 20, 10, 250, 32, DT_LEFT, L"Yoke Grab");
    text(dc, fBody, grey, MENU_W - 42, 10, 28, 28, DT_CENTER, L"X");
    int st = conn_state;
    COLORREF dot = st == 1 ? RGB(63, 185, 80) : st == 2 ? RGB(248, 81, 73) : RGB(227, 179, 65);
    box(dc, 21, 49, 10, 10, 10, dot);
    text(dc, fSmall, grey, 39, 43, 295, 22, DT_LEFT,
         st == 1 ? L"Connected to MSFS" : st == 2 ? L"SimConnect.dll is missing (unzip all files)"
                                                   : L"Waiting for MSFS...");

    text(dc, fBold, grey, 20, 72, 300, 20, DT_LEFT, L"FEATURES");
    text(dc, fBold, grey, 20, 282, 300, 20, DT_LEFT, L"IF IT MOVES THE WRONG WAY");

    for (int i = 0; i < N_TOGGLES; i++) {
        int y = toggles[i].y, on = *toggles[i].val;
        text(dc, fBody, white, 20, y, 262, 34, DT_LEFT, toggles[i].label);
        box(dc, 284, y + 7, 38, 20, 20, on ? blue : off);
        box(dc, on ? 304 : 287, y + 10, 15, 15, 15, white);
    }

    for (int i = 0; i < 2; i++) {
        Slider *s = &sliders[i];
        wchar_t v[32];
        swprintf(v, 32, L"%d%ls", *s->val, s->unit);
        text(dc, fBody, white, 20, s->y, 200, 22, DT_LEFT, s->label);
        text(dc, fBody, grey, 220, s->y, 100, 22, DT_RIGHT, v);
        int kx = 28 + (*s->val - s->lo) * 284 / (s->hi - s->lo);
        box(dc, 20, s->y + 30, 300, 4, 4, off);
        box(dc, 20, s->y + 30, kx - 20, 4, 4, blue);
        box(dc, kx - 9, s->y + 23, 18, 18, 18, white);
    }

    box(dc, 20, BTN_SET_Y, 300, 38, 10, blue);
    text(dc, fBody, white, 20, BTN_SET_Y, 300, 38, DT_CENTER, L"Set yoke position");
    box(dc, 20, BTN_SMALL_Y, 196, 34, 10, off);
    text(dc, fBody, white, 20, BTN_SMALL_Y, 196, 34, DT_CENTER, L"Center controls");
    box(dc, 224, BTN_SMALL_Y, 96, 34, 10, RGB(110, 42, 46));
    text(dc, fBody, white, 224, BTN_SMALL_Y, 96, 34, DT_CENTER, L"Quit");
    text(dc, fSmall, grey, 20, 616, 300, 22, DT_CENTER, L"Press  [  in MSFS to open or close this menu");

    BitBlt(wdc, 0, 0, cr.right, cr.bottom, dc, 0, 0, SRCCOPY);
    SelectObject(dc, obm);
    DeleteObject(bm);
    DeleteDC(dc);
    EndPaint(hw, &ps);
}

static void show_menu(void) {
    end_grab();
    spot_mode = 0;
    int w = px(MENU_W), h = px(MENU_H), x, y;
    HWND fg = GetForegroundWindow();
    if (is_sim(fg)) {
        RECT r;
        sim_rect(fg, &r);
        x = r.left + px(20);
        y = r.top + (r.bottom - r.top - h) / 2;
        if (y < r.top) y = r.top;
    } else {
        RECT wa;
        SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
        x = wa.left + (wa.right - wa.left - w) / 2;
        y = wa.top + (wa.bottom - wa.top - h) / 2;
        if (y < wa.top) y = wa.top;
    }
    SetWindowPos(hMenu, HWND_TOPMOST, x, y, w, h, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    InvalidateRect(hMenu, NULL, FALSE);
}

static void set_slider(int i, int mx) {
    Slider *s = &sliders[i];
    int lx = (int)(mx / scale);
    int v = s->lo + (lx - 28) * (s->hi - s->lo) / 284;
    if (v < s->lo) v = s->lo;
    if (v > s->hi) v = s->hi;
    *s->val = v;
    InvalidateRect(hMenu, NULL, FALSE);
}

static LRESULT CALLBACK menu_proc(HWND hw, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE; /* keep MSFS focused */
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT:
        paint_menu(hw);
        return 0;
    case WM_APP_SHOWMENU:
        show_menu();
        return 0;
    case WM_APP_TOGGLE:
        if (IsWindowVisible(hw)) ShowWindow(hw, SW_HIDE);
        else show_menu();
        return 0;
    case WM_APP_SPOTDONE:
        save_settings();
        return 0;
    case WM_NCHITTEST: {
        POINT p = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        ScreenToClient(hw, &p);
        if (p.y < px(42) && p.x < px(MENU_W - 46)) return HTCAPTION; /* drag by the title */
        return HTCLIENT;
    }
    case WM_LBUTTONDOWN: {
        int x = (int)(GET_X_LPARAM(lp) / scale), y = (int)(GET_Y_LPARAM(lp) / scale);
        for (int i = 0; i < 2; i++)
            if (y >= sliders[i].y + 18 && y < sliders[i].y + 46 && x >= 8 && x <= 332) {
                drag_slider = i;
                SetCapture(hw);
                set_slider(i, GET_X_LPARAM(lp));
            }
        return 0;
    }
    case WM_MOUSEMOVE:
        if (drag_slider >= 0) set_slider(drag_slider, GET_X_LPARAM(lp));
        return 0;
    case WM_LBUTTONUP: {
        if (drag_slider >= 0) {
            drag_slider = -1;
            ReleaseCapture();
            save_settings();
            return 0;
        }
        int x = (int)(GET_X_LPARAM(lp) / scale), y = (int)(GET_Y_LPARAM(lp) / scale);
        if (x >= MENU_W - 46 && y < 42) { ShowWindow(hw, SW_HIDE); return 0; }
        for (int i = 0; i < N_TOGGLES; i++)
            if (x >= 10 && x <= 330 && y >= toggles[i].y && y < toggles[i].y + 34) {
                EnterCriticalSection(&cs);
                *toggles[i].val = !*toggles[i].val;
                LeaveCriticalSection(&cs);
                save_settings();
                InvalidateRect(hw, NULL, FALSE);
                return 0;
            }
        if (x >= 20 && x < 320 && y >= BTN_SET_Y && y < BTN_SET_Y + 38) {
            ShowWindow(hw, SW_HIDE);
            spot_mode = 1;
        } else if (y >= BTN_SMALL_Y && y < BTN_SMALL_Y + 34) {
            if (x >= 20 && x < 216) {
                EnterCriticalSection(&cs);
                force_center = 1;
                LeaveCriticalSection(&cs);
            } else if (x >= 224 && x < 320) {
                DestroyWindow(hw);
            }
        }
        return 0;
    }
    case WM_CLOSE:
        ShowWindow(hw, SW_HIDE);
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hw, msg, wp, lp);
}

/* ---------- grab circle overlay ---------- */

static struct { int R, grab, spot, dx, dy; } ov;

static void update_overlay(void) {
    static int was_visible, lx, ly, lw;
    static struct { int R, grab, spot, dx, dy; } last;
    HWND fg = GetForegroundWindow();
    int sim = is_sim(fg) && !IsIconic(fg);
    if (grabbing && !sim) end_grab();

    int visible = spot_mode || (sim && (IsWindowVisible(hMenu) || (S.enabled && (S.circle || grabbing))));
    if (!visible) {
        if (was_visible) ShowWindow(hOverlay, SW_HIDE);
        was_visible = 0;
        return;
    }
    POINT c;
    if (spot_mode) GetCursorPos(&c);
    else {
        RECT r;
        sim_rect(fg, &r);
        c = zone_center(&r);
    }
    int R = S.radius;
    int half = R + 4;
    int minhalf = spot_mode ? px(130) : 0;
    if (half < minhalf) half = minhalf;
    int w = half * 2, h = half * 2 + (spot_mode ? px(34) : 0);
    int x = c.x - half, y = c.y - half;

    EnterCriticalSection(&cs);
    ov.dx = (int)(roll * R * 0.85f);
    ov.dy = (int)(pitch * R * 0.85f);
    ov.grab = grabbing;
    LeaveCriticalSection(&cs);
    ov.R = R;
    ov.spot = spot_mode;

    if (!was_visible || x != lx || y != ly || w != lw)
        SetWindowPos(hOverlay, HWND_TOPMOST, x, y, w, h, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    if (!was_visible || memcmp(&last, &ov, sizeof ov) || w != lw) InvalidateRect(hOverlay, NULL, FALSE);
    memcpy(&last, &ov, sizeof ov);
    was_visible = 1;
    lx = x; ly = y; lw = w;
}

static LRESULT CALLBACK overlay_proc(HWND hw, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_NCHITTEST:
        return HTTRANSPARENT;
    case WM_ERASEBKGND:
        return 1;
    case WM_TIMER:
        update_overlay();
        return 0;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC wdc = BeginPaint(hw, &ps);
        RECT cr;
        GetClientRect(hw, &cr);
        HDC dc = CreateCompatibleDC(wdc);
        HBITMAP bm = CreateCompatibleBitmap(wdc, cr.right, cr.bottom);
        HGDIOBJ obm = SelectObject(dc, bm);
        HBRUSH bg = CreateSolidBrush(KEY_COLOR);
        FillRect(dc, &cr, bg);
        DeleteObject(bg);
        int cx = cr.right / 2, cy = cr.right / 2;
        COLORREF col = ov.spot ? RGB(255, 190, 40) : ov.grab ? RGB(63, 220, 110) : RGB(210, 222, 235);
        HPEN pen = CreatePen(PS_SOLID, ov.grab || ov.spot ? 3 : 2, col);
        HGDIOBJ op = SelectObject(dc, pen);
        HGDIOBJ ob = SelectObject(dc, GetStockObject(NULL_BRUSH));
        Ellipse(dc, cx - ov.R, cy - ov.R, cx + ov.R, cy + ov.R);
        HBRUSH fill = CreateSolidBrush(col);
        SelectObject(dc, fill);
        int d = px(7);
        if (ov.spot) d = px(4);
        int ddx = ov.spot ? 0 : ov.dx, ddy = ov.spot ? 0 : ov.dy;
        Ellipse(dc, cx + ddx - d, cy + ddy - d, cx + ddx + d, cy + ddy + d);
        if (ov.spot) {
            RECT tr = {0, cr.bottom - px(30), cr.right, cr.bottom};
            HBRUSH dark = CreateSolidBrush(RGB(20, 24, 31));
            FillRect(dc, &tr, dark);
            DeleteObject(dark);
            SetBkMode(dc, TRANSPARENT);
            SetTextColor(dc, col);
            SelectObject(dc, fBody);
            DrawTextW(dc, L"Click the middle of the yoke", -1, &tr, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        }
        BitBlt(wdc, 0, 0, cr.right, cr.bottom, dc, 0, 0, SRCCOPY);
        SelectObject(dc, ob);
        SelectObject(dc, op);
        DeleteObject(fill);
        DeleteObject(pen);
        SelectObject(dc, obm);
        DeleteObject(bm);
        DeleteDC(dc);
        EndPaint(hw, &ps);
        return 0;
    }
    }
    return DefWindowProcW(hw, msg, wp, lp);
}

/* ---------- main ---------- */

static HFONT font(int size, int weight) {
    return CreateFontW(-px(size), 0, 0, 0, weight, 0, 0, 0, DEFAULT_CHARSET, 0, 0,
                       CLEARTYPE_QUALITY, 0, L"Segoe UI");
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE prev, PWSTR cmd, int show) {
    (void)prev; (void)cmd; (void)show;
    CreateMutexW(NULL, TRUE, L"YokeGrabSingleInstance");
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        HWND other = FindWindowW(L"YokeGrabMenu", NULL);
        if (other) PostMessageW(other, WM_APP_SHOWMENU, 0, 0);
        return 0;
    }

    typedef BOOL(WINAPI * pDpi)(HANDLE);
    pDpi setdpi = (pDpi)(void *)GetProcAddress(GetModuleHandleW(L"user32"), "SetProcessDpiAwarenessContext");
    if (!setdpi || !setdpi((HANDLE)-4)) SetProcessDPIAware();
    HDC sdc = GetDC(NULL);
    scale = GetDeviceCaps(sdc, LOGPIXELSX) / 96.0f;
    ReleaseDC(NULL, sdc);
    int sh = GetSystemMetrics(SM_CYSCREEN);
    if (MENU_H * scale > sh - 40) scale = (sh - 40) / (float)MENU_H; /* fit small screens */

    fTitle = font(22, FW_SEMIBOLD);
    fBody = font(14, FW_NORMAL);
    fSmall = font(12, FW_NORMAL);
    fBold = font(11, FW_BOLD);

    InitializeCriticalSection(&cs);
    load_settings();

    WNDCLASSW wc = {0};
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW);
    wc.lpfnWndProc = menu_proc;
    wc.lpszClassName = L"YokeGrabMenu";
    RegisterClassW(&wc);
    wc.lpfnWndProc = overlay_proc;
    wc.lpszClassName = L"YokeGrabOverlay";
    RegisterClassW(&wc);

    hMenu = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, L"YokeGrabMenu",
                            L"Yoke Grab", WS_POPUP, 0, 0, px(MENU_W), px(MENU_H), NULL, NULL, inst, NULL);
    hOverlay = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_LAYERED | WS_EX_TRANSPARENT,
                               L"YokeGrabOverlay", L"", WS_POPUP, 0, 0, 10, 10, NULL, NULL, inst, NULL);
    SetLayeredWindowAttributes(hOverlay, KEY_COLOR, 210, LWA_COLORKEY | LWA_ALPHA);
    SetTimer(hOverlay, 1, 16, NULL);
    SetTimer(hMenu, 2, 500, NULL);

    HANDLE th = CreateThread(NULL, 0, worker, NULL, 0, NULL);
    HHOOK mh = SetWindowsHookExW(WH_MOUSE_LL, mouse_hook, inst, 0);
    HHOOK kh = SetWindowsHookExW(WH_KEYBOARD_LL, key_hook, inst, 0);
    if (!mh || !kh) {
        MessageBoxW(NULL, L"Windows wouldn't let Yoke Grab listen to the mouse and keyboard.", L"Yoke Grab", MB_ICONERROR);
        return 1;
    }

    show_menu();

    MSG msg;
    LONG shown_state = -1;
    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        if (conn_state != shown_state) { /* refresh the status line */
            shown_state = conn_state;
            InvalidateRect(hMenu, NULL, FALSE);
        }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    UnhookWindowsHookEx(mh);
    UnhookWindowsHookEx(kh);
    InterlockedExchange(&running, 0);
    WaitForSingleObject(th, 2000);
    return 0;
}
