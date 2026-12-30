// Linux: typing through X11 or Wayland's virtual keyboard, the hotkey through X11, sound through ALSA (which PipeWire and
// PulseAudio also answer to) and the icon through D-Bus. The libraries are opened while running, so Spike starts on any
// desktop and building it takes no extra packages. The few declarations we need from them are below.
#define _GNU_SOURCE
#include "spike.h"
#include <dlfcn.h>
#include <errno.h>
#include <malloc.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#define FN(ret, name, ...) static ret (*name)(__VA_ARGS__)
#define GET(lib, name) (*(void **)&name = dlsym(lib, #name))

static uint32_t events[32];
static unsigned first_event, last_event;
static char trouble[512];
static bool listening;

static void push(uint32_t e) { if (last_event - first_event < 32) events[last_event++ % 32] = e; }
static void complain(const char *why) {
    size_t n = strlen(trouble);
    snprintf(trouble + n, sizeof trouble - n, "%s%s", n ? "\n" : "", why);
}
static void nap(long us) { nanosleep(&(struct timespec){0, us * 1000}, NULL); }
size_t spike_trouble(uint8_t *out, size_t size) {
    size_t n = strlen(trouble);
    if (n > size) n = size;
    memcpy(out, trouble, n);
    return n;
}

// The next character of `text`, or 0 at the end.
static uint32_t next_char(const uint8_t *text, size_t size, size_t *at) {
    if (*at >= size) return 0;
    uint32_t c = text[(*at)++];
    int more = c >= 0xf0 ? 3 : c >= 0xe0 ? 2 : c >= 0xc0 ? 1 : 0;
    if (more) c &= 0x3f >> more;
    while (more-- && *at < size) c = c << 6 | (text[(*at)++] & 0x3f);
    return c;
}
static uint32_t keysym(uint32_t c) { return c < 0x100 ? c : 0x01000000 | c; }

// ---- One Spike at a time, and `spike toggle` ----

static int door = -1;
static socklen_t door_name(struct sockaddr_un *a) {
    *a = (struct sockaddr_un){.sun_family = AF_UNIX};
    // The first byte stays 0: a name without a file.
    return offsetof(struct sockaddr_un, sun_path) + 1 + snprintf(a->sun_path + 1, sizeof a->sun_path - 1, "spike-%u", getuid());
}
bool spike_poke(uint32_t event) {
    struct sockaddr_un a;
    socklen_t n = door_name(&a);
    int s = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    bool sent = sendto(s, &event, sizeof event, 0, (void *)&a, n) == sizeof event;
    close(s);
    return sent;
}
static bool open_door(void) {
    struct sockaddr_un a;
    socklen_t n = door_name(&a);
    door = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    return bind(door, (void *)&a, n) == 0;
}
static void read_door(void) {
    uint32_t e;
    struct ucred who;
    // Abstract names have no permissions, so check that the sender is the same user.
    char room[CMSG_SPACE(sizeof who)];
    for (;;) {
        struct iovec io = {&e, sizeof e};
        struct msghdr m = {.msg_iov = &io, .msg_iovlen = 1, .msg_control = room, .msg_controllen = sizeof room};
        if (recvmsg(door, &m, 0) != sizeof e) return;
        struct cmsghdr *c = CMSG_FIRSTHDR(&m);
        if (!c || c->cmsg_type != SCM_CREDENTIALS) continue;
        memcpy(&who, CMSG_DATA(c), sizeof who);
        if (who.uid == getuid()) push(e);
    }
}

// ---- X11 ----

typedef struct { int type; unsigned long serial; int sent; void *display; unsigned long window, root, sub, time; int x, y, rx, ry; unsigned state, code; } KeyEvent;
typedef union { int type; KeyEvent key; long pad[24]; } Event;
typedef struct { unsigned char group, locked_group; unsigned short base_group, latched_group; unsigned char mods, base_mods, latched_mods, locked_mods, compat, grab, compat_grab, lookup, compat_lookup; unsigned short buttons; } KeyState;
FN(void *, XOpenDisplay, const char *);
FN(int, XCloseDisplay, void *);
FN(int, XConnectionNumber, void *);
FN(int, XPending, void *);
FN(int, XNextEvent, void *, Event *);
FN(int, XSync, void *, int);
FN(void *, XSetErrorHandler, int (*)(void *, void *));
FN(unsigned long, XDefaultRootWindow, void *);
FN(int, XGrabKey, void *, int, unsigned, unsigned long, int, int, int);
FN(int, XUngrabKey, void *, int, unsigned, unsigned long);
FN(unsigned char, XKeysymToKeycode, void *, unsigned long);
FN(unsigned long, XkbKeycodeToKeysym, void *, unsigned char, unsigned, unsigned);
FN(int, XkbSetDetectableAutoRepeat, void *, int, int *);
FN(int, XkbGetState, void *, unsigned, KeyState *);
FN(int, XDisplayKeycodes, void *, int *, int *);
FN(unsigned long *, XGetKeyboardMapping, void *, unsigned char, int, int *);
FN(int, XChangeKeyboardMapping, void *, int, int, unsigned long *, int);
FN(int, XFree, void *);
FN(int, XQueryKeymap, void *, char *);
FN(int, XGetInputFocus, void *, unsigned long *, int *);
FN(int, XQueryPointer, void *, unsigned long, unsigned long *, unsigned long *, int *, int *, int *, int *, unsigned *);
FN(int, XTestFakeKeyEvent, void *, unsigned, int, unsigned long);

