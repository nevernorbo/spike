// Windows: a keyboard hook for the hotkey, SendInput for typing, waveIn for sound and a notification area icon.
// A hook has to answer within milliseconds, or every key press on the computer lags. So it has a thread to itself, together
// with the icon, and never waits for the speech engine.
#include "spike.h"
#include <windows.h>
#include <mmsystem.h>
#include <shellapi.h>
#include <string.h>

static uint32_t events[32];
static unsigned first_event, last_event;
static SRWLOCK lock = SRWLOCK_INIT;
static HANDLE bell;  // rings for events and for sound
static HWND window;
static DWORD thread;
static UINT hot_mods, hot_key;
static volatile LONG key_pressed;
static wchar_t languages[1024];
static UINT language;
static NOTIFYICONDATAW icon = {.cbSize = sizeof icon};
static HWND target;  // the last window that wasn't the taskbar

enum { ICON_CALL = WM_APP, POKE_CALL, OPEN_SETTINGS = 1000 };

static void push(uint32_t e) {
    AcquireSRWLockExclusive(&lock);
    if (last_event - first_event < 32) events[last_event++ % 32] = e;
    ReleaseSRWLockExclusive(&lock);
    SetEvent(bell);
}
static bool down(int key) { return GetAsyncKeyState(key) & 0x8000; }
static UINT mods_down(void) {
    return (down(VK_CONTROL) ? MOD_CTRL_ : 0) | (down(VK_MENU) ? MOD_ALT_ : 0) | (down(VK_SHIFT) ? MOD_SHIFT_ : 0)
         | (down(VK_LWIN) || down(VK_RWIN) ? MOD_SUPER_ : 0);
}
static INPUT tap(WORD key, WORD scan, DWORD flags) { return (INPUT){.type = INPUT_KEYBOARD, .ki = {.wVk = key, .wScan = scan, .dwFlags = flags}}; }

static LRESULT CALLBACK on_key(int code, WPARAM what, LPARAM data) {
    static bool held;
    const KBDLLHOOKSTRUCT *k = (void *)data;
    if (code == HC_ACTION && !(k->flags & LLKHF_INJECTED)) {
        bool press = what == WM_KEYDOWN || what == WM_SYSKEYDOWN;
        if (k->vkCode == hot_key && press && (held || mods_down() == hot_mods)) {
            if (!held) {
                held = true;
                push(EV_TOGGLE);
                // Windows would see its key go down and up with nothing in between, and open the Start menu. This key means nothing.
                INPUT none[] = {tap(0xe8, 0, 0), tap(0xe8, 0, KEYEVENTF_KEYUP)};
                SendInput(2, none, sizeof *none);
            }
            return 1;
        }
        if (k->vkCode == hot_key && !press && held) { held = false; return 1; }
        bool mod = (k->vkCode >= VK_LSHIFT && k->vkCode <= VK_RMENU) || k->vkCode == VK_LWIN || k->vkCode == VK_RWIN;
        if (press && !mod) InterlockedExchange(&key_pressed, 1);
    }
    return CallNextHookEx(NULL, code, what, data);
}

static void CALLBACK on_front(HWINEVENTHOOK h, DWORD e, HWND w, LONG o, LONG c, DWORD t, DWORD ms) {
    (void)h, (void)e, (void)o, (void)c, (void)t, (void)ms;
    wchar_t name[64] = L"";
    GetClassNameW(w, name, 64);
    if (w && w != window && wcscmp(name, L"Shell_TrayWnd") && wcscmp(name, L"Shell_SecondaryTrayWnd") && wcscmp(name, L"NotifyIconOverflowWindow")
        && wcscmp(name, L"TopLevelWindowForOverflowXamlIsland")) target = w;
}

