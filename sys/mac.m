// macOS: a Carbon hotkey, Quartz events for typing, an audio queue for sound and a menu bar item. Everything but the sound
// happens on the main thread, inside spike_wait.
#include "spike.h"
#import <AppKit/AppKit.h>
#import <ApplicationServices/ApplicationServices.h>
#import <AudioToolbox/AudioToolbox.h>
#import <AVFoundation/AVFoundation.h>
#import <Carbon/Carbon.h>
#include <malloc/malloc.h>
#include <os/lock.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

static uint32_t events[32];
static unsigned first_event, last_event;
static NSStatusItem *item;
static NSArray<NSString *> *languages;
static uint32_t language;
static NSTimeInterval hot_at;  // when the hotkey was last pressed, in seconds since the Mac started
static bool talking;  // the keys for that are held

static void push(uint32_t e) { if (last_event - first_event < 32) events[last_event++ % 32] = e; }
// Ends the wait for an event.
static void ring(void) {
    dispatch_async(dispatch_get_main_queue(), ^{
        [NSApp postEvent:[NSEvent otherEventWithType:NSEventTypeApplicationDefined location:NSZeroPoint modifierFlags:0 timestamp:0 windowNumber:0
                                             context:nil subtype:0 data1:0 data2:0] atStart:NO];
    });
}

// ---- One Spike at a time, and `spike toggle` ----

static struct sockaddr_un door_name(void) {
    struct sockaddr_un a = {.sun_family = AF_UNIX};
    // The folder is this user's own.
    snprintf(a.sun_path, sizeof a.sun_path, "%s/spike.sock", NSTemporaryDirectory().fileSystemRepresentation);
    return a;
}
bool spike_poke(uint32_t event) {
    struct sockaddr_un a = door_name();
    int s = socket(AF_UNIX, SOCK_DGRAM, 0);
    bool sent = sendto(s, &event, sizeof event, 0, (void *)&a, sizeof a) == sizeof event;
    close(s);
    return sent;
}
static bool open_door(void) {
    if (spike_poke(EV_NONE)) return false;
    struct sockaddr_un a = door_name();
    unlink(a.sun_path);
    int door = socket(AF_UNIX, SOCK_DGRAM, 0);
    if (bind(door, (void *)&a, sizeof a)) return false;
    static dispatch_source_t source;
    source = dispatch_source_create(DISPATCH_SOURCE_TYPE_READ, door, 0, dispatch_get_main_queue());
    dispatch_source_set_event_handler(source, ^{
        uint32_t e;
        if (recv(door, &e, sizeof e, 0) == sizeof e && e) { push(e); ring(); }
    });
    dispatch_resume(source);
    return true;
}

// ---- The icon ----

@interface SpikeItem : NSObject
@end
@implementation SpikeItem
- (void)click:(id)sender {
    NSEvent *e = NSApp.currentEvent;
    if (e.type != NSEventTypeRightMouseUp && !(e.modifierFlags & NSEventModifierFlagControl)) { push(EV_TOGGLE); return; }
    NSMenu *menu = [NSMenu new];
    for (NSUInteger i = 0; i < languages.count; i++) {
        NSString *name = [NSLocale.currentLocale localizedStringForLocaleIdentifier:languages[i]] ?: languages[i];
        NSMenuItem *m = [menu addItemWithTitle:name action:@selector(pick:) keyEquivalent:@""];
        m.target = self;
        m.tag = EV_LANGUAGE + (NSInteger)i;
        m.state = i == language ? NSControlStateValueOn : NSControlStateValueOff;
    }
    [menu addItem:NSMenuItem.separatorItem];
    [menu addItemWithTitle:@"Settings" action:@selector(settings:) keyEquivalent:@""].target = self;
    NSMenuItem *quit = [menu addItemWithTitle:@"Quit Spike" action:@selector(pick:) keyEquivalent:@""];
    quit.target = self;
    quit.tag = EV_QUIT;
    [menu popUpMenuPositioningItem:nil atLocation:NSMakePoint(0, item.button.bounds.size.height + 4) inView:item.button];
}
- (void)pick:(NSMenuItem *)m { push((uint32_t)m.tag); }
- (void)settings:(id)sender {
    [NSTask launchedTaskWithExecutableURL:NSBundle.mainBundle.executableURL arguments:@[@"settings"] error:nil terminationHandler:nil];
}
@end