static void *x;
static struct { unsigned code, mods; bool down; } hot[2];  // by KEYS_
static bool x_failed, moved;
static unsigned long focus;
static int spare;  // a key without a meaning, which we lend to characters that have no key

static int x_error(void *d, void *e) { (void)d, (void)e; x_failed = true; return 0; }

static bool open_x(void) {
    void *lib = dlopen("libX11.so.6", RTLD_NOW), *test = dlopen("libXtst.so.6", RTLD_NOW);
    if (!lib || !test || !getenv("DISPLAY")) return false;
    if (!(GET(lib, XOpenDisplay) && GET(lib, XCloseDisplay) && GET(lib, XConnectionNumber) && GET(lib, XPending) && GET(lib, XNextEvent)
          && GET(lib, XSync) && GET(lib, XSetErrorHandler) && GET(lib, XDefaultRootWindow) && GET(lib, XGrabKey) && GET(lib, XUngrabKey) && GET(lib, XKeysymToKeycode)
          && GET(lib, XkbKeycodeToKeysym) && GET(lib, XkbSetDetectableAutoRepeat) && GET(lib, XkbGetState) && GET(lib, XDisplayKeycodes)
          && GET(lib, XGetKeyboardMapping) && GET(lib, XChangeKeyboardMapping) && GET(lib, XFree) && GET(lib, XQueryKeymap)
          && GET(lib, XGetInputFocus) && GET(lib, XQueryPointer) && GET(test, XTestFakeKeyEvent))) return false;
    if (!(x = XOpenDisplay(NULL))) return false;
    XSetErrorHandler(x_error);
    int low, high, per;
    XDisplayKeycodes(x, &low, &high);
    unsigned long *map = XGetKeyboardMapping(x, low, high - low + 1, &per);
    for (int k = high; k >= low && !spare; k--) {
        bool empty = true;
        for (int i = 0; i < per; i++) empty &= !map[(k - low) * per + i];
        if (empty) spare = k;
    }
    XFree(map);
    return true;
}

static bool grab(uint32_t which, uint32_t mods, uint32_t key) {
    // Shift, Control, Mod1 (Alt) and Mod4 (Super), as X11 numbers them.
    hot[which].mods = (mods & MOD_SHIFT_ ? 1 : 0) | (mods & MOD_CTRL_ ? 4 : 0) | (mods & MOD_ALT_ ? 8 : 0) | (mods & MOD_SUPER_ ? 64 : 0);
    hot[which].code = !key ? 0 : XKeysymToKeycode(x, key > 256 ? 0xffbd + key - 256 : key >= 'A' && key <= 'Z' ? key + 32 : key);
    XkbSetDetectableAutoRepeat(x, 1, NULL);
    XUngrabKey(x, 0, 1 << 15, XDefaultRootWindow(x));  // any key, with anything held
    bool ok = true;
    for (uint32_t w = 0; w < 2; w++) {
        hot[w].down = false;
        x_failed = false;
        // Caps Lock (2) and Num Lock (16) must not matter.
        for (int i = 0; i < 4 && hot[w].code; i++) XGrabKey(x, hot[w].code, hot[w].mods | (i & 1 ? 2 : 0) | (i & 2 ? 16 : 0), XDefaultRootWindow(x), 0, 1, 1);
        XSync(x, 0);
        if (w == which) ok = !key || (hot[w].code && !x_failed);
    }
    return ok;
}