static void open_menu(void) {
    HMENU m = CreatePopupMenu();
    wchar_t names[1024], *rest = NULL;
    AcquireSRWLockShared(&lock);
    memcpy(names, languages, sizeof names);
    UINT on = language, i = 0;
    ReleaseSRWLockShared(&lock);
    for (wchar_t *n = wcstok_s(names, L"\n", &rest); n; n = wcstok_s(NULL, L"\n", &rest), i++) {
        wchar_t full[128];
        if (!GetLocaleInfoEx(n, LOCALE_SLOCALIZEDLANGUAGENAME, full, 128)) wcsncpy_s(full, 128, n, _TRUNCATE);
        AppendMenuW(m, MF_STRING | (i == on ? MF_CHECKED : 0), EV_LANGUAGE + i, full);
    }
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    AppendMenuW(m, MF_STRING, OPEN_SETTINGS, L"Settings");
    AppendMenuW(m, MF_STRING, EV_QUIT, L"Quit Spike");
    POINT at;
    GetCursorPos(&at);
    // Without this the menu stays open when you click next to it.
    SetForegroundWindow(window);
    UINT picked = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, at.x, at.y, 0, window, NULL);
    DestroyMenu(m);
    if (target) SetForegroundWindow(target);
    if (picked == OPEN_SETTINGS) {
        wchar_t file[MAX_PATH];
        ExpandEnvironmentStringsW(L"%APPDATA%\\Spike\\config.toml", file, MAX_PATH);
        ShellExecuteW(NULL, L"open", L"notepad.exe", file, NULL, SW_SHOWNORMAL);
    } else if (picked) push(picked);
}

static UINT taskbar_made;
static LRESULT CALLBACK on_message(HWND w, UINT m, WPARAM a, LPARAM b) {
    if (m == ICON_CALL && b == WM_LBUTTONUP) {
        // The click went to the taskbar. Go back to where the text should appear.
        if (target) SetForegroundWindow(target);
        push(EV_TOGGLE);
    } else if (m == ICON_CALL && b == WM_RBUTTONUP) open_menu();
    else if (m == POKE_CALL) push((uint32_t)a);
    else if (m == WM_ENDSESSION && a) push(EV_QUIT);
    else if (m == taskbar_made && taskbar_made) Shell_NotifyIconW(NIM_ADD, &icon);
    else return DefWindowProcW(w, m, a, b);
    return 0;
}

static DWORD WINAPI desk(void *ready) {
    WNDCLASSW c = {.lpfnWndProc = on_message, .hInstance = GetModuleHandleW(NULL), .lpszClassName = L"SpikeWindow"};
    RegisterClassW(&c);
    // Never shown. It has to be an ordinary window to hear that the taskbar has restarted.
    window = CreateWindowExW(WS_EX_TOOLWINDOW, c.lpszClassName, L"Spike", WS_POPUP, 0, 0, 0, 0, NULL, NULL, c.hInstance, NULL);
    taskbar_made = RegisterWindowMessageW(L"TaskbarCreated");
    icon.hWnd = window;
    icon.uID = 1;
    icon.uFlags = NIF_MESSAGE | NIF_TIP | NIF_SHOWTIP;
    icon.uCallbackMessage = ICON_CALL;
    wcscpy_s(icon.szTip, 128, L"Spike");
    Shell_NotifyIconW(NIM_ADD, &icon);
    SetWindowsHookExW(WH_KEYBOARD_LL, on_key, c.hInstance, 0);
    SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, NULL, on_front, 0, 0, WINEVENT_OUTOFCONTEXT);
    on_front(NULL, 0, GetForegroundWindow(), 0, 0, 0, 0);
    SetEvent(ready);
    MSG m;
    while (GetMessageW(&m, NULL, 0, 0) > 0) DispatchMessageW(&m);
    Shell_NotifyIconW(NIM_DELETE, &icon);
    return 0;
}