uint32_t spike_side(void) { return 36; }
void spike_show(const uint8_t *pixels, size_t size, uint32_t side, const uint8_t *tip, size_t tip_size) {
    NSBitmapImageRep *rep = [[NSBitmapImageRep alloc] initWithBitmapDataPlanes:NULL pixelsWide:side pixelsHigh:side bitsPerSample:8 samplesPerPixel:4
        hasAlpha:YES isPlanar:NO colorSpaceName:NSDeviceRGBColorSpace bitmapFormat:NSBitmapFormatAlphaNonpremultiplied bytesPerRow:side * 4 bitsPerPixel:32];
    memcpy(rep.bitmapData, pixels, size);
    NSImage *image = [[NSImage alloc] initWithSize:NSMakeSize(18, 18)];
    [image addRepresentation:rep];
    item.button.image = image;
    item.button.toolTip = [[NSString alloc] initWithBytes:tip length:tip_size encoding:NSUTF8StringEncoding];
}
void spike_menu(const uint8_t *names, size_t size, uint32_t on) {
    languages = [[[NSString alloc] initWithBytes:names length:size encoding:NSUTF8StringEncoding] componentsSeparatedByString:@"\n"];
    language = on;
}

// ---- Hotkey ----

static OSStatus on_hotkey(EventHandlerCallRef next, EventRef e, void *none) {
    hot_at = NSProcessInfo.processInfo.systemUptime;
    EventHotKeyID id = {0};
    GetEventParameter(e, kEventParamDirectObject, typeEventHotKeyID, NULL, sizeof id, NULL, &id);
    bool pressed = GetEventKind(e) == kEventHotKeyPressed;
    if (id.id == KEYS_TALK) {
        talking = pressed;
        push(pressed ? EV_TALK : EV_HUSH);
    } else if (pressed) push(EV_TOGGLE);
    ring();
    return noErr;
}
static int key_code(uint32_t key) {
    static const uint8_t LETTERS[] = {kVK_ANSI_A, kVK_ANSI_B, kVK_ANSI_C, kVK_ANSI_D, kVK_ANSI_E, kVK_ANSI_F, kVK_ANSI_G, kVK_ANSI_H, kVK_ANSI_I,
        kVK_ANSI_J, kVK_ANSI_K, kVK_ANSI_L, kVK_ANSI_M, kVK_ANSI_N, kVK_ANSI_O, kVK_ANSI_P, kVK_ANSI_Q, kVK_ANSI_R, kVK_ANSI_S, kVK_ANSI_T,
        kVK_ANSI_U, kVK_ANSI_V, kVK_ANSI_W, kVK_ANSI_X, kVK_ANSI_Y, kVK_ANSI_Z};
    static const uint8_t DIGITS[] = {kVK_ANSI_0, kVK_ANSI_1, kVK_ANSI_2, kVK_ANSI_3, kVK_ANSI_4, kVK_ANSI_5, kVK_ANSI_6, kVK_ANSI_7, kVK_ANSI_8, kVK_ANSI_9};
    static const uint8_t F[] = {kVK_F1, kVK_F2, kVK_F3, kVK_F4, kVK_F5, kVK_F6, kVK_F7, kVK_F8, kVK_F9, kVK_F10, kVK_F11, kVK_F12};
    return key > 256 ? F[key - 257] : key >= 'A' ? LETTERS[key - 'A'] : key >= '0' ? DIGITS[key - '0'] : kVK_Space;
}

