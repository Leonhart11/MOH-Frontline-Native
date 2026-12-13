/* Honor Launcher: Windows front end. A plain Win32 window; the UI is drawn in software and shown with StretchDIBits.
 * Redraws only on input, resize, or while something animates. */
#define WIN32_LEAN_AND_MEAN
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#include <windows.h>
#include <windowsx.h>
#include <shellapi.h>
#include <shlobj.h>
#include <commdlg.h>
#include <stdio.h>
#include <string.h>
#include "app.h"

static HWND g_wnd; static Image g_cv; static float g_scale = 1; static int g_dirty = 1;

static void u8_to_w(const char *s, wchar_t *w, int cap) { MultiByteToWideChar(CP_UTF8, 0, s, -1, w, cap); }
static void w_to_u8(const wchar_t *w, char *s, int cap) { WideCharToMultiByte(CP_UTF8, 0, w, -1, s, cap, NULL, NULL); }

int plat_mkdir(const char *p) { wchar_t w[PATHMAX]; u8_to_w(p, w, PATHMAX); return CreateDirectoryW(w, NULL) || GetLastError() == ERROR_ALREADY_EXISTS; }
int plat_exists(const char *p) { wchar_t w[PATHMAX]; u8_to_w(p, w, PATHMAX); return GetFileAttributesW(w) != INVALID_FILE_ATTRIBUTES; }
long long plat_now_ms(void) { return (long long)GetTickCount64(); }
void plat_open_folder(const char *p) { wchar_t w[PATHMAX]; u8_to_w(p, w, PATHMAX); ShellExecuteW(NULL, L"open", w, NULL, NULL, SW_SHOWNORMAL); }

int plat_run(const char *exe, const char *args, const char *cwd, char *err, int cap) {
    wchar_t we[PATHMAX], wd[PATHMAX], cmd[PATHMAX * 3]; char c8[PATHMAX * 3];
    snprintf(c8, sizeof c8, "\"%s\" %s", exe, args ? args : "");
    u8_to_w(exe, we, PATHMAX); u8_to_w(cwd, wd, PATHMAX); u8_to_w(c8, cmd, PATHMAX * 3);
    for (wchar_t *q = cmd; *q; q++) if (*q == L'/') *q = L'\\';
    for (wchar_t *q = wd; *q; q++) if (*q == L'/') *q = L'\\';
    STARTUPINFOW si = { sizeof si }; PROCESS_INFORMATION pi;
    if (!CreateProcessW(NULL, cmd, NULL, NULL, FALSE, 0, NULL, wd, &si, &pi)) { snprintf(err, cap, "Couldn't start %s (error %lu).", exe, GetLastError()); return 0; }
    CloseHandle(pi.hThread); CloseHandle(pi.hProcess); return 1;
}

int plat_pick_folder(char *out, int cap, const char *title) {
    wchar_t wt[256]; u8_to_w(title, wt, 256);
    BROWSEINFOW bi = { 0 }; bi.hwndOwner = g_wnd; bi.lpszTitle = wt; bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
    LPITEMIDLIST id = SHBrowseForFolderW(&bi); if (!id) return 0;
    wchar_t w[MAX_PATH]; int ok = SHGetPathFromIDListW(id, w); CoTaskMemFree(id);
    if (ok) w_to_u8(w, out, cap);
    return ok; }

int plat_pick_file(char *out, int cap, const char *title, const char *what, const char *patterns) {
    wchar_t wt[256], f[512], path[PATHMAX] = L""; u8_to_w(title, wt, 256);
    int n = MultiByteToWideChar(CP_UTF8, 0, what, -1, f, 200); n += MultiByteToWideChar(CP_UTF8, 0, patterns, -1, f + n, 300); f[n] = 0;
    OPENFILENAMEW o = { sizeof o }; o.hwndOwner = g_wnd; o.lpstrFilter = f; o.lpstrFile = path; o.nMaxFile = PATHMAX; o.lpstrTitle = wt;
    o.Flags = OFN_FILEMUSTEXIST | OFN_HIDEREADONLY | OFN_NOCHANGEDIR | OFN_EXPLORER;
    if (!GetOpenFileNameW(&o)) return 0;
    w_to_u8(path, out, cap); return 1;
}