bool spike_poke(uint32_t event) {
    HWND w = FindWindowW(L"SpikeWindow", NULL);
    return w && PostMessageW(w, POKE_CALL, event, 0);
}
bool spike_open(uint32_t mods, uint32_t key) {
    CreateMutexW(NULL, FALSE, L"Local\\Spike");
    if (GetLastError() == ERROR_ALREADY_EXISTS) return false;
    hot_mods = mods;
    hot_key = key > 256 ? VK_F1 + key - 257 : key;
    bell = CreateEventW(NULL, FALSE, FALSE, NULL);
    HANDLE ready = CreateEventW(NULL, FALSE, FALSE, NULL), t = CreateThread(NULL, 0, desk, ready, 0, &thread);
    SetThreadPriority(t, THREAD_PRIORITY_HIGHEST);
    WaitForSingleObject(ready, 5000);
    return true;
}
void spike_close(void) {
    spike_listen(false);
    PostThreadMessageW(thread, WM_QUIT, 0, 0);
    Sleep(100);
}
size_t spike_trouble(uint8_t *out, size_t size) { (void)out, (void)size; return 0; }

// ---- Microphone ----

enum { PIECES = 128, PIECE = 640 };  // 128 pieces of 40 ms: five seconds, for when the engine is busy
static HWAVEIN mic;
static WAVEHDR pieces[PIECES];
static int16_t sound[PIECES][PIECE];
static int next_piece;
static float kept[PIECES * PIECE];  // what was still coming in when the microphone went off
static size_t kept_in, kept_out;

// Moves finished pieces to `out`, and gives them back to Windows to fill again.
static size_t collect(float *out, size_t size) {
    size_t n = 0;
    while (mic && size - n >= PIECE && pieces[next_piece].dwFlags & WHDR_DONE) {
        WAVEHDR *p = &pieces[next_piece];
        for (DWORD i = 0; i < p->dwBytesRecorded / 2; i++) out[n++] = sound[next_piece][i] / 32768.f;
        p->dwFlags &= ~WHDR_DONE;
        p->dwBytesRecorded = 0;
        waveInAddBuffer(mic, p, sizeof *p);
        next_piece = (next_piece + 1) % PIECES;
    }
    return n;
}
bool spike_listen(bool on) {
    if (!on) {
        if (!mic) return true;
        waveInStop(mic);
        kept_in = collect(kept, PIECES * PIECE);
        kept_out = 0;
        HWAVEIN old = mic;
        mic = NULL;
        waveInReset(old);
        for (int i = 0; i < PIECES; i++) waveInUnprepareHeader(old, &pieces[i], sizeof *pieces);
        waveInClose(old);
        return true;
    }
    if (mic) return true;
    WAVEFORMATEX f = {WAVE_FORMAT_PCM, 1, 16000, 32000, 2, 16, 0};
    if (waveInOpen(&mic, WAVE_MAPPER, &f, (DWORD_PTR)bell, 0, CALLBACK_EVENT)) { mic = NULL; return false; }
    kept_in = kept_out = 0;
    next_piece = 0;
    for (int i = 0; i < PIECES; i++) {
        pieces[i] = (WAVEHDR){.lpData = (char *)sound[i], .dwBufferLength = sizeof sound[i]};
        waveInPrepareHeader(mic, &pieces[i], sizeof *pieces);
        waveInAddBuffer(mic, &pieces[i], sizeof *pieces);
    }
    return waveInStart(mic) == 0 || (spike_listen(false), false);
}
size_t spike_hear(float *out, size_t size) {
    size_t n = 0;
    while (n < size && kept_out < kept_in) out[n++] = kept[kept_out++];
    return n + collect(out + n, size - n);
}

uint32_t spike_wait(int32_t ms) {
    for (int turn = 0;; turn++) {
        uint32_t e = EV_NONE;
        AcquireSRWLockExclusive(&lock);
        if (first_event != last_event) e = events[first_event++ % 32];
        ReleaseSRWLockExclusive(&lock);
        if (e || turn) return e;
        WaitForSingleObject(bell, ms < 0 ? INFINITE : (DWORD)ms);
    }
}

// ---- Typing ----

