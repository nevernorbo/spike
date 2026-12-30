// Windows: a keyboard hook for the hotkey, SendInput for typing, waveIn for sound and a notification area icon.
// A hook has to answer within milliseconds, or every key press on the computer lags. So it has a thread to itself, together
// with the icon, and never waits for the speech engine.
#include "spike.h"
#include <windows.h>
#include <mmsystem.h>
#include <shellapi.h>
#include <initguid.h>
#include <objbase.h>
#include <shlobj.h>
#include <knownfolders.h>
#include <stdio.h>
#include <string.h>

static uint32_t events[32];
static unsigned first_event, last_event;
static SRWLOCK lock = SRWLOCK_INIT;
static HANDLE bell;  // rings for events and for sound
static HWND window;
static DWORD thread;
static volatile LONG hot_mods[2], hot_key[2], key_pressed;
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

static bool is_mod(DWORD key) { return (key >= VK_LSHIFT && key <= VK_RMENU) || key == VK_LWIN || key == VK_RWIN; }
// Windows would see its key go down and up with nothing in between, and open the Start menu. This key means nothing.
static void hide_mods(void) { SendInput(2, (INPUT[]){tap(0xe8, 0, 0), tap(0xe8, 0, KEYEVENTF_KEYUP)}, sizeof(INPUT)); }