/* ---- captured child process (the setup, the HQ music importer) ----
 * In a job, so stopping it (or closing the launcher) also ends what it started: PowerShell, Python, the compilers. */
static HANDLE p_proc, p_read, p_thread, p_job; static CRITICAL_SECTION p_cs; static int p_cs_init;
static char p_buf[65536]; static int p_len; static volatile LONG p_alive; static DWORD p_code;
static DWORD WINAPI p_reader(LPVOID u) {
    (void)u; char b[4096]; DWORD n;
    while (ReadFile(p_read, b, sizeof b, &n, NULL) && n) {
        EnterCriticalSection(&p_cs);
        if (p_len + (int)n > (int)sizeof p_buf) { int drop = p_len + n - sizeof p_buf; memmove(p_buf, p_buf + drop, p_len - drop); p_len -= drop; }
        memcpy(p_buf + p_len, b, n); p_len += n;
        LeaveCriticalSection(&p_cs);
        if (g_wnd) PostMessageW(g_wnd, WM_NULL, 0, 0);
    }
    WaitForSingleObject(p_proc, INFINITE); GetExitCodeProcess(p_proc, &p_code);
    InterlockedExchange(&p_alive, 0); if (g_wnd) PostMessageW(g_wnd, WM_NULL, 0, 0);
    return 0;
}
int proc_start(const char *cmdline, const char *cwd, char *err, int cap) {
    if (p_alive) { snprintf(err, cap, "Another task is still running."); return 0; }
    if (!p_cs_init) { InitializeCriticalSection(&p_cs); p_cs_init = 1; }
    if (p_proc) { CloseHandle(p_proc); p_proc = NULL; } if (p_read) { CloseHandle(p_read); p_read = NULL; } if (p_thread) { CloseHandle(p_thread); p_thread = NULL; }
    if (p_job) CloseHandle(p_job);
    p_job = CreateJobObjectW(NULL, NULL);
    if (p_job) { JOBOBJECT_EXTENDED_LIMIT_INFORMATION li = { 0 }; li.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE; SetInformationJobObject(p_job, JobObjectExtendedLimitInformation, &li, sizeof li); }
    SECURITY_ATTRIBUTES sa = { sizeof sa, NULL, TRUE }; HANDLE wr;
    if (!CreatePipe(&p_read, &wr, &sa, 0)) { snprintf(err, cap, "Couldn't create a pipe."); return 0; }
    SetHandleInformation(p_read, HANDLE_FLAG_INHERIT, 0);
    static wchar_t cmd[PATHMAX * 4]; wchar_t wd[PATHMAX]; char c8[PATHMAX * 4];
    snprintf(c8, sizeof c8, "cmd.exe /d /s /c \"%s\"", cmdline);
    u8_to_w(c8, cmd, PATHMAX * 4); u8_to_w(cwd, wd, PATHMAX); for (wchar_t *q = wd; *q; q++) if (*q == L'/') *q = L'\\';
    STARTUPINFOW si = { sizeof si }; si.dwFlags = STARTF_USESTDHANDLES; si.hStdOutput = wr; si.hStdError = wr; si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    PROCESS_INFORMATION pi;
    if (!CreateProcessW(NULL, cmd, NULL, NULL, TRUE, CREATE_NO_WINDOW | CREATE_SUSPENDED, NULL, wd, &si, &pi)) { snprintf(err, cap, "Couldn't start it (error %lu).", GetLastError()); CloseHandle(wr); return 0; }
    if (p_job) AssignProcessToJobObject(p_job, pi.hProcess);
    ResumeThread(pi.hThread);
    CloseHandle(wr); CloseHandle(pi.hThread); p_proc = pi.hProcess; p_len = 0; p_code = 0; p_alive = 1;
    p_thread = CreateThread(NULL, 0, p_reader, NULL, 0, NULL);
    return 1;
}
int proc_running(void) { return p_alive != 0; }
int proc_exit_code(void) { return (int)p_code; }
int proc_read_line(char *out, int cap) {
    if (!p_cs_init) return 0;
    EnterCriticalSection(&p_cs); int got = 0;
    for (int i = 0; i < p_len; i++) if (p_buf[i] == '\n' || p_buf[i] == '\r') {
        int L = i < cap - 1 ? i : cap - 1; memcpy(out, p_buf, L); out[L] = 0;
        memmove(p_buf, p_buf + i + 1, p_len - i - 1); p_len -= i + 1; got = 1; break; }
    if (!got && !p_alive && p_len) { int L = p_len < cap - 1 ? p_len : cap - 1; memcpy(out, p_buf, L); out[L] = 0; p_len = 0; got = 1; }
    LeaveCriticalSection(&p_cs); return got;
}
void proc_kill(void) { if (p_alive && p_job) TerminateJobObject(p_job, 1); else if (p_alive && p_proc) TerminateProcess(p_proc, 1); }