bool spike_moved(void) {
    static HWND front;
    bool moved = InterlockedExchange(&key_pressed, 0);
    // The lowest bit: pressed since we last asked.
    for (int b = VK_LBUTTON; b <= VK_XBUTTON2; b++) if (b != VK_CANCEL && GetAsyncKeyState(b) & 0x8001) moved = true;
    HWND now = GetForegroundWindow();
    if (now != front) moved = true;
    front = now;
    return moved;
}
// Waits until Ctrl, Alt, Shift and Windows are up. After five seconds it lets go of them itself.
static void settle(void) {
    for (int i = 0; i < 500; i++) {
        if (!mods_down()) return;
        Sleep(10);
    }
    static const WORD KEYS[] = {VK_LCONTROL, VK_RCONTROL, VK_LMENU, VK_RMENU, VK_LSHIFT, VK_RSHIFT, VK_LWIN, VK_RWIN};
    for (int i = 0; i < 8; i++)
        if (down(KEYS[i])) SendInput(1, (INPUT[]){tap(KEYS[i], 0, KEYEVENTF_KEYUP)}, sizeof(INPUT));
}
void spike_erase(uint32_t count) {
    settle();
    WORD scan = (WORD)MapVirtualKeyW(VK_BACK, MAPVK_VK_TO_VSC);
    while (count--) SendInput(2, (INPUT[]){tap(VK_BACK, scan, 0), tap(VK_BACK, scan, KEYEVENTF_KEYUP)}, sizeof(INPUT));
}
void spike_type(const uint8_t *text, size_t size) {
    settle();
    wchar_t wide[512];
    INPUT keys[1024];
    while (size) {
        // In lots of at most 512 bytes, cut between characters.
        size_t part = size < 512 ? size : 512;
        while (part < size && (text[part] & 0xc0) == 0x80) part--;
        int n = MultiByteToWideChar(CP_UTF8, 0, (const char *)text, (int)part, wide, 512);
        for (int i = 0; i < n; i++) {
            keys[2 * i] = tap(0, wide[i], KEYEVENTF_UNICODE);
            keys[2 * i + 1] = tap(0, wide[i], KEYEVENTF_UNICODE | KEYEVENTF_KEYUP);
        }
        SendInput(2 * n, keys, sizeof *keys);
        text += part;
        size -= part;
    }
}

// ---- The icon ----

uint32_t spike_side(void) { return (uint32_t)GetSystemMetrics(SM_CXSMICON); }
void spike_show(const uint8_t *pixels, size_t size, uint32_t side, const uint8_t *tip, size_t tip_size) {
    BITMAPINFO b = {.bmiHeader = {.biSize = sizeof b.bmiHeader, .biWidth = (LONG)side, .biHeight = -(LONG)side, .biPlanes = 1, .biBitCount = 32}};
    uint8_t *to;
    HBITMAP color = CreateDIBSection(NULL, &b, DIB_RGB_COLORS, (void **)&to, NULL, 0), mask = CreateBitmap((int)side, (int)side, 1, 1, NULL);
    if (!color || !mask) return;
    for (size_t i = 0; i + 4 <= size; i += 4) to[i] = pixels[i + 2], to[i + 1] = pixels[i + 1], to[i + 2] = pixels[i], to[i + 3] = pixels[i + 3];
    HICON old = icon.hIcon;
    icon.hIcon = CreateIconIndirect(&(ICONINFO){.fIcon = TRUE, .hbmMask = mask, .hbmColor = color});
    icon.uFlags |= NIF_ICON;
    icon.szTip[MultiByteToWideChar(CP_UTF8, 0, (const char *)tip, (int)tip_size, icon.szTip, 127)] = 0;
    Shell_NotifyIconW(NIM_MODIFY, &icon);
    if (old) DestroyIcon(old);
    DeleteObject(color);
    DeleteObject(mask);
}
void spike_menu(const uint8_t *names, size_t size, uint32_t on) {
    AcquireSRWLockExclusive(&lock);
    languages[MultiByteToWideChar(CP_UTF8, 0, (const char *)names, (int)size, languages, 1023)] = 0;
    language = on;
    ReleaseSRWLockExclusive(&lock);
}
