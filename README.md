# Spike

Press a key, speak, and the words appear where your cursor is. No window, no popup: only the icon lights up and moves with your voice.

- **Private:** speech is recognised on your own computer by [tinyasr](https://github.com/dkaraush/tinyasr). Sound never leaves it.
- **Works offline:** once a language has been downloaded, it no longer needs internet.
- **Written in [Blood](https://github.com/anomalyco/blood)**, with one small C file per system for what only the system can do.

## Install it on Windows

Run `spike-setup.exe`. It asks once, needs no administrator rights, and puts Spike in the Start menu. From then on Spike starts when you sign in.
You can turn that off in Windows' Settings, under Apps, Startup. Running a newer `spike-setup.exe` updates Spike.

Windows may warn that it doesn't know the program, because it isn't signed. Pick "More info" and then "Run anyway".

To remove Spike, use Windows' list of installed apps. That also deletes the speech models, but keeps your settings.

`spike.exe` is the same program, and also works without installing.

## Use it

Start Spike and press the hotkey: `Win+H` on Windows (instead of Windows' own dictation), `Super+H` on Linux with X11, `Ctrl+Option+H` on a Mac.
Press it again to stop. Clicking the icon does the same. The other mouse button gives the languages and, on Windows and macOS, the settings.

The first time you use a language, its model is downloaded: 30 to 40 MB, from Hugging Face.

| System | What works |
|---|---|
| Windows 10 and 11 | Everything. Programs that run as administrator only accept text if Spike does too. |
| Linux, X11 | Everything |
| Linux, Wayland: Hyprland, Sway and others with the virtual keyboard protocol | Typing. Let your desktop run `spike toggle` for a key of your choice, such as `bind = SUPER, H, exec, spike toggle` in Hyprland. |
| Linux, GNOME on Wayland | Only typing into X11 programs |
| macOS 15 on Apple Silicon | Builds, but nobody has tried it yet. Allow Spike to use the microphone and Accessibility. |

The icon on Linux needs a panel that shows tray icons: KDE, Waybar, or GNOME with the AppIndicator extension.

## Settings

On Windows and macOS, pick "Settings" in the icon's menu. On Linux, run `spike settings`. A page opens in your browser where you choose the hotkey, languages and names.
Changes are saved and used at once; names from the next time you start listening.

Only your own computer can reach that page, at an address with a random code in it. The program behind it stops a minute and a half after you close the page, or after half an hour without it.

The page changes `config.toml`, in `%APPDATA%\Spike` on Windows and `~/.config/spike` elsewhere. You can also edit that yourself. Restart Spike afterwards.

```toml
hotkey = "super+h"
languages = ["en"]
names = ["Zoë", "Hyprland"]
```

`names` helps with names and rare words. The languages are:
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

## Where things are

| File | What it does |
|---|---|
| `typist.blood` | Decides what to type, and when |
| `ear.blood` | Talks to tinyasr and reads its answers |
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
- That sometimes means deleting a few characters. If you click, type or switch windows in between, Spike no longer deletes anything in that sentence.
  On Wayland it can't know that, so there it never deletes.
- Spike never presses Enter.
- While listening it uses about half a processor core, up to one in long sentences. While waiting it uses none.
- Not every model can tell when a sentence ends. Then the full stop comes after 1.6 seconds of silence.
