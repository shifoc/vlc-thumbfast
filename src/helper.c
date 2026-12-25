// vlc-thumbfast.exe: shows a thumbnail above VLC's seekbar while you hover it.
//
// Main thread:   finds the seekbar, follows the mouse, owns the popup window.
// Pipe thread:   reads the current media from the plugin; exits when VLC does.
// Worker thread: decodes. Always works on the newest request, drops older ones.
//
// The seekbar's exact rectangle comes from VLC itself, through MSAA (the
// interface screen readers use). This covers the main window and the
// fullscreen controller, whatever the toolbar layout.
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <oleacc.h>
#include <process.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "decode.h"

enum {
    BOX_W = 240, BOX_H = 160,    // largest thumbnail, in 96-DPI pixels
    TOOLTIP_ROOM = 48,           // space above the bar for VLC's own time tooltip
    SEEKBAR_H = 18,              // fixed in VLC 3 (SeekSlider, input_slider.cpp)
    SEEKBAR_STEPS = 10000,       // the slider's range, same file
    QT_HANDLE = 11,              // slider handle in Qt's "Windows" style, at 96 DPI
    TICK_NEAR = 15, TICK_FAR = 120, // ms between mouse checks
    SETTLE_MS = 90,              // pointer rest before decoding the exact frame
    IDLE_CLOSE_MS = 15000,       // release the video file after this long unused
    WM_THUMB = WM_APP + 1, WM_MEDIA
};
static const double EXACT_BUDGET = 1.5; // seconds

__declspec(dllimport) BOOL WINAPI SetProcessDpiAwarenessContext(HANDLE);
__declspec(dllimport) UINT WINAPI GetDpiForWindow(HWND);

static DWORD vlc_pid;
static HWND popup;

// ---- Requests shared between threads ----

static CRITICAL_SECTION lock;
static HANDLE wake;
static char *media;             // UTF-8 path, or NULL. Guarded by lock.
static double wanted = -1;      // 0..1, or -1 when not hovering. Guarded by lock.
static int box_w, box_h;        // guarded by lock
static volatile LONG media_id;  // changes with every new media
static volatile LONG request_id; // changes with every new position

typedef struct { LONG media; LONG request; BOOL exact; Thumb *thumb; } Result;

static void request(double ratio, int w, int h) {
    EnterCriticalSection(&lock);
    if (ratio != wanted || w != box_w || h != box_h) {
        wanted = ratio; box_w = w; box_h = h;
        InterlockedIncrement(&request_id);
        SetEvent(wake);
    }
    LeaveCriticalSection(&lock);
}

// ---- Worker ----

typedef struct { LONG media; LONG request; BOOL exact; } Job;

static int aborted(void *p) {
    Job *j = p;
    return j->media != media_id || (j->exact && j->request != request_id);
}

static void deliver(const Job *j, Thumb *t) {
    if (!t) return;
    Result *r = malloc(sizeof *r);
    if (r) *r = (Result){j->media, j->request, j->exact, t};
    if (!r || !PostMessageW(popup, WM_THUMB, 0, (LPARAM)r)) { free(t); free(r); }
}

static unsigned __stdcall worker(void *unused) {
    (void)unused;
    static Job job; // static: an open decoder keeps a pointer to it
    Decoder *dec = NULL;
    BOOL failed = FALSE;
    int dec_w = 0, dec_h = 0;
    for (;;) {
        DWORD woke = WaitForSingleObject(wake, dec ? IDLE_CLOSE_MS : INFINITE);
        EnterCriticalSection(&lock);
        LONG id = media_id;
        double ratio = wanted;
        int w = box_w, h = box_h;
        LONG req = request_id;
        char *path = media ? _strdup(media) : NULL;
        LeaveCriticalSection(&lock);

        if (id != job.media || w != dec_w || h != dec_h) { dec_close(dec); dec = NULL; failed = FALSE; }
        job = (Job){id, req, FALSE};
        if (woke == WAIT_TIMEOUT && ratio < 0) { dec_close(dec); dec = NULL; }
        if (ratio >= 0 && path && !failed) {
            if (!dec) {
                dec = dec_open(path, w, h, aborted, &job);
                dec_w = w; dec_h = h;
                failed = !dec && !aborted(&job);
            }
            if (dec) {
                double end = dec_duration(dec), t = fmin(ratio * end, fmax(0, end - 0.1));
                deliver(&job, dec_keyframe(dec, t));
                // Refine once the pointer rests. "wake" is only peeked at here:
                // if it fires, the next loop must still see it.
                if (WaitForSingleObject(wake, SETTLE_MS) == WAIT_OBJECT_0) SetEvent(wake);
                else {
                    job.exact = TRUE;
                    deliver(&job, dec_exact(dec, t, EXACT_BUDGET));
                }
            }
        }
        free(path);
    }
    return 0;
}