static bool is_mod(int code) {
    unsigned long s = XkbKeycodeToKeysym(x, code, 0, 0);
    return (s >= 0xffe1 && s <= 0xffee) || s == 0xfe03 || s == 0xff7f;
}
static bool x_held(void) {
    char keys[32];
    XQueryKeymap(x, keys);
    for (int k = 8; k < 256; k++)
        if (keys[k / 8] >> k % 8 & 1) {
            unsigned long s = XkbKeycodeToKeysym(x, k, 0, 0);
            if ((s >= 0xffe1 && s <= 0xffe4) || (s >= 0xffe7 && s <= 0xffee) || s == 0xfe03) return true;
        }
    return false;
}
// Looks at the keyboard, the mouse and the active window. X11 has no simpler way to learn that someone else did something.
static void x_watch(void) {
    char keys[32];
    XQueryKeymap(x, keys);
    for (int k = 8; k < 256; k++)
        if (keys[k / 8] >> k % 8 & 1 && k != (int)hot[0].code && k != (int)hot[1].code && !is_mod(k)) moved = true;
    unsigned long root, child, now;
    int a, b;
    unsigned mask = 0;
    XQueryPointer(x, XDefaultRootWindow(x), &root, &child, &a, &b, &a, &b, &mask);
    if (mask & 0x1f00) moved = true;
    XGetInputFocus(x, &now, &a);
    if (now != focus) moved = true;
    focus = now;
}
// Waits until those keys are up. After five seconds it lets go of them itself.
static void x_settle(void) {
    for (int i = 0; x_held(); i++, nap(10000)) {
        if (i < 500) continue;
        char keys[32];
        XQueryKeymap(x, keys);
        for (int k = 8; k < 256; k++) if (keys[k / 8] >> k % 8 & 1) XTestFakeKeyEvent(x, k, 0, 0);
        XSync(x, 0);
        return;
    }
}
static void x_key(int code, bool shift, int shift_code) {
    if (shift) XTestFakeKeyEvent(x, shift_code, 1, 0);
    XTestFakeKeyEvent(x, code, 1, 0);
    XTestFakeKeyEvent(x, code, 0, 0);
    if (shift) XTestFakeKeyEvent(x, shift_code, 0, 0);
}
static void x_type(const uint8_t *text, size_t size) {
    KeyState s = {0};
    XkbGetState(x, 0x100, &s);
    int shift = XKeysymToKeycode(x, 0xffe1), low, high;
    bool caps = s.locked_mods & 2, lent = false;
    XDisplayKeycodes(x, &low, &high);
    uint32_t c;
    for (size_t at = 0; (c = next_char(text, size, &at));) {
        unsigned long want = keysym(c);
        int found = 0, level = 0;
        bool letter = (c | 32) >= 'a' && (c | 32) <= 'z';
        for (int k = low; k <= high && !found && !(caps && letter); k++)
            for (int l = 0; l < 2 && !found; l++)
                if (k != spare && XkbKeycodeToKeysym(x, k, s.group, l) == want) found = k, level = l;
        if (found) { x_key(found, level, shift); continue; }
        if (!spare) continue;
        // Programs read the new meaning when they get to the key, so give them time before and after.
        XSync(x, 0);
        nap(lent ? 12000 : 2000);
        XChangeKeyboardMapping(x, spare, 2, (unsigned long[]){want, want}, 1);
        XSync(x, 0);
        nap(12000);
        x_key(spare, false, 0);
        XSync(x, 0);
        lent = true;
    }
    XSync(x, 0);
    if (lent) {
        nap(30000);
        XChangeKeyboardMapping(x, spare, 2, (unsigned long[]){0, 0}, 1);
        XSync(x, 0);
    }
}
static void read_x(void) {
    while (XPending(x)) {
        Event e;
        XNextEvent(x, &e);
        // The same key can be in both, with other keys held. Caps Lock and Num Lock don't count.
        for (int w = 0; w < 2; w++) {
            if (e.type == 2 && e.key.code == hot[w].code && (e.key.state & 0x4d) == hot[w].mods && !hot[w].down) hot[w].down = true, push(w == KEYS_TALK ? EV_TALK : EV_TOGGLE);
            if (e.type == 3 && e.key.code == hot[w].code && hot[w].down) {
                hot[w].down = false;
                if (w == KEYS_TALK) push(EV_HUSH);
            }
        }
    }
}

// ---- Wayland: a keyboard of our own (virtual-keyboard-unstable-v1), on Sway, Hyprland, KDE and others. Not on GNOME. ----

