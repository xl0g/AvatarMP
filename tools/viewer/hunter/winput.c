// Tiny input helper for driving a Wine GUI window by posting messages.
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static HWND find_main(void) {
    HWND h = FindWindowW(NULL, L"Hunter v2.2.9");
    return h;
}
static void mouse(HWND h, int x, int y, WPARAM mk, int dbl) {
    LPARAM lp = MAKELPARAM(x, y);
    PostMessageW(h, WM_MOUSEMOVE, mk, lp); Sleep(30);
    PostMessageW(h, WM_LBUTTONDOWN, mk | MK_LBUTTON, lp); Sleep(30);
    PostMessageW(h, WM_LBUTTONUP, mk, lp); Sleep(30);
    if (dbl) {
        PostMessageW(h, WM_LBUTTONDBLCLK, mk | MK_LBUTTON, lp); Sleep(30);
        PostMessageW(h, WM_LBUTTONUP, mk, lp); Sleep(30);
    }
}
static void keydown(HWND h, UINT vk) {
    UINT sc = MapVirtualKeyW(vk, MAPVK_VK_TO_VSC);
    PostMessageW(h, WM_KEYDOWN, vk, 1 | (sc << 16));
}
static void keyup(HWND h, UINT vk) {
    UINT sc = MapVirtualKeyW(vk, MAPVK_VK_TO_VSC);
    PostMessageW(h, WM_KEYUP, vk, 1 | (sc << 16) | (1u << 30) | (1u << 31));
}
static BOOL CALLBACK enum_child(HWND c, LPARAM lp) {
    wchar_t cls[64]; GetClassNameW(c, cls, 64);
    wchar_t txt[128]; GetWindowTextW(c, txt, 128);
    wprintf(L"  child %p id=%d class=%ls text=%ls\n", c, GetDlgCtrlID(c), cls, txt);
    return TRUE;
}
static BOOL CALLBACK enum_top(HWND h, LPARAM lp) {
    wchar_t cls[64]; GetClassNameW(h, cls, 64);
    wchar_t txt[128]; GetWindowTextW(h, txt, 128);
    if (!IsWindowVisible(h)) return TRUE;
    RECT r; GetWindowRect(h, &r);
    wprintf(L"top %p class=%ls text=%ls rect=%ld,%ld,%ld,%ld\n", h, cls, txt, r.left, r.top, r.right, r.bottom);
    if (lp) EnumChildWindows(h, enum_child, 0);
    return TRUE;
}
static HWND g_edit;
static BOOL CALLBACK find_edit(HWND c, LPARAM lp) {
    wchar_t cls[64]; GetClassNameW(c, cls, 64);
    if (!wcscmp(cls, L"Edit") && IsWindowVisible(c) && !g_edit) g_edit = c;
    return TRUE;
}