// ---- Media from the plugin ----

static int hex(char c) {
    return c >= '0' && c <= '9' ? c - '0' : (c | 32) >= 'a' && (c | 32) <= 'f' ? (c | 32) - 'a' + 10 : -1;
}

// file:///C:/a%20b.mkv -> C:/a b.mkv, file://server/share -> //server/share.
// Anything that is not a file (streams, discs) gives NULL: no thumbnails.
static char *uri_to_path(const char *uri) {
    if (_strnicmp(uri, "file://", 7)) return NULL;
    const char *s = uri + 7;
    char *path = malloc(strlen(uri) + 1), *o = path;
    if (!path) return NULL;
    if (*s == '/') s++;
    else { *o++ = '/'; *o++ = '/'; }
    for (; *s; s++) {
        int a, b;
        if (*s == '%' && (a = hex(s[1])) >= 0 && (b = hex(s[2])) >= 0) { *o++ = (char)(a << 4 | b); s += 2; }
        else *o++ = *s;
    }
    *o = 0;
    return path;
}

static BOOL read_all(HANDLE h, void *buf, DWORD n) {
    for (DWORD got; n; n -= got, buf = (char *)buf + got)
        if (!ReadFile(h, buf, n, &got, NULL) || !got) return FALSE;
    return TRUE;
}

static unsigned __stdcall read_pipe(void *in) {
    for (;;) {
        UINT32 len;
        char *uri = NULL;
        if (!read_all(in, &len, 4) || len > 1 << 16 || !(uri = calloc(1, len + 1)) || !read_all(in, uri, len))
            ExitProcess(0); // VLC closed, crashed or disabled the plugin
        char *path = uri_to_path(uri);
        free(uri);
        EnterCriticalSection(&lock);
        free(media);
        media = path;
        InterlockedIncrement(&media_id);
        SetEvent(wake);
        LeaveCriticalSection(&lock);
        PostMessageW(popup, WM_MEDIA, 0, 0);
    }
}

// ---- Popup ----

static struct { int x, w; int top, bottom; } bar; // screen position of the seekbar
static BOOL hovering;
static LONG hover_from;   // request_id when this hover began
static LONG shown_exact;  // request_id of the exact frame on screen, if any
static int pointer_x, popup_w, popup_h;
static float scale = 1;