typedef struct { const char *name, *signature; const void *const *types; } WlMessage;
typedef struct { const char *name; int version, method_count; const WlMessage *methods; int event_count; const WlMessage *events; } WlInterface;
FN(void *, wl_display_connect, const char *);
FN(int, wl_display_roundtrip, void *);
FN(int, wl_display_get_fd, void *);
FN(int, wl_display_dispatch, void *);
FN(int, wl_display_dispatch_pending, void *);
FN(int, wl_display_flush, void *);
FN(void *, wl_proxy_marshal_flags, void *, uint32_t, const WlInterface *, uint32_t, uint32_t, ...);
FN(int, wl_proxy_add_listener, void *, void (**)(void), void *);
static const WlInterface *wl_registry_interface, *wl_seat_interface;

static const WlMessage board_calls[] = {{"keymap", "uhu", (const void *[3]){}}, {"key", "uuu", (const void *[3]){}}, {"modifiers", "uuuu", (const void *[4]){}}, {"destroy", "", (const void *[1]){}}};
static const WlInterface board_interface = {"zwp_virtual_keyboard_v1", 1, 4, board_calls, 0, NULL};
static const void *maker_types[2];
static const WlMessage maker_calls[] = {{"create_virtual_keyboard", "on", maker_types}};
static const WlInterface maker_interface = {"zwp_virtual_keyboard_manager_v1", 1, 1, maker_calls, 0, NULL};
static void *wl, *seat, *maker, *board;

static void on_global(void *data, void *registry, uint32_t name, const char *kind, uint32_t version) {
    (void)data, (void)version;
    const WlInterface *want = !strcmp(kind, "wl_seat") && !seat ? wl_seat_interface : !strcmp(kind, maker_interface.name) ? &maker_interface : NULL;
    if (!want) return;
    void *it = wl_proxy_marshal_flags(registry, 0, want, 1, 0, name, want->name, 1u, NULL);
    if (want == wl_seat_interface) seat = it; else maker = it;
}
static void on_global_gone(void *data, void *registry, uint32_t name) { (void)data, (void)registry, (void)name; }

static bool open_wayland(void) {
    void *lib = getenv("WAYLAND_DISPLAY") ? dlopen("libwayland-client.so.0", RTLD_NOW) : NULL;
    if (!lib) return false;
    wl_registry_interface = dlsym(lib, "wl_registry_interface");
    wl_seat_interface = dlsym(lib, "wl_seat_interface");
    if (!(wl_registry_interface && wl_seat_interface && GET(lib, wl_display_connect) && GET(lib, wl_display_roundtrip) && GET(lib, wl_display_get_fd)
          && GET(lib, wl_display_dispatch) && GET(lib, wl_display_dispatch_pending) && GET(lib, wl_display_flush)
          && GET(lib, wl_proxy_marshal_flags) && GET(lib, wl_proxy_add_listener))) return false;
    maker_types[0] = wl_seat_interface;
    maker_types[1] = &board_interface;
    if (!(wl = wl_display_connect(NULL))) return false;
    void *registry = wl_proxy_marshal_flags(wl, 1, wl_registry_interface, 1, 0, NULL);
    static void (*listener[2])(void);
    listener[0] = (void (*)(void))on_global;
    listener[1] = (void (*)(void))on_global_gone;
    wl_proxy_add_listener(registry, listener, NULL);
    wl_display_roundtrip(wl);
    // The compositor may also refuse the keyboard itself, which ends the connection.
    if (seat && maker) board = wl_proxy_marshal_flags(maker, 0, &board_interface, 1, 0, seat, NULL);
    if (wl_display_roundtrip(wl) < 0) wl = board = NULL;
    return board;
}

// Keys that carry characters on a real keyboard, as Linux numbers them. Some programs look at the number too, so Escape,
// Enter and the like must not be among them.
static const uint8_t PLAIN[] = {2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 30, 31, 32, 33, 34,
                                35, 36, 37, 38, 39, 40, 41, 43, 44, 45, 46, 47, 48, 49, 50, 51, 52, 53};
enum { BACKSPACE = 14 };