static void si_mouse(HWND h, int x, int y, DWORD down, DWORD up, int n) {
    POINT p = {x, y}; ClientToScreen(h, &p);
    SetForegroundWindow(h); Sleep(50);
    SetCursorPos(p.x, p.y); Sleep(50);
    int sw = GetSystemMetrics(SM_CXVIRTUALSCREEN), sh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    int vx = GetSystemMetrics(SM_XVIRTUALSCREEN), vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
    INPUT in = {0}; in.type = INPUT_MOUSE;
    in.mi.dx = (LONG)(((p.x - vx) * 65535.0) / (sw - 1)); in.mi.dy = (LONG)(((p.y - vy) * 65535.0) / (sh - 1));
    in.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;
    SendInput(1, &in, sizeof(in)); Sleep(60);
    for (int i = 0; i < n; ++i) {
        in.mi.dwFlags = down; SendInput(1, &in, sizeof(in)); Sleep(40);
        in.mi.dwFlags = up; SendInput(1, &in, sizeof(in)); Sleep(60);
    }
}
static void si_key(WORD vk, int up) {
    INPUT in = {0}; in.type = INPUT_KEYBOARD; in.ki.wVk = vk; in.ki.wScan = MapVirtualKeyW(vk, MAPVK_VK_TO_VSC);
    in.ki.dwFlags = up ? KEYEVENTF_KEYUP : 0; SendInput(1, &in, sizeof(in)); Sleep(15);
}
static void si_char(wchar_t c) {
    INPUT in[2] = {0}; in[0].type = in[1].type = INPUT_KEYBOARD;
    in[0].ki.wScan = in[1].ki.wScan = c; in[0].ki.dwFlags = KEYEVENTF_UNICODE; in[1].ki.dwFlags = KEYEVENTF_UNICODE | KEYEVENTF_KEYUP;
    SendInput(2, in, sizeof(INPUT)); Sleep(15);
}
int wmain(int argc, wchar_t **argv) {
    if (argc < 2) { wprintf(L"usage: winput list|click x y|dclick x y|shiftclick x y|ctrlclick x y|type text|key vk|ctrlkey vk|dialog path\n"); return 1; }
    HWND h = find_main();
    const wchar_t *c = argv[1];
    if (!wcscmp(c, L"list")) { EnumWindows(enum_top, argc > 2); return 0; }
    if (!wcscmp(c, L"dialog")) {
        HWND d = FindWindowW(L"#32770", NULL);
        if (!d) { wprintf(L"no dialog\n"); return 2; }
        g_edit = NULL; EnumChildWindows(d, find_edit, 0);
        if (!g_edit) { wprintf(L"no edit\n"); return 3; }
        SendMessageW(g_edit, WM_SETTEXT, 0, (LPARAM)argv[2]);
        Sleep(100);
        PostMessageW(d, WM_COMMAND, MAKEWPARAM(IDOK, BN_CLICKED), (LPARAM)GetDlgItem(d, IDOK));
        wprintf(L"ok\n");
        return 0;
    }
    if (!h) { wprintf(L"hunter window not found\n"); return 2; }
    if (!wcscmp(c, L"sclick")) si_mouse(h, _wtoi(argv[2]), _wtoi(argv[3]), MOUSEEVENTF_LEFTDOWN, MOUSEEVENTF_LEFTUP, 1);
    else if (!wcscmp(c, L"sdclick")) si_mouse(h, _wtoi(argv[2]), _wtoi(argv[3]), MOUSEEVENTF_LEFTDOWN, MOUSEEVENTF_LEFTUP, 2);
    else if (!wcscmp(c, L"srclick")) si_mouse(h, _wtoi(argv[2]), _wtoi(argv[3]), MOUSEEVENTF_RIGHTDOWN, MOUSEEVENTF_RIGHTUP, 1);
    else if (!wcscmp(c, L"sshiftclick")) { SetForegroundWindow(h); si_key(VK_SHIFT, 0); si_mouse(h, _wtoi(argv[2]), _wtoi(argv[3]), MOUSEEVENTF_LEFTDOWN, MOUSEEVENTF_LEFTUP, 1); si_key(VK_SHIFT, 1); }
    else if (!wcscmp(c, L"sctrlclick")) { SetForegroundWindow(h); si_key(VK_CONTROL, 0); si_mouse(h, _wtoi(argv[2]), _wtoi(argv[3]), MOUSEEVENTF_LEFTDOWN, MOUSEEVENTF_LEFTUP, 1); si_key(VK_CONTROL, 1); }
    else if (!wcscmp(c, L"utype")) {
        SetForegroundWindow(h); Sleep(50);
        for (const wchar_t *s = argv[2]; *s; ++s) {
            INPUT in = {0}; in.type = INPUT_KEYBOARD; in.ki.wScan = *s; in.ki.dwFlags = KEYEVENTF_UNICODE;
            SendInput(1, &in, sizeof(in)); Sleep(15);
        }
    }
    else if (!wcscmp(c, L"ptype")) {
        for (const wchar_t *s = argv[2]; *s; ++s) { PostMessageW(h, WM_CHAR, *s, 1); Sleep(15); }
    }
    else if (!wcscmp(c, L"vtype")) {
        SetForegroundWindow(h); Sleep(50);
        for (const wchar_t *s = argv[2]; *s; ++s) {
            SHORT v = VkKeyScanW(*s); if (v == -1) continue;
            int shift = (v >> 8) & 1;
            if (shift) si_key(VK_SHIFT, 0);
            si_key(v & 0xff, 0); si_key(v & 0xff, 1);
            if (shift) si_key(VK_SHIFT, 1);
        }
    }
    else if (!wcscmp(c, L"stype")) { SetForegroundWindow(h); Sleep(50); for (const wchar_t *s = argv[2]; *s; ++s) si_char(*s); }
    else if (!wcscmp(c, L"skey")) { SetForegroundWindow(h); Sleep(50); WORD vk = (WORD)wcstoul(argv[2], NULL, 0); si_key(vk, 0); si_key(vk, 1); }
    else if (!wcscmp(c, L"sctrlkey")) { SetForegroundWindow(h); Sleep(50); WORD vk = (WORD)wcstoul(argv[2], NULL, 0); si_key(VK_CONTROL, 0); si_key(vk, 0); si_key(vk, 1); si_key(VK_CONTROL, 1); }
    else if (!wcscmp(c, L"swheel")) { POINT p = {_wtoi(argv[2]), _wtoi(argv[3])}; ClientToScreen(h, &p); SetForegroundWindow(h); SetCursorPos(p.x, p.y); Sleep(30); INPUT in = {0}; in.type = INPUT_MOUSE; in.mi.dwFlags = MOUSEEVENTF_WHEEL; in.mi.mouseData = _wtoi(argv[4]); SendInput(1, &in, sizeof(in)); }
    else if (!wcscmp(c, L"sdrag")) {
        POINT a = {_wtoi(argv[2]), _wtoi(argv[3])}, b = {_wtoi(argv[4]), _wtoi(argv[5])};
        ClientToScreen(h, &a); ClientToScreen(h, &b); SetForegroundWindow(h);
        int sw = GetSystemMetrics(SM_CXVIRTUALSCREEN), sh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
        int vx = GetSystemMetrics(SM_XVIRTUALSCREEN), vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
        INPUT in = {0}; in.type = INPUT_MOUSE;
        for (int i = 0; i <= 20; ++i) {
            int x = a.x + (b.x - a.x) * i / 20, y = a.y + (b.y - a.y) * i / 20;
            in.mi.dx = (LONG)(((x - vx) * 65535.0) / (sw - 1)); in.mi.dy = (LONG)(((y - vy) * 65535.0) / (sh - 1));
            in.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK; SendInput(1, &in, sizeof(in)); Sleep(20);
            if (i == 0) { in.mi.dwFlags = MOUSEEVENTF_LEFTDOWN; SendInput(1, &in, sizeof(in)); Sleep(40); }
        }
        in.mi.dwFlags = MOUSEEVENTF_LEFTUP; SendInput(1, &in, sizeof(in));
    }
    else if (!wcscmp(c, L"clip")) {
        if (!OpenClipboard(NULL)) { wprintf(L"noclip\n"); return 4; }
        HANDLE d = GetClipboardData(CF_UNICODETEXT);
        if (!d) { CloseClipboard(); wprintf(L"empty\n"); return 5; }
        const wchar_t *t = GlobalLock(d);
        int n = WideCharToMultiByte(CP_UTF8, 0, t, -1, NULL, 0, NULL, NULL);
        char *u = malloc(n); WideCharToMultiByte(CP_UTF8, 0, t, -1, u, n, NULL, NULL);
        FILE *f = _wfopen(argv[2], L"wb"); fwrite(u, 1, n - 1, f); fclose(f);
        GlobalUnlock(d); CloseClipboard(); wprintf(L"wrote %d bytes\n", n - 1);
        return 0;
    }
    else if (!wcscmp(c, L"click")) mouse(h, _wtoi(argv[2]), _wtoi(argv[3]), 0, 0);
    else if (!wcscmp(c, L"dclick")) mouse(h, _wtoi(argv[2]), _wtoi(argv[3]), 0, 1);
    else if (!wcscmp(c, L"shiftclick")) { keydown(h, VK_SHIFT); Sleep(30); mouse(h, _wtoi(argv[2]), _wtoi(argv[3]), MK_SHIFT, 0); keyup(h, VK_SHIFT); }
    else if (!wcscmp(c, L"ctrlclick")) { keydown(h, VK_CONTROL); Sleep(30); mouse(h, _wtoi(argv[2]), _wtoi(argv[3]), MK_CONTROL, 0); keyup(h, VK_CONTROL); }
    else if (!wcscmp(c, L"move")) PostMessageW(h, WM_MOUSEMOVE, 0, MAKELPARAM(_wtoi(argv[2]), _wtoi(argv[3])));
    else if (!wcscmp(c, L"wheel")) { POINT p = {_wtoi(argv[2]), _wtoi(argv[3])}; ClientToScreen(h, &p); PostMessageW(h, WM_MOUSEWHEEL, MAKEWPARAM(0, _wtoi(argv[4])), MAKELPARAM(p.x, p.y)); }
    else if (!wcscmp(c, L"type")) {
        for (const wchar_t *s = argv[2]; *s; ++s) {
            SHORT v = VkKeyScanW(*s); UINT vk = v & 0xff;
            keydown(h, vk); PostMessageW(h, WM_CHAR, *s, 1); keyup(h, vk); Sleep(20);
        }
    }
    else if (!wcscmp(c, L"key")) { UINT vk = wcstoul(argv[2], NULL, 0); keydown(h, vk); Sleep(30); keyup(h, vk); }
    else if (!wcscmp(c, L"ctrlkey")) { UINT vk = wcstoul(argv[2], NULL, 0); keydown(h, VK_CONTROL); keydown(h, vk); Sleep(30); keyup(h, vk); keyup(h, VK_CONTROL); }
    else if (!wcscmp(c, L"rect")) { RECT r; GetClientRect(h, &r); POINT p = {0,0}; ClientToScreen(h, &p); wprintf(L"client %ldx%ld at %ld,%ld\n", r.right, r.bottom, p.x, p.y); }
    Sleep(50);
    return 0;
}