static LRESULT CALLBACK on_key(int code, WPARAM what, LPARAM data) {
    static DWORD held[2];  // our keys while they are down, also if the settings change them meanwhile
    const KBDLLHOOKSTRUCT *k = (void *)data;
    if (code == HC_ACTION && !(k->flags & LLKHF_INJECTED)) {
        bool press = what == WM_KEYDOWN || what == WM_SYSKEYDOWN;
        for (int i = 0; i < 2; i++) {
            if (k->vkCode != held[i]) continue;
            // Holding a key down presses it again and again.
            if (press) return 1;
            held[i] = 0;
            if (i == KEYS_TALK) push(EV_HUSH);
            return 1;
        }
        for (int i = 0; press && i < 2; i++) {
            if (k->vkCode != (DWORD)hot_key[i] || mods_down() != (UINT)hot_mods[i]) continue;
            held[i] = k->vkCode;
            push(i == KEYS_TALK ? EV_TALK : EV_TOGGLE);
            hide_mods();
            return 1;
        }
        if (press && !is_mod(k->vkCode)) InterlockedExchange(&key_pressed, 1);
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
    if (picked == OPEN_SETTINGS) {
        wchar_t spike[MAX_PATH];
        GetModuleFileNameW(NULL, spike, MAX_PATH);
        // The browser may come to the front, so the window from before doesn't.
        AllowSetForegroundWindow(ASFW_ANY);
        ShellExecuteW(NULL, L"open", spike, L"settings", NULL, SW_SHOWNORMAL);
        return;
    }
    if (target) SetForegroundWindow(target);
    if (picked) push(picked);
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
bool spike_hotkey(uint32_t which, uint32_t mods, uint32_t key) {
    InterlockedExchange(&hot_mods[which], (LONG)mods);
    InterlockedExchange(&hot_key[which], (LONG)(key > 256 ? VK_F1 + key - 257 : key));
    return true;
}
bool spike_open(void) {
    CreateMutexW(NULL, FALSE, L"Local\\Spike");
    if (GetLastError() == ERROR_ALREADY_EXISTS) return false;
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

// Windows takes big blocks back as soon as they are freed.
void spike_give_back(void) {}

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

// ---- Installing, for this user only, so without administrator rights ----

#define RUN_KEY L"Software\\Microsoft\\Windows\\CurrentVersion\\Run"
#define APPS_KEY L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\Spike"
enum { LONG_PATH = 1024 };

static void widen(const uint8_t *text, size_t size, wchar_t *out, int room) {
    out[MultiByteToWideChar(CP_UTF8, 0, (const char *)text, (int)size, out, room - 1)] = 0;
}
bool spike_ask(const uint8_t *text, size_t size) {
    wchar_t wide[1024];
    widen(text, size, wide, 1024);
    return MessageBoxW(NULL, wide, L"Spike", MB_YESNO | MB_ICONQUESTION | MB_SETFOREGROUND) == IDYES;
}
void spike_tell(const uint8_t *text, size_t size) {
    wchar_t wide[1024];
    widen(text, size, wide, 1024);
    MessageBoxW(NULL, wide, L"Spike", MB_OK | MB_ICONWARNING | MB_SETFOREGROUND);
}
void spike_make_way(void) {
    HWND w = FindWindowW(L"SpikeWindow", NULL);
    if (!w) return;
    DWORD id = 0;
    GetWindowThreadProcessId(w, &id);
    HANDLE p = OpenProcess(SYNCHRONIZE, FALSE, id);
    PostMessageW(w, POKE_CALL, EV_QUIT, 0);
    if (p) WaitForSingleObject(p, 10000), CloseHandle(p);
}
static bool set_text(HKEY k, const wchar_t *name, const wchar_t *text) {
    return !RegSetValueExW(k, name, 0, REG_SZ, (const BYTE *)text, (DWORD)((wcslen(text) + 1) * sizeof *text));
}
static bool link_path(wchar_t *out) {
    wchar_t *menu = NULL;
    bool ok = SUCCEEDED(SHGetKnownFolderPath(&FOLDERID_Programs, 0, NULL, &menu));
    if (ok) swprintf(out, LONG_PATH, L"%ls\\Spike.lnk", menu);
    CoTaskMemFree(menu);
    return ok;
}
static bool add_link(const wchar_t *exe) {
    wchar_t at[LONG_PATH];
    IShellLinkW *l = NULL;
    IPersistFile *f = NULL;
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    if (!link_path(at) || FAILED(CoCreateInstance(&CLSID_ShellLink, NULL, CLSCTX_INPROC_SERVER, &IID_IShellLinkW, (void **)&l))) return false;
    l->lpVtbl->SetPath(l, exe);
    l->lpVtbl->SetDescription(l, L"Types what you say");
    bool ok = SUCCEEDED(l->lpVtbl->QueryInterface(l, &IID_IPersistFile, (void **)&f)) && SUCCEEDED(f->lpVtbl->Save(f, at, TRUE));
    if (f) f->lpVtbl->Release(f);
    l->lpVtbl->Release(l);
    return ok;
}
bool spike_install(const uint8_t *folder, size_t size) {
    wchar_t dir[512], self[LONG_PATH], exe[LONG_PATH], old[LONG_PATH], text[LONG_PATH];
    widen(folder, size, dir, 512);
    GetModuleFileNameW(NULL, self, LONG_PATH);
    swprintf(exe, LONG_PATH, L"%ls\\spike.exe", dir);
    swprintf(old, LONG_PATH, L"%ls\\spike.old.exe", dir);
    if (_wcsicmp(self, exe)) {
        // The settings page may still run from the old one. That can't be overwritten, but it can be renamed.
        DeleteFileW(old);
        if (!CopyFileW(self, exe, FALSE) && !(MoveFileExW(exe, old, MOVEFILE_REPLACE_EXISTING) && CopyFileW(self, exe, FALSE))) return false;
    }
    HKEY k;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, APPS_KEY, 0, NULL, 0, KEY_WRITE, NULL, &k, NULL)) return false;
    DWORD one = 1;
    swprintf(text, LONG_PATH, L"\"%ls\" uninstall", exe);
    bool ok = set_text(k, L"DisplayName", L"Spike") && set_text(k, L"DisplayIcon", exe) && set_text(k, L"DisplayVersion", L"0.1.0") && set_text(k, L"InstallLocation", dir)
           && set_text(k, L"UninstallString", text);
    RegSetValueExW(k, L"NoModify", 0, REG_DWORD, (BYTE *)&one, sizeof one);
    RegSetValueExW(k, L"NoRepair", 0, REG_DWORD, (BYTE *)&one, sizeof one);
    RegCloseKey(k);
    if (RegCreateKeyExW(HKEY_CURRENT_USER, RUN_KEY, 0, NULL, 0, KEY_WRITE, NULL, &k, NULL)) return false;
    swprintf(text, LONG_PATH, L"\"%ls\"", exe);
    ok = set_text(k, L"Spike", text) && ok;
    RegCloseKey(k);
    ok = add_link(exe) && ok;
    return (INT_PTR)ShellExecuteW(NULL, L"open", exe, NULL, dir, SW_SHOWNORMAL) > 32 && ok;
}
bool spike_uninstall(const uint8_t *folder, size_t size) {
    wchar_t dir[512], at[LONG_PATH], line[4096], cmd[MAX_PATH];
    widen(folder, size, dir, 512);
    RegDeleteKeyW(HKEY_CURRENT_USER, APPS_KEY);
    RegDeleteKeyValueW(HKEY_CURRENT_USER, RUN_KEY, L"Spike");
    if (link_path(at)) DeleteFileW(at);
    // A program can't delete itself while it runs. Only our own files go, and the folder if nothing else is in it.
    GetEnvironmentVariableW(L"ComSpec", cmd, MAX_PATH);
    swprintf(line, 4096, L"cmd.exe /d /c \"ping -n 3 127.0.0.1 >nul & del /q \"%ls\\spike.exe\" \"%ls\\spike.old.exe\" & rd \"%ls\"\"", dir, dir, dir);
    STARTUPINFOW s = {.cb = sizeof s};
    PROCESS_INFORMATION p;
    SetCurrentDirectoryW(L"C:\\");
    if (!CreateProcessW(cmd, line, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, L"C:\\", &s, &p)) return false;
    CloseHandle(p.hThread);
    CloseHandle(p.hProcess);
    return true;
}