static void wl_tap(uint32_t code) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    uint32_t ms = t.tv_sec * 1000 + t.tv_nsec / 1000000;
    wl_proxy_marshal_flags(board, 1, NULL, 1, 0, ms, code, 1u);
    wl_proxy_marshal_flags(board, 1, NULL, 1, 0, ms, code, 0u);
}
// Gives our keyboard a layout with exactly these characters.
static void wl_layout(const uint32_t *chars, int count) {
    char *text;
    size_t size;
    FILE *f = open_memstream(&text, &size);
    fprintf(f, "xkb_keymap { xkb_keycodes \"k\" { minimum = 8; maximum = 255; <BKSP> = %d;", BACKSPACE + 8);
    for (int i = 0; i < count; i++) fprintf(f, " <K%d> = %d;", i, PLAIN[i] + 8);
    fprintf(f, " }; xkb_types \"t\" { include \"complete\" }; xkb_compatibility \"c\" { include \"complete\" }; xkb_symbols \"s\" { key <BKSP> { [ BackSpace ] };");
    for (int i = 0; i < count; i++) fprintf(f, " key <K%d> { [ U%04X ] };", i, chars[i]);
    fprintf(f, " }; };");
    fclose(f);
    int fd = memfd_create("spike-keys", MFD_CLOEXEC);
    if (write(fd, text, size + 1) == (ssize_t)size + 1) wl_proxy_marshal_flags(board, 0, NULL, 1, 0, 1u, fd, (uint32_t)size + 1);
    wl_proxy_marshal_flags(board, 2, NULL, 1, 0, 0u, 0u, 0u, 0u);
    wl_display_roundtrip(wl);
    close(fd);
    free(text);
}
static void wl_type(const uint8_t *text, size_t size) {
    for (size_t at = 0; at < size;) {
        // As many characters as fit on one keyboard, then the next lot.
        uint32_t chars[sizeof PLAIN], c;
        int count = 0;
        size_t end = at;
        for (size_t next = at; (c = next_char(text, size, &next)); end = next) {
            int i = 0;
            while (i < count && chars[i] != c) i++;
            if (i == (int)sizeof PLAIN) break;
            if (i == count) chars[count++] = c;
        }
        if (end == at) return;
        wl_layout(chars, count);
        while (at < end) {
            c = next_char(text, size, &at);
            for (int i = 0; i < count; i++) if (chars[i] == c) wl_tap(PLAIN[i]);
        }
        wl_display_roundtrip(wl);
    }
}

bool spike_moved(void) {
    if (board || !x) return true;
    x_watch();
    bool was = moved;
    moved = false;
    return was;
}
void spike_type(const uint8_t *text, size_t size) {
    if (board) wl_type(text, size);
    else if (x) x_settle(), x_type(text, size);
}
void spike_erase(uint32_t count) {
    if (board) {
        wl_layout(NULL, 0);
        while (count--) wl_tap(BACKSPACE);
        wl_display_roundtrip(wl);
    } else if (x) {
        x_settle();
        int code = XKeysymToKeycode(x, 0xff08);
        while (count--) x_key(code, false, 0);
        XSync(x, 0);
    }
}

// ---- Microphone ----

FN(int, snd_pcm_open, void **, const char *, int, int);
FN(int, snd_pcm_set_params, void *, int, int, unsigned, unsigned, int, unsigned);
FN(long, snd_pcm_readi, void *, void *, unsigned long);
FN(int, snd_pcm_recover, void *, int, int);
FN(int, snd_pcm_close, void *);
FN(int, snd_lib_error_set_handler, void (*)(const char *, int, const char *, int, const char *, ...));

enum { PIECE = 640, ROOM = 16000 * 30 };
static float sound[ROOM];
static size_t sound_in, sound_out;
static pthread_mutex_t sound_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_t mic_thread;
static void *mic;
static _Atomic bool mic_on, mic_lost;
static int bell = -1;  // rings when there is sound

static void quiet(const char *f, int l, const char *fn, int e, const char *fmt, ...) { (void)f, (void)l, (void)fn, (void)e, (void)fmt; }
static void *mic_loop(void *none) {
    int16_t piece[PIECE];
    while (mic_on) {
        long n = snd_pcm_readi(mic, piece, PIECE);
        if (n < 0 && snd_pcm_recover(mic, n, 1) < 0) { mic_lost = true; n = 0; }
        pthread_mutex_lock(&sound_lock);
        for (long i = 0; i < n && sound_in - sound_out < ROOM; i++) sound[sound_in++ % ROOM] = piece[i] / 32768.f;
        pthread_mutex_unlock(&sound_lock);
        eventfd_write(bell, 1);
        if (mic_lost) break;
    }
    return none;
}
bool spike_listen(bool on) {
    if (!on) {
        if (listening) {
            mic_on = false;
            pthread_join(mic_thread, NULL);
            snd_pcm_close(mic);
        }
        listening = false;
        return true;
    }
    if (listening) return true;
    static void *lib;
    if (!lib && !((lib = dlopen("libasound.so.2", RTLD_NOW)) && GET(lib, snd_pcm_open) && GET(lib, snd_pcm_set_params) && GET(lib, snd_pcm_readi)
                  && GET(lib, snd_pcm_recover) && GET(lib, snd_pcm_close))) return false;
    if (GET(lib, snd_lib_error_set_handler)) snd_lib_error_set_handler(quiet);
    if (snd_pcm_open(&mic, "default", 1, 0) < 0) return false;
    // 16-bit samples, one channel, 16 kHz (converted if needed), a tenth of a second of delay at most.
    if (snd_pcm_set_params(mic, 2, 3, 1, 16000, 1, 100000) < 0) { snd_pcm_close(mic); return false; }
    sound_in = sound_out = 0;
    mic_lost = false;
    mic_on = true;
    listening = pthread_create(&mic_thread, NULL, mic_loop, NULL) == 0;
    if (listening && x && !board) { spike_moved(); moved = false; }
    return listening;
}
size_t spike_hear(float *out, size_t size) {
    size_t n = 0;
    pthread_mutex_lock(&sound_lock);
    while (n < size && sound_out < sound_in) out[n++] = sound[sound_out++ % ROOM];
    pthread_mutex_unlock(&sound_lock);
    return n;
}

