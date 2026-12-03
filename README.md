<div align=center>

<h1 align=center>Final Fantasy Dimensions — Nintendo Switch port</h1>

</div>

This is a wrapper/port of the Android version of *Final Fantasy Dimensions*
(`com.square_enix.android_googleplay.ffl_gp` v1.1.9). It loads the original game engine,
patches it and runs it: the real Android `.so` runs natively inside a minimal
emulated Android environment.


### How to install

You're going to need the game APK from your own legally-owned copy:

To install:
1. Create a folder called `ffd` in the `switch` folder on your SD card.
2. Extract **`lib/arm64-v8a/libjniproxy.so`** to `/switch/ffd/`
3. Extract **`assets/main.obb`** to `/switch/ffd/`.
4. Extract the **`res/raw/`** folder (it holds `moogle.png`, `r_chocobo.png` and
   `person.anmb2`) to `/switch/ffd/res/raw/`.
5. Copy **`ffd_nx.nro`** into `/switch/ffd/`.

So `/switch/ffd/` should contain: `libjniproxy.so`, `main.obb`, `res/raw/…` and
`ffd_nx.nro`.


**Nintendo Switch 2:** use `ffd_nx2.nro` instead of `ffd_nx.nro`, in the same folder with the
same files, and start it from kaiHEN's Homebrew Menu (hold R while launching a game).
It runs at 1080p in handheld mode and at the TV's resolution, up to 2160p, when docked.

### Notes

This will not work in applet/album mode. Use a game override (hold R on a title) or a
forwarder.

Save data and the port's `config.txt` are stored in `/switch/ffd/`.

The game is touch-driven, so in handheld mode you can always use the touchscreen.

For **physical controls**, set **Menu → Config → Controls → Fix** in game once
Buttons then map to the on-screen controls:
* **Left stick / d-pad** — move
* **A** — confirm / interact (Cross)
* **X** or **+** — open menu (Triangle)
* **B** or **−** — back / cancel
* **Right stick** — moves an on-screen pointer for menus; **A** taps it


### Configuration

`config.txt` is created on first run:
* `screen_width` / `screen_height` — render resolution; `-1` picks 1280x720 handheld and
  1920x1080 docked.
* `language` — selects the in-game language:
  `0` ja, `1` en, `2` fr, `3` de, `4` it, `5` es, `6` zh_CN, `7` zh_TW, `8` ko.
  Defaults to English.
* `cursor_speed` — right-stick pointer speed (default `32`).


### How to build

You're going to need devkitA64 and the following devkitPro packages:
* `switch-mesa`
* `switch-libdrm_nouveau`
* `switch-sdl2`
* `switch-freetype`
* `switch-libpng`
* `switch-harfbuzz`


For the Switch 2 (`ffd_nx2.nro`), build with `make SWITCH2=1`. It needs the ounce-devkit's libounce
and libkaihen, and the Switch 2 Mesa SDK (`mesa-26.2.7-switch2-horizon-sdk`) in
`portlibs/switch2` or given with `SWITCH2_MESA=<path>`.

### Credits

* fgsfds for [max_nx](https://github.com/fgsfdsfgs/max_nx), which this loader is based on
* TheOfficialFloW for the original Vita ports that pioneered this technique
* Rinnegatamante [ffd-vita port](https://github.com/Rinnegatamante/ffd-vita/)

### Support

If you enjoy my work and want to support me :

[![ko-fi](https://ko-fi.com/img/githubbutton_sm.svg)](https://ko-fi.com/D1D1P2MOG)

### Legal

This project has no direct affiliation with Square Enix. "Final Fantasy" and "Final
Fantasy Dimensions" are trademarks of their respective owners. All Rights Reserved.

No assets or program code from the original game or its Android port are included in this
project. We do not condone piracy in any way, shape or form and encourage users to legally
own the original game.

Unless specified otherwise, the source code provided in this repository is licensed under
the MIT License. Please see the accompanying LICENSE file.
