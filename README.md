# Spike

Press a key, speak, and the words appear where your cursor is. No window, no popup: only the icon lights up and moves with your voice.

- **Private:** speech is recognised on your own computer by [tinyasr](https://github.com/dkaraush/tinyasr). Sound never leaves it.
- **Works offline:** once a language has been downloaded, it no longer needs internet.
- **Written in [Blood](https://github.com/anomalyco/blood)**, with one small C file per system for what only the system can do.

## Get it

- **[Download for Windows](https://github.com/nevernorbo/spike/releases/latest/download/spike-setup.exe)** (10 and 11)
- **[Download for Mac](https://github.com/nevernorbo/spike/releases/latest/download/Spike.dmg)** (Apple Silicon, macOS 15 or newer)
- Linux: [build it](#build-it)

**Windows:** open `spike-setup.exe` and click Yes. It needs no administrator rights, puts Spike in the Start menu, and starts it when you sign in.
You can turn that off in Windows' Settings, under Apps, Startup. Running a newer `spike-setup.exe` updates Spike.
Windows may warn that it doesn't know the program, because it isn't signed. Click "More info" and then "Run anyway".

**Mac:** open `Spike.dmg` and drag Spike to Applications. macOS refuses to open it the first time, because it isn't signed.
Close that message, go to System Settings, Privacy & Security, scroll down and click "Open Anyway". Then allow Accessibility and the microphone.

To remove Spike on Windows, use its list of installed apps. That also deletes the speech models, but keeps your settings.

## Use it

Start Spike and press the hotkey: `Win+H` on Windows (instead of Windows' own dictation), `Super+H` on Linux with X11, `Ctrl+Option+H` on a Mac.
Press it again to stop. Or pick push-to-talk keys in the settings: then Spike listens while you hold them. Clicking the icon does the same. The other mouse button gives the languages and, on Windows and macOS, the settings.

The first time you use a language, its model is downloaded: 30 to 40 MB, from Hugging Face.

| System | What works |
|---|---|
| Windows 10 and 11 | Everything. Programs that run as administrator only accept text if Spike does too. |
| Linux, X11 | Everything |
| Linux, Wayland: Hyprland, Sway and others with the virtual keyboard protocol | Typing. Let your desktop run `spike toggle` for a key of your choice, such as `bind = SUPER, H, exec, spike toggle` in Hyprland. For push to talk, let the key run `spike talk` when it goes down (`bind`) and `spike hush` when it comes up (`bindr`). |
| Linux, GNOME on Wayland | Only typing into X11 programs |
| macOS 15 on Apple Silicon | New, and little used so far. Allow Spike to use the microphone and Accessibility. |

The icon on Linux needs a panel that shows tray icons: KDE, Waybar, or GNOME with the AppIndicator extension.

## Settings

On Windows and macOS, pick "Settings" in the icon's menu. On Linux, run `spike settings`. A page opens in your browser where you choose the hotkey, push-to-talk keys, languages, whether Spike frees its memory while it waits, and a vocabulary of names and rare words.
Changes are saved and used at once; the vocabulary from the next time you start listening.

Only your own computer can reach that page, at an address with a random code in it. The program behind it stops a few seconds after you close the page, or when you quit Spike.

The page changes `config.toml`, in `%APPDATA%\Spike` on Windows and `~/.config/spike` elsewhere. You can also edit that yourself. Restart Spike afterwards.

```toml
hotkey = "super+h"
push_to_talk = "f9"
languages = ["en"]
names = ["Zoë", "Hyprland"]
free_memory = true
free_after = 5
```

`names` is the vocabulary: names and rare words that Spike should spell right. `free_memory` lets go of the speech model after `free_after` minutes without listening, which is nearly all the memory Spike uses.
It loads again when you start listening, in about a tenth of a second. With `free_memory = false` it stays ready. The languages are:
am, ar, as, az, ba, be, bg, bn, bs, cs, da, de, el, en, es, et, fa, fi, fr, gu, he, hi, hr, hu, hy, id, is, it, ja, ka, kk, km, kn, ko, ku, ky, lo,
lt, lv, mk, ml, mn, mr, ms, my, nl, no, or, pa, pl, pt, ro, ru, si, sk, sl, sq, sr, sv, ta, te, tg, th, tk, tr, tt, uk, ur, uz, vi, yue, zh and af.

## Build it

You need Blood 0.0.26, Clang 16 or newer, `git` and `curl`. On Windows, also "Desktop development with C++" from the Visual Studio Installer.
Rust is needed for tinyasr. If you don't have it, `build.sh` puts it in `.tools/`.

```sh
./build.sh               # this computer
./build.sh windows-x64   # Windows, from WSL
blood test
dist/spike hear recording.wav   # try it on a recording
```

A tag such as `v0.1.0` makes GitHub build and publish a release. Change the version in `package.blood`, `sys/Info.plist` and `sys/win.c` first.

## Where things are

| File | What it does |
|---|---|
| `typist.blood` | Decides what to type, and when |
| `ear.blood` | Talks to tinyasr and reads its answers |
| `slow.blood` | Slows speech down for tinyasr, which then understands fast speech better |
| `models.blood` | The speech models: which one for which language, downloading, checking |
| `settings.blood` | The settings file |
| `page.blood`, `page_html.blood` | The settings page: the small web server, and the page itself |
| `install.blood` | Installing and removing on Windows |
| `icon.blood` | Draws the icon |
| `main.blood` | The program itself |
| `sys/` | The hotkey, microphone, typing and icon of each system. `spike.h` says what each must do. |

## Good to know

- tinyasr changes its mind while you speak. Spike types a word once two guesses in a row agree on it, about a third of a second after you say it.
  Commas, capitals and the full stop are put right when the sentence ends.
- With push-to-talk keys such as `Ctrl+Alt+Space`, the text appears when you let go, because letters typed while you hold Ctrl would press shortcuts.
  With a single key such as `F9` it appears while you speak. On Linux it always waits.
- That sometimes means deleting a few characters. If you click, type or switch windows in between, Spike no longer deletes anything in that sentence.
  On Wayland it can't know that, so there it never deletes.
- Spike never presses Enter.
- While listening it uses about half a processor core, up to one in long sentences. While waiting it uses none.
- Not every model can tell when a sentence ends. Then the full stop comes after 1.3 seconds of silence.