// ---- The icon: a StatusNotifierItem, which KDE, Waybar, and GNOME with the AppIndicator extension show ----

typedef struct { _Alignas(8) char room[128]; } Iter;
FN(void *, dbus_bus_get_private, int, void *);
FN(const char *, dbus_bus_get_unique_name, void *);
FN(void, dbus_bus_add_match, void *, const char *, void *);
FN(void, dbus_connection_set_exit_on_disconnect, void *, unsigned);
FN(unsigned, dbus_connection_get_unix_fd, void *, int *);
FN(unsigned, dbus_connection_read_write, void *, int);
FN(void *, dbus_connection_pop_message, void *);
FN(unsigned, dbus_connection_send, void *, void *, uint32_t *);
FN(void, dbus_connection_flush, void *);
FN(void *, dbus_message_new_method_call, const char *, const char *, const char *, const char *);
FN(void *, dbus_message_new_method_return, void *);
FN(void *, dbus_message_new_error, void *, const char *, const char *);
FN(void *, dbus_message_new_signal, const char *, const char *, const char *);
FN(void, dbus_message_unref, void *);
FN(int, dbus_message_get_type, void *);
FN(const char *, dbus_message_get_member, void *);
FN(const char *, dbus_message_get_interface, void *);
FN(unsigned, dbus_message_get_args, void *, void *, int, ...);
FN(void, dbus_message_iter_init_append, void *, Iter *);
FN(unsigned, dbus_message_iter_append_basic, Iter *, int, const void *);
FN(unsigned, dbus_message_iter_append_fixed_array, Iter *, int, const void *, int);
FN(unsigned, dbus_message_iter_open_container, Iter *, int, const char *, Iter *);
FN(unsigned, dbus_message_iter_close_container, Iter *, Iter *);

#define ITEM "org.kde.StatusNotifierItem"
#define ITEM_AT "/StatusNotifierItem"
#define WATCHER "org.kde.StatusNotifierWatcher"
static void *bus;
static uint8_t icon[128 * 128 * 4];
static int icon_side;
static char tip[256] = "Spike";

