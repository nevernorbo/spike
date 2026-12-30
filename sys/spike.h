// What Blood asks of the desktop. Each system answers in its own file: linux.c, mac.m and win.c. They hold no
// decisions: what to type, when to listen and what the icon looks like is settled in Blood.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum { EV_NONE, EV_TOGGLE, EV_NEXT, EV_QUIT, EV_RELOAD, EV_TALK, EV_HUSH, EV_LANGUAGE = 16 };  // EV_LANGUAGE + i: language i was picked
enum { KEYS_TOGGLE, KEYS_TALK };  // press to start and stop (EV_TOGGLE), or hold to talk (EV_TALK, and EV_HUSH when it is let go)
enum { MOD_CTRL_ = 1, MOD_ALT_ = 2, MOD_SHIFT_ = 4, MOD_SUPER_ = 8 };

// Sends an event to the Spike that is already running. False if there is none.
bool spike_poke(uint32_t event);
// Starts the icon. False if Spike already runs.
bool spike_open(void);
// Sets the keys for one of the KEYS_. `key` is a capital letter, a digit, a space, or 256 + n for Fn; 0 for no keys. False if
// another program already uses them.
bool spike_hotkey(uint32_t which, uint32_t mods, uint32_t key);
void spike_close(void);
// What doesn't work on this desktop, as text for the user. Returns its length.
size_t spike_trouble(uint8_t *out, size_t size);
// Waits for something to happen: an event, sound from the microphone, or `ms` milliseconds (-1: no limit).
uint32_t spike_wait(int32_t ms);
// Gives memory that was freed back to the system, where that doesn't happen by itself.
void spike_give_back(void);

// Turns the microphone on or off. False if there is no microphone or it may not be used.
bool spike_listen(bool on);
// Takes sound that has arrived: mono, 16 kHz, -1 to 1. Returns the number of samples.
size_t spike_hear(float *out, size_t size);

// Whether the cursor may have moved since the last call: a click, a key, another window. Also true if we can't know.
bool spike_moved(void);
// Both wait until Ctrl, Alt, Shift and Super are up, or the text would press shortcuts.
void spike_erase(uint32_t count);
void spike_type(const uint8_t *text, size_t size);

// Installing, on Windows only; elsewhere these return false. `ask` shows a question with Yes and No, `tell` a message.
bool spike_ask(const uint8_t *text, size_t size);
void spike_tell(const uint8_t *text, size_t size);
// Stops a running Spike and waits until it is gone.
void spike_make_way(void);
// Copies this program into the folder `dir`, adds it to the Start menu, the Apps list and what starts at sign-in, and starts it.
bool spike_install(const uint8_t *dir, size_t size);
// Undoes that. The program deletes itself a moment after it ends.
bool spike_uninstall(const uint8_t *dir, size_t size);

// How many pixels wide the icon should be here.
uint32_t spike_side(void);
// The icon: `side` x `side` pixels of red, green, blue and alpha, and the text shown when pointing at it.
void spike_show(const uint8_t *pixels, size_t size, uint32_t side, const uint8_t *tip, size_t tip_size);
// The languages in the icon's menu, one per line, and which one is on.
void spike_menu(const uint8_t *names, size_t size, uint32_t on);