static char trouble[512];
size_t spike_trouble(uint8_t *out, size_t size) {
    size_t n = MIN(strlen(trouble), size);
    memcpy(out, trouble, n);
    return n;
}
bool spike_hotkey(uint32_t which, uint32_t mods, uint32_t key) {
    static EventHotKeyRef hot[2];
    if (hot[which]) UnregisterEventHotKey(hot[which]);
    hot[which] = NULL;
    if (which == KEYS_TALK) talking = false;
    if (!key) return true;
    UInt32 m = (mods & MOD_CTRL_ ? controlKey : 0) | (mods & MOD_ALT_ ? optionKey : 0) | (mods & MOD_SHIFT_ ? shiftKey : 0) | (mods & MOD_SUPER_ ? cmdKey : 0);
    return RegisterEventHotKey(key_code(key), m, (EventHotKeyID){'spik', which}, GetApplicationEventTarget(), 0, &hot[which]) == noErr;
}
bool spike_open(void) {
    [NSApplication sharedApplication];
    if (!open_door()) return false;
    // No icon in the Dock.
    NSApp.activationPolicy = NSApplicationActivationPolicyAccessory;
    [NSApp finishLaunching];
    static SpikeItem *target;
    target = [SpikeItem new];
    item = [NSStatusBar.systemStatusBar statusItemWithLength:NSSquareStatusItemLength];
    item.button.target = target;
    item.button.action = @selector(click:);
    [item.button sendActionOn:NSEventMaskLeftMouseUp | NSEventMaskRightMouseUp];
    EventTypeSpec kinds[] = {{kEventClassKeyboard, kEventHotKeyPressed}, {kEventClassKeyboard, kEventHotKeyReleased}};
    InstallApplicationEventHandler(on_hotkey, 2, kinds, NULL, NULL);
    // macOS asks the user, who has to allow it once.
    if (!AXIsProcessTrustedWithOptions((__bridge CFDictionaryRef) @{(__bridge id)kAXTrustedCheckOptionPrompt: @YES}))
        strlcat(trouble, "Allow Spike under System Settings, Privacy & Security, Accessibility. Without it, Spike can't type.", sizeof trouble);
    return true;
}
void spike_close(void) {
    spike_listen(false);
    struct sockaddr_un a = door_name();
    unlink(a.sun_path);
}

static size_t waiting(void);
uint32_t spike_wait(int32_t ms) {
    @autoreleasepool {
        NSDate *until = ms < 0 ? NSDate.distantFuture : [NSDate dateWithTimeIntervalSinceNow:ms / 1000.0];
        while (first_event == last_event) {
            NSEvent *e = [NSApp nextEventMatchingMask:NSEventMaskAny untilDate:waiting() ? NSDate.distantPast : until inMode:NSDefaultRunLoopMode dequeue:YES];
            if (!e) break;
            [NSApp sendEvent:e];
        }
        return first_event == last_event ? EV_NONE : events[first_event++ % 32];
    }
}

void spike_give_back(void) { malloc_zone_pressure_relief(NULL, 0); }

// ---- Microphone ----

enum { PIECE = 640, ROOM = 16000 * 30 };
static float sound[ROOM];
static size_t sound_in, sound_out;
static os_unfair_lock sound_lock = OS_UNFAIR_LOCK_INIT;
static AudioQueueRef mic;

static void on_sound(void *none, AudioQueueRef q, AudioQueueBufferRef b, const AudioTimeStamp *t, UInt32 n, const AudioStreamPacketDescription *d) {
    const float *in = b->mAudioData;
    os_unfair_lock_lock(&sound_lock);
    for (UInt32 i = 0; i < b->mAudioDataByteSize / 4 && sound_in - sound_out < ROOM; i++) sound[sound_in++ % ROOM] = in[i];
    os_unfair_lock_unlock(&sound_lock);
    AudioQueueEnqueueBuffer(q, b, 0, NULL);
    ring();
}
static size_t waiting(void) {
    os_unfair_lock_lock(&sound_lock);
    size_t n = sound_in - sound_out;
    os_unfair_lock_unlock(&sound_lock);
    return n;
}
bool spike_listen(bool on) {
    if (!on) {
        if (mic) { AudioQueueStop(mic, true); AudioQueueDispose(mic, true); }
        mic = NULL;
        return true;
    }
    if (mic) return true;
    AVAuthorizationStatus may = [AVCaptureDevice authorizationStatusForMediaType:AVMediaTypeAudio];
    if (may == AVAuthorizationStatusNotDetermined) {
        // macOS asks the user. The hotkey works once they have answered.
        [AVCaptureDevice requestAccessForMediaType:AVMediaTypeAudio completionHandler:^(BOOL yes) {}];
        return false;
    }
    if (may != AVAuthorizationStatusAuthorized) return false;
    AudioStreamBasicDescription f = {.mSampleRate = 16000, .mFormatID = kAudioFormatLinearPCM, .mFormatFlags = kAudioFormatFlagIsFloat | kAudioFormatFlagIsPacked,
        .mBytesPerPacket = 4, .mFramesPerPacket = 1, .mBytesPerFrame = 4, .mChannelsPerFrame = 1, .mBitsPerChannel = 32};
    sound_in = sound_out = 0;
    if (AudioQueueNewInput(&f, on_sound, NULL, NULL, NULL, 0, &mic)) { mic = NULL; return false; }
    for (int i = 0; i < 6; i++) {
        AudioQueueBufferRef b;
        AudioQueueAllocateBuffer(mic, PIECE * 4, &b);
        AudioQueueEnqueueBuffer(mic, b, 0, NULL);
    }
    return AudioQueueStart(mic, NULL) == 0 || (spike_listen(false), false);
}
size_t spike_hear(float *out, size_t size) {
    size_t n = 0;
    os_unfair_lock_lock(&sound_lock);
    while (n < size && sound_out < sound_in) out[n++] = sound[sound_out++ % ROOM];
    os_unfair_lock_unlock(&sound_lock);
    return n;
}