static void add_str(Iter *to, int type, const char *s) { dbus_message_iter_append_basic(to, type, &s); }
static void add_pictures(Iter *to, bool any) {
    Iter all, one, bytes;
    dbus_message_iter_open_container(to, 'a', "(iiay)", &all);
    if (any && icon_side) {
        const uint8_t *p = icon;
        dbus_message_iter_open_container(&all, 'r', NULL, &one);
        dbus_message_iter_append_basic(&one, 'i', &icon_side);
        dbus_message_iter_append_basic(&one, 'i', &icon_side);
        dbus_message_iter_open_container(&one, 'a', "y", &bytes);
        dbus_message_iter_append_fixed_array(&bytes, 'y', &p, icon_side * icon_side * 4);
        dbus_message_iter_close_container(&one, &bytes);
        dbus_message_iter_close_container(&all, &one);
    }
    dbus_message_iter_close_container(to, &all);
}
static const char *const TRAITS[] = {"Category", "Id", "Title", "Status", "IconName", "IconPixmap", "ToolTip", "ItemIsMenu", "Menu"};
static bool add_trait(Iter *to, const char *name) {
    Iter v, t;
    const char *text = !strcmp(name, "Category") ? "ApplicationStatus" : !strcmp(name, "Id") ? "spike" : !strcmp(name, "Title") ? "Spike"
                     : !strcmp(name, "Status") ? "Active" : !strcmp(name, "IconName") ? "" : NULL;
    if (text) {
        dbus_message_iter_open_container(to, 'v', "s", &v);
        add_str(&v, 's', text);
    } else if (!strcmp(name, "IconPixmap")) {
        dbus_message_iter_open_container(to, 'v', "a(iiay)", &v);
        add_pictures(&v, true);
    } else if (!strcmp(name, "ToolTip")) {
        dbus_message_iter_open_container(to, 'v', "(sa(iiay)ss)", &v);
        dbus_message_iter_open_container(&v, 'r', NULL, &t);
        add_str(&t, 's', "");
        add_pictures(&t, false);
        add_str(&t, 's', tip);
        add_str(&t, 's', "");
        dbus_message_iter_close_container(&v, &t);
    } else if (!strcmp(name, "ItemIsMenu")) {
        unsigned no = 0;
        dbus_message_iter_open_container(to, 'v', "b", &v);
        dbus_message_iter_append_basic(&v, 'b', &no);
    } else if (!strcmp(name, "Menu")) {
        dbus_message_iter_open_container(to, 'v', "o", &v);
        add_str(&v, 'o', "/NO_DBUSMENU");
    } else return false;
    return dbus_message_iter_close_container(to, &v);
}
static void post(void *message) {
    dbus_connection_send(bus, message, NULL);
    dbus_message_unref(message);
}
static void register_icon(void) {
    void *m = dbus_message_new_method_call(WATCHER, "/StatusNotifierWatcher", WATCHER, "RegisterStatusNotifierItem");
    Iter it;
    dbus_message_iter_init_append(m, &it);
    add_str(&it, 's', dbus_bus_get_unique_name(bus));
    post(m);
}
static bool open_bus(void) {
    void *lib = dlopen("libdbus-1.so.3", RTLD_NOW);
    if (!lib || !(GET(lib, dbus_bus_get_private) && GET(lib, dbus_bus_get_unique_name) && GET(lib, dbus_bus_add_match)
                  && GET(lib, dbus_connection_set_exit_on_disconnect) && GET(lib, dbus_connection_get_unix_fd) && GET(lib, dbus_connection_read_write)
                  && GET(lib, dbus_connection_pop_message) && GET(lib, dbus_connection_send) && GET(lib, dbus_connection_flush)
                  && GET(lib, dbus_message_new_method_call) && GET(lib, dbus_message_new_method_return) && GET(lib, dbus_message_new_error)
                  && GET(lib, dbus_message_new_signal) && GET(lib, dbus_message_unref) && GET(lib, dbus_message_get_type)
                  && GET(lib, dbus_message_get_member) && GET(lib, dbus_message_get_interface) && GET(lib, dbus_message_get_args)
                  && GET(lib, dbus_message_iter_init_append) && GET(lib, dbus_message_iter_append_basic)
                  && GET(lib, dbus_message_iter_append_fixed_array) && GET(lib, dbus_message_iter_open_container)
                  && GET(lib, dbus_message_iter_close_container))) return false;
    if (!(bus = dbus_bus_get_private(0, NULL))) return false;
    dbus_connection_set_exit_on_disconnect(bus, 0);
    // The panel may start after us, or start again.
    dbus_bus_add_match(bus, "type='signal',interface='org.freedesktop.DBus',member='NameOwnerChanged',arg0='" WATCHER "'", NULL);
    register_icon();
    dbus_connection_flush(bus);
    return true;
}
static void answer(void *m) {
    const char *call = dbus_message_get_member(m), *on = dbus_message_get_interface(m), *who = "", *name = "", *old = "", *new = "";
    int type = dbus_message_get_type(m);
    if (type == 4 && !strcmp(call, "NameOwnerChanged")) {
        if (dbus_message_get_args(m, NULL, 's', &name, 's', &old, 's', &new, 0) && *new) register_icon();
        return;
    }
    if (type != 1) return;
    Iter it, all, entry;
    void *r = dbus_message_new_method_return(m);
    if (!strcmp(call, "Activate")) push(EV_TOGGLE);
    else if (!strcmp(call, "SecondaryActivate") || !strcmp(call, "ContextMenu")) push(EV_NEXT);
    else if (!strcmp(call, "Scroll")) {}
    else if (on && !strcmp(on, "org.freedesktop.DBus.Properties") && !strcmp(call, "GetAll")) {
        dbus_message_iter_init_append(r, &it);
        dbus_message_iter_open_container(&it, 'a', "{sv}", &all);
        for (size_t i = 0; i < sizeof TRAITS / sizeof *TRAITS; i++) {
            dbus_message_iter_open_container(&all, 'e', NULL, &entry);
            add_str(&entry, 's', TRAITS[i]);
            add_trait(&entry, TRAITS[i]);
            dbus_message_iter_close_container(&all, &entry);
        }
        dbus_message_iter_close_container(&it, &all);
    } else {
        bool known = !strcmp(call, "Get") && dbus_message_get_args(m, NULL, 's', &who, 's', &name, 0);
        if (known) {
            dbus_message_iter_init_append(r, &it);
            known = add_trait(&it, name);
        }
        if (!known) {
            dbus_message_unref(r);
            r = dbus_message_new_error(m, "org.freedesktop.DBus.Error.UnknownMethod", "Spike has no such thing.");
        }
    }
    post(r);
}
static void read_bus(void) {
    if (!dbus_connection_read_write(bus, 0)) { bus = NULL; return; }
    for (void *m; (m = dbus_connection_pop_message(bus)); dbus_message_unref(m)) answer(m);
    dbus_connection_flush(bus);
}
uint32_t spike_side(void) { return 48; }
void spike_show(const uint8_t *pixels, size_t size, uint32_t side, const uint8_t *text, size_t text_size) {
    if (!bus || size > sizeof icon) return;
    // D-Bus wants alpha first.
    for (size_t i = 0; i + 4 <= size; i += 4) icon[i] = pixels[i + 3], icon[i + 1] = pixels[i], icon[i + 2] = pixels[i + 1], icon[i + 3] = pixels[i + 2];
    icon_side = side;
    post(dbus_message_new_signal(ITEM_AT, ITEM, "NewIcon"));
    if (text_size >= sizeof tip) text_size = sizeof tip - 1;
    if (strlen(tip) != text_size || memcmp(tip, text, text_size)) {
        memcpy(tip, text, text_size);
        tip[text_size] = 0;
        post(dbus_message_new_signal(ITEM_AT, ITEM, "NewToolTip"));
    }
    dbus_connection_flush(bus);
}
// Clicking the icon with another button goes to the next language, so there is no menu here.
void spike_menu(const uint8_t *names, size_t size, uint32_t on) { (void)names, (void)size, (void)on; }