static void place(void) {
    MONITORINFO mi = {sizeof mi};
    GetMonitorInfoW(MonitorFromPoint((POINT){pointer_x, bar.top}, MONITOR_DEFAULTTONEAREST), &mi);
    int x = pointer_x - popup_w / 2, y = bar.top - (int)(TOOLTIP_ROOM * scale) - popup_h;
    if (x > mi.rcMonitor.right - popup_w) x = mi.rcMonitor.right - popup_w;
    if (x < mi.rcMonitor.left) x = mi.rcMonitor.left;
    if (y < mi.rcMonitor.top) y = bar.bottom + (int)(8 * scale); // no room above
    SetWindowPos(popup, HWND_TOPMOST, x, y, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
}

static void hide(void) {
    if (!hovering) return;
    hovering = FALSE;
    popup_w = 0;
    request(-1, box_w, box_h);
    ShowWindow(popup, SW_HIDE);
}

static void show(const Thumb *t) {
    int b = scale >= 1.5f ? 2 : 1, w = t->w + 2 * b, h = t->h + 2 * b;
    BITMAPINFO bi = {{sizeof bi.bmiHeader, w, -h, 1, 32, BI_RGB, 0, 0, 0, 0, 0}, {{0}}};
    uint32_t *px;
    HDC screen = GetDC(NULL), dc = CreateCompatibleDC(screen);
    HBITMAP bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, (void **)&px, NULL, 0);
    if (bmp) {
        for (int i = 0; i < w * h; i++) px[i] = 0xFF1A1A1C; // border
        for (int y = 0; y < t->h; y++) memcpy(px + (y + b) * w + b, t->px + y * t->w, t->w * 4);
        HGDIOBJ old = SelectObject(dc, bmp);
        BLENDFUNCTION blend = {AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
        popup_w = w; popup_h = h;
        place();
        UpdateLayeredWindow(popup, screen, NULL, &(SIZE){w, h}, dc, &(POINT){0, 0}, 0, &blend, ULW_ALPHA);
        ShowWindow(popup, SW_SHOWNOACTIVATE);
        SelectObject(dc, old);
        DeleteObject(bmp);
    }
    DeleteDC(dc);
    ReleaseDC(NULL, screen);
}

// ---- Finding the seekbar ----

static IAccessible *slider; // cached seekbar element
static HWND slider_root;    // the window it belongs to

static void forget_slider(void) {
    if (slider) IAccessible_Release(slider);
    slider = NULL;
    slider_root = NULL;
}

static BOOL is_seekbar(IAccessible *a, VARIANT self, int dpi_h) {
    VARIANT role;
    LONG x, y, w, h;
    VariantInit(&role);
    if (FAILED(IAccessible_get_accRole(a, self, &role)) || role.vt != VT_I4 || role.lVal != ROLE_SYSTEM_SLIDER) return FALSE;
    if (IAccessible_accLocation(a, &x, &y, &w, &h, self) != S_OK) return FALSE;
    // The volume control is taller. Dialogs are ruled out by can_have_seekbar.
    return (h == SEEKBAR_H || h == dpi_h) && w > h * 3;
}

// Dialogs contain other sliders, so only accept the two windows that can hold
// the seekbar: the main window (no owner) and the fullscreen controller (a
// tool window without a title bar; the Effects dialog is one with).
static BOOL can_have_seekbar(HWND root) {
    WCHAR cls[64];
    GetClassNameW(root, cls, 64);
    if (wcsncmp(cls, L"Qt5QWindow", 10)) return FALSE;
    if (wcsstr(cls, L"Tool")) return (GetWindowLongW(root, GWL_STYLE) & WS_CAPTION) != WS_CAPTION;
    return !GetWindow(root, GW_OWNER);
}

static BOOL refresh_bar(void) {
    LONG x, y, w, h;
    VARIANT self = {0}, state;
    self.vt = VT_I4;
    VariantInit(&state);
    if (!slider || IAccessible_accLocation(slider, &x, &y, &w, &h, self) != S_OK || w <= h || h <= 0) return FALSE;
    // "Unavailable" means nothing is playing or the media cannot seek.
    if (FAILED(IAccessible_get_accState(slider, self, &state)) ||
        (state.lVal & (STATE_SYSTEM_UNAVAILABLE | STATE_SYSTEM_INVISIBLE))) return FALSE;
    bar.x = x; bar.w = w; bar.top = y; bar.bottom = y + h;
    return TRUE;
}

static BOOL in_bar(POINT p) {
    return p.x >= bar.x && p.x < bar.x + bar.w && p.y >= bar.top && p.y < bar.bottom;
}

static BOOL find_bar(POINT p, HWND root) {
    static POINT last_point;
    static DWORD last_try, last_refresh;
    DWORD now = GetTickCount();
    if (slider && slider_root == root) {
        if (now - last_refresh > 200) { // toolbars move, hide and get rebuilt
            last_refresh = now;
            if (!refresh_bar()) forget_slider();
        }
        if (slider && in_bar(p)) return TRUE;
    }
    // Ask VLC what is under the pointer, but not on every tick.
    if ((p.x == last_point.x && p.y == last_point.y && now - last_try < 500) || now - last_try < 30) return FALSE;
    last_point = p; last_try = now;
    IAccessible *a = NULL;
    VARIANT child;
    VariantInit(&child);
    if (AccessibleObjectFromPoint(p, &a, &child) != S_OK || !a) return FALSE;
    if (child.vt == VT_I4 && child.lVal == CHILDID_SELF && is_seekbar(a, child, (int)lroundf(SEEKBAR_H * scale))) {
        forget_slider();
        slider = a;
        slider_root = root;
        last_refresh = now;
        if (refresh_bar() && in_bar(p)) return TRUE;
        forget_slider();
        return FALSE;
    }
    IAccessible_Release(a);
    VariantClear(&child);
    return FALSE;
}

// ---- Mouse ----

#ifdef THUMBFAST_TEST
// Tests run on a hidden desktop without a real mouse: read "x y down" instead.
static BOOL get_mouse(POINT *p, BOOL *down) {
    WCHAR path[MAX_PATH]; int d = 0;
    GetEnvironmentVariableW(L"THUMBFAST_CURSOR", path, MAX_PATH);
    FILE *f = _wfopen(path, L"r");
    if (!f) return FALSE;
    int n = fscanf(f, "%ld %ld %d", &p->x, &p->y, &d);
    fclose(f);
    *down = d;
    return n == 3;
}
#else
static BOOL get_mouse(POINT *p, BOOL *down) {
    int button = GetSystemMetrics(SM_SWAPBUTTON) ? VK_RBUTTON : VK_LBUTTON;
    *down = (GetAsyncKeyState(button) & 0x8000) != 0;
    return GetCursorPos(p);
}
#endif

// Returns whether the pointer is over VLC, to choose the next tick interval.
static BOOL track(void) {
    POINT p;
    BOOL down;
    if (!get_mouse(&p, &down)) { hide(); return FALSE; }
    BOOL dragging = hovering && down; // VLC keeps seeking when a drag leaves the bar
    if (!dragging) {
        DWORD pid = 0;
        HWND under = WindowFromPoint(p);
        if (under) GetWindowThreadProcessId(under, &pid);
        if (pid != vlc_pid) { hide(); return FALSE; }
        HWND root = GetAncestor(under, GA_ROOT);
        UINT dpi = GetDpiForWindow(root);
        scale = dpi ? dpi / 96.0f : 1;
        if (!can_have_seekbar(root) || !find_bar(p, root)) { hide(); return TRUE; }
    }
    if (!hovering) { hovering = TRUE; hover_from = request_id; }
    pointer_x = p.x < bar.x ? bar.x : p.x >= bar.x + bar.w ? bar.x + bar.w - 1 : p.x;
    if (popup_w) place();
    // Same mapping as VLC's SeekSlider::getValueFromXPos, including its rounding.
    // SeekStyle means to make the handle as long as the bar is high, but VLC asks
    // for the length without naming the widget, so it gets Qt's default instead.
    int handle = (int)(QT_HANDLE * scale);
    double ratio = (pointer_x - bar.x - handle / 2) / (double)(bar.w - handle);
    ratio = round(fmin(1, fmax(0, ratio)) * SEEKBAR_STEPS) / SEEKBAR_STEPS;
    request(ratio, (int)(BOX_W * scale), (int)(BOX_H * scale));
    return TRUE;
}

static LRESULT CALLBACK on_message(HWND w, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_TIMER:
        SetTimer(w, 1, track() ? TICK_NEAR : TICK_FAR, NULL);
        return 0;
    case WM_THUMB: {
        Result *r = (Result *)lp;
        // Drop frames from another file or an earlier hover, and never let a
        // late keyframe replace the exact frame for the same position.
        if (hovering && r->media == media_id && r->request - hover_from > 0 &&
            (r->exact || r->request != shown_exact)) {
            if (r->exact) shown_exact = r->request;
            show(r->thumb);
        }
        free(r->thumb);
        free(r);
        return 0;
    }
    case WM_MEDIA: // next file in the playlist: the old picture is wrong now
        hide();
        return 0;
    }
    return DefWindowProcW(w, msg, wp, lp);
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE prev, LPWSTR args, int cmd) {
    (void)prev; (void)cmd;
    const WCHAR *pid = wcsstr(args, L"--vlc-pid ");
    HANDLE in = GetStdHandle(STD_INPUT_HANDLE);
    if (!pid || !(vlc_pid = wcstoul(pid + 10, NULL, 10)) || GetFileType(in) != FILE_TYPE_PIPE) {
        MessageBoxW(NULL, L"VLC starts this program by itself. There is nothing to run here.", L"vlc-thumbfast", MB_ICONINFORMATION);
        return 1;
    }
    SetProcessDpiAwarenessContext((HANDLE)-4); // per-monitor v2
    SetPriorityClass(GetCurrentProcess(), BELOW_NORMAL_PRIORITY_CLASS); // playback first
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    InitializeCriticalSection(&lock);
    wake = CreateEventW(NULL, FALSE, FALSE, NULL);

    WNDCLASSW wc = {.lpfnWndProc = on_message, .hInstance = inst, .lpszClassName = L"vlc-thumbfast"};
    RegisterClassW(&wc);
    popup = CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOPMOST | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW,
                            wc.lpszClassName, L"", WS_POPUP, 0, 0, 0, 0, NULL, NULL, inst, NULL);
    if (!popup || !wake) return 1;
    _beginthreadex(NULL, 0, worker, NULL, 0, NULL);
    _beginthreadex(NULL, 0, read_pipe, in, 0, NULL);
    SetTimer(popup, 1, TICK_FAR, NULL);
    MSG m;
    while (GetMessageW(&m, NULL, 0, 0) > 0) DispatchMessageW(&m);
    return 0;
}