static void resize(int w, int h) {
    if (w < 64 || h < 64) return;
    float sx = (float)w / LW, sy = (float)h / LH; g_scale = sx < sy ? sx : sy;
    int cw = (int)(LW * g_scale + .5f), ch = (int)(LH * g_scale + .5f);
    if (cw != g_cv.w || ch != g_cv.h) { img_free(&g_cv); g_cv = img_new(cw, ch); }
    g_dirty = 1;
}

static void to_logical(LPARAM lp, Event *e) {
    RECT r; GetClientRect(g_wnd, &r);
    float ox = (r.right - g_cv.w) / 2.f, oy = (r.bottom - g_cv.h) / 2.f;
    e->x = (GET_X_LPARAM(lp) - ox) / g_scale; e->y = (GET_Y_LPARAM(lp) - oy) / g_scale;
}

static LRESULT CALLBACK proc(HWND w, UINT m, WPARAM wp, LPARAM lp) {
    Event e = { 0 };
    switch (m) {
    case WM_SIZE: resize(LOWORD(lp), HIWORD(lp)); InvalidateRect(w, NULL, FALSE); return 0;
    case WM_GETMINMAXINFO: { MINMAXINFO *mi = (MINMAXINFO *)lp; mi->ptMinTrackSize.x = 960; mi->ptMinTrackSize.y = 600; return 0; }
    case WM_MOUSEMOVE: e.type = EV_MOVE; to_logical(lp, &e); ui_event(&e); g_dirty = 1; {
        TRACKMOUSEEVENT t = { sizeof t, TME_LEAVE, w, 0 }; TrackMouseEvent(&t); } return 0;
    case WM_MOUSELEAVE: e.type = EV_MOVE; e.x = e.y = -100; ui_event(&e); g_dirty = 1; return 0;
    case WM_LBUTTONDOWN: SetCapture(w); e.type = EV_DOWN; to_logical(lp, &e); ui_event(&e); g_dirty = 1; return 0;
    case WM_LBUTTONUP: ReleaseCapture(); e.type = EV_UP; to_logical(lp, &e); ui_event(&e); g_dirty = 1; return 0;
    case WM_MOUSEWHEEL: e.type = EV_WHEEL; e.wheel = GET_WHEEL_DELTA_WPARAM(wp) / 120.f; ui_event(&e); g_dirty = 1; return 0;
    case WM_KEYDOWN:
        e.type = EV_KEY;
        e.key = wp == VK_UP ? K_UP : wp == VK_DOWN ? K_DOWN : wp == VK_LEFT ? K_LEFT : wp == VK_RIGHT ? K_RIGHT : wp == VK_RETURN ? K_ENTER : wp == VK_ESCAPE ? K_ESC : wp == VK_TAB ? K_TAB : 0;
        if (e.key) { ui_event(&e); g_dirty = 1; } return 0;
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps; HDC dc = BeginPaint(w, &ps);
        RECT r; GetClientRect(w, &r);
        if (g_cv.w) {
            int ox = (r.right - g_cv.w) / 2, oy = (r.bottom - g_cv.h) / 2;
            BITMAPINFO bi = { { sizeof(BITMAPINFOHEADER), g_cv.w, -g_cv.h, 1, 32, BI_RGB } };
            SetDIBitsToDevice(dc, ox, oy, g_cv.w, g_cv.h, 0, 0, 0, g_cv.h, g_cv.px, &bi, DIB_RGB_COLORS);
            HBRUSH b = CreateSolidBrush(RGB(0x14, 0x13, 0x0f));   /* letterbox */
            RECT a = { 0, 0, r.right, oy }, bb = { 0, oy + g_cv.h, r.right, r.bottom }, c = { 0, oy, ox, oy + g_cv.h }, d = { ox + g_cv.w, oy, r.right, oy + g_cv.h };
            FillRect(dc, &a, b); FillRect(dc, &bb, b); FillRect(dc, &c, b); FillRect(dc, &d, b); DeleteObject(b);
        }
        EndPaint(w, &ps); return 0; }
    case WM_CLOSE:
        if (proc_running() && MessageBoxW(w, L"The setup or the music importer is still running. Stop it and close the launcher?", L"Honor Launcher", MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) != IDYES) return 0;
        proc_kill(); DestroyWindow(w); return 0;
    case WM_DESTROY: PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(w, m, wp, lp);
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE prev, PWSTR cmdline, int show) {
    (void)prev; (void)cmdline;
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    wchar_t wexe[MAX_PATH]; GetModuleFileNameW(NULL, wexe, MAX_PATH); wchar_t *sl = wcsrchr(wexe, L'\\'); if (sl) *sl = 0;
    char root[PATHMAX], data[PATHMAX + 16]; w_to_u8(wexe, root, PATHMAX); snprintf(data, sizeof data, "%s\\hldata", root);
    ui_init(root, data); ui_first_page();

    WNDCLASSW wc = { 0 }; wc.lpfnWndProc = proc; wc.hInstance = inst; wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(1)); wc.lpszClassName = L"HonorLauncher";
    RegisterClassW(&wc);
    /* start at 1600 x 960 scaled to fit 85% of the screen */
    RECT wa; SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    float fit = (wa.right - wa.left) * .85f / LW, fy = (wa.bottom - wa.top) * .85f / LH; if (fy < fit) fit = fy;
    UINT dpi = GetDpiForSystem(); float want = dpi / 96.f; if (want > fit) want = fit; if (want < .6f) want = .6f;
    RECT r = { 0, 0, (int)(LW * want), (int)(LH * want) }; AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
    int ww = r.right - r.left, wh = r.bottom - r.top;
    g_wnd = CreateWindowW(L"HonorLauncher", L"Honor Launcher", WS_OVERLAPPEDWINDOW, wa.left + ((wa.right - wa.left) - ww) / 2, wa.top + ((wa.bottom - wa.top) - wh) / 2, ww, wh, NULL, NULL, inst, NULL);
    ShowWindow(g_wnd, show);
    /* dark title bar where supported (DWMWA_USE_IMMERSIVE_DARK_MODE = 20) */
    { HMODULE dwm = LoadLibraryW(L"dwmapi.dll"); if (dwm) { typedef HRESULT (WINAPI *F)(HWND, DWORD, LPCVOID, DWORD); F f = (F)GetProcAddress(dwm, "DwmSetWindowAttribute"); BOOL on = TRUE; if (f) f(g_wnd, 20, &on, sizeof on); } }

    MSG msg; int animating = 1;
    for (;;) {
        while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) { if (msg.message == WM_QUIT) return 0; TranslateMessage(&msg); DispatchMessageW(&msg); }
        if (ui_should_quit()) { DestroyWindow(g_wnd); continue; }
        if (g_dirty || animating) {
            g_dirty = 0;
            animating = g_cv.w ? ui_frame(&g_cv, g_scale) : 0;
            InvalidateRect(g_wnd, NULL, FALSE); UpdateWindow(g_wnd);
            if (animating) { MsgWaitForMultipleObjects(0, NULL, FALSE, 16, QS_ALLINPUT); continue; }
        }
        if (proc_running()) g_dirty = 1;
        int ms = ui_next_ms(); if (proc_running() && (ms < 0 || ms > 250)) ms = 250;
        if (ms < 0 && !proc_running()) WaitMessage();
        else if (MsgWaitForMultipleObjects(0, NULL, FALSE, (DWORD)ms, QS_ALLINPUT) == WAIT_TIMEOUT) g_dirty = 1;
    }
}