// ---- Everything together ----

bool spike_hotkey(uint32_t which, uint32_t mods, uint32_t key) { return !x || getenv("WAYLAND_DISPLAY") || grab(which, mods, key); }
bool spike_open(void) {
    if (!open_door()) return false;
    setsockopt(door, SOL_SOCKET, SO_PASSCRED, &(int){1}, sizeof(int));
    bell = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    bool wayland = getenv("WAYLAND_DISPLAY");
    open_wayland();
    open_x();
    if (wayland) complain("Wayland gives programs no hotkeys. In your desktop's settings, let a key run: spike toggle");
    if (wayland && !board) complain(x ? "This desktop only lets Spike type into X11 programs." : "This desktop doesn't let programs type.");
    if (!wayland && !x) complain("There is no desktop to type into.");
    open_bus();
    return true;
}
void spike_close(void) {
    spike_listen(false);
    if (x) XCloseDisplay(x);
}
uint32_t spike_wait(int32_t ms) {
    if (x) read_x();
    if (bus) read_bus();
    if (listening && x && !board) x_watch();
    if (listening && mic_lost) { mic_lost = false; push(EV_TOGGLE); }
    if (first_event == last_event) {
        int bus_fd = -1;
        if (bus) dbus_connection_get_unix_fd(bus, &bus_fd);
        if (wl) wl_display_dispatch_pending(wl), wl_display_flush(wl);
        struct pollfd on[] = {{door, POLLIN}, {bell, POLLIN}, {x ? XConnectionNumber(x) : -1, POLLIN}, {bus_fd, POLLIN}, {wl ? wl_display_get_fd(wl) : -1, POLLIN}};
        poll(on, 5, ms);
        eventfd_t rings;
        eventfd_read(bell, &rings);
        read_door();
        if (on[4].revents && wl_display_dispatch(wl) < 0) wl = board = NULL;
        if (x) read_x();
        if (bus) read_bus();
    }
    return first_event == last_event ? EV_NONE : events[first_event++ % 32];
}

// The C library keeps freed memory for later, dozens of megabytes of it after a speech model.
void spike_give_back(void) { malloc_trim(0); }

// ---- Installing: only Windows needs it ----

bool spike_ask(const uint8_t *text, size_t size) { (void)text, (void)size; return false; }
void spike_tell(const uint8_t *text, size_t size) { (void)text, (void)size; }
void spike_make_way(void) {}
bool spike_install(const uint8_t *dir, size_t size) { (void)dir, (void)size; return false; }
bool spike_uninstall(const uint8_t *dir, size_t size) { (void)dir, (void)size; return false; }