// ---- Typing ----

bool spike_moved(void) {
    static NSTimeInterval asked;
    static pid_t front;
    NSTimeInterval now = NSProcessInfo.processInfo.systemUptime;
    bool moved = false;
    // Only what people do on the keyboard and mouse counts here, not what programs send.
    const CGEventType KINDS[] = {kCGEventKeyDown, kCGEventLeftMouseDown, kCGEventRightMouseDown};
    for (int i = 0; i < 3; i++) {
        NSTimeInterval at = now - CGEventSourceSecondsSinceLastEventType(kCGEventSourceStateHIDSystemState, KINDS[i]);
        if (at > asked && !(KINDS[i] == kCGEventKeyDown && (talking || fabs(at - hot_at) < 0.1))) moved = true;
    }
    asked = now;
    pid_t in_front = NSWorkspace.sharedWorkspace.frontmostApplication.processIdentifier;
    if (in_front != front) moved = true;
    front = in_front;
    return moved;
}
static void settle(void) {
    const CGEventFlags HELD = kCGEventFlagMaskControl | kCGEventFlagMaskAlternate | kCGEventFlagMaskShift | kCGEventFlagMaskCommand;
    // Our own events carry no modifiers, so after five seconds it is safe to go on.
    for (int i = 0; i < 500 && CGEventSourceFlagsState(kCGEventSourceStateHIDSystemState) & HELD; i++) usleep(10000);
}
static void tap(CGKeyCode key, const UniChar *text, size_t n) {
    for (int press = 1; press >= 0; press--) {
        CGEventRef e = CGEventCreateKeyboardEvent(NULL, key, press);
        CGEventSetFlags(e, 0);
        if (n) CGEventKeyboardSetUnicodeString(e, n, text);
        CGEventPost(kCGHIDEventTap, e);
        CFRelease(e);
    }
    usleep(1000);
}
void spike_erase(uint32_t count) {
    settle();
    while (count--) tap(kVK_Delete, NULL, 0);
}
void spike_type(const uint8_t *text, size_t size) {
    @autoreleasepool {
        settle();
        NSString *s = [[NSString alloc] initWithBytes:text length:size encoding:NSUTF8StringEncoding];
        // One event holds at most 20 units. Cut between whole characters.
        for (NSUInteger at = 0; at < s.length;) {
            NSUInteger end = at;
            while (end < s.length) {
                NSUInteger next = NSMaxRange([s rangeOfComposedCharacterSequenceAtIndex:end]);
                if (next - at > 20 && end > at) break;
                end = next;
                if (end - at >= 20) break;
            }
            UniChar units[64];
            NSUInteger n = MIN(end - at, 64);
            [s getCharacters:units range:NSMakeRange(at, n)];
            tap(0, units, n);
            at = end;
        }
    }
}

// ---- Installing: only Windows needs it ----

bool spike_ask(const uint8_t *text, size_t size) { (void)text, (void)size; return false; }
void spike_tell(const uint8_t *text, size_t size) { (void)text, (void)size; }
void spike_make_way(void) {}
bool spike_install(const uint8_t *dir, size_t size) { (void)dir, (void)size; return false; }
bool spike_uninstall(const uint8_t *dir, size_t size) { (void)dir, (void)size; return false; }
