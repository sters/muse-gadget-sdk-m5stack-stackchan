# muse-m5stack-stackchan

A custom product integration for [M5Stack StackChan](https://github.com/m5stack/StackChan):
Muse's [ESP32 Device SDK](https://github.com/facebookincubator/muse-gadget-sdk)
on the StackChan's CoreS3, with the robot body added. It's also a base layer:
build your own StackChan firmware on top of it without copying it.

> Built on an SDK made by hackers, for hackers. Unverified on hardware so far;
> flashing custom firmware can brick boards. Proceed at your own risk.

## What it adds

The SDK's CoreS3 support runs the screen (Muse's avatar), speaker, microphones
and push-to-talk (PWR). This layer adds the body, through the SDK's
[product integration](https://github.com/facebookincubator/muse-gadget-sdk/blob/main/esp32/docs/product-integration.md) hooks, so the SDK
itself is unmodified (`esp32/docs/product-integration.md` in the SDK):

| Muse command | What it does |
|---|---|
| `stackchan.look` | Turn the head to a yaw (-128..128) and/or pitch (3..87) at a speed, or relax the servos |
| `stackchan.motion` | Canned motions: `nod`, `shake`, `happy`, `look_around`, `panic`, `robot`; or one of Muse's own, as keyframes (yaw, pitch, speed, hold) from the request or a JSON file on the card, repeated if asked |
| `stackchan.leds` | The 12 RGB LEDs, per side: `solid`, `pulse`, `blink` or `rainbow`, with an optional duration |
| `stackchan.status` | Head position, the motion playing, which parts answered, head pats and strokes |
| `camera.capture` | A 320x240 JPEG from the CoreS3's camera (GC0308), the same command and result as the SDK's camera boards, with a shutter sound. About 2 s |
| `sd.list`, `sd.read`, `sd.write`, `sd.delete` | Files on the microSD card, in chunks of up to 8 KB |
| `sd.fetch` | Copy a file from Muse's VM onto the card, downloaded by the device itself: far faster than `sd.write`, whose bytes Muse has to write out |
| `sd.show_image` | Show a JPEG from the microSD card on the screen, shrunk to fit 320x240, for a while |
| `audio.play`, `audio.stop` | Play a sound file from the microSD card after Muse's reply, or at once with `now` (WAV, MP3, Ogg Opus/Vorbis, FLAC, AAC, M4A; up to 2 MB, 60 s) |
| `timeline.play`, `timeline.stop` | A show: those commands at set times, from the request or a JSON file on the card, its pictures and sounds read before it starts |
| `stackchan.help` | The details of each command above, so their registered descriptions stay short |

Patting the head is handled on the device: a small wiggle and a pink glow.
[`guide.md`](guide.md) tells Muse how to use the commands.

Not supported yet: IR and NFC.

`audio.play` decodes with Espressif's
[esp_audio_codec](https://components.espressif.com/components/espressif/esp_audio_codec)
(MP3 with the SDK's minimp3) and resamples to the speaker's 16 kHz mono. The
SDK has no way to mix other sound into Muse's voice, and no way to keep the
voice from playing, so a sound plays after Muse's voice, when the turn ends;
`audio.play` answers at once, before it's heard. With `now: true` it plays at
once instead, and answers when it's over, if Muse hasn't started speaking.
Turning the speaker off in Settings mutes both.

`sd.show_image` draws through the SDK's own image layer (`muse_ui_image_*`,
what `display.draw_url` uses), with esp_new_jpeg's decoder: baseline JPEG
only. It doesn't wait for Muse's voice, so a picture, a sound with `now` and
the head can all go at once.

A stroke along the head's touch strip gets a wiggle and a pink glow from the
device itself; a touch alone doesn't. Its sensor (Si12T) sometimes reads a
touch with nobody there, lighting all three zones at once, and does so for
seconds after a fast head move. So a touch counts only once held for 0.12 s,
starting in one or two zones, and not while the head moves; such a misread
stays in one place and never makes a stroke.

A build directory configured before a change to the layer's settings keeps
its old `sdkconfig`: delete `build/sdkconfig` (it holds your SDK token, so
set that again) and rebuild.

## Memory

The CoreS3 has 8 MB of PSRAM, with over 3 MB of it free, but only the chip's
internal RAM serves DMA, some drivers and code that must run without the
cache, and the SDK's Wi-Fi, BLE, TLS and UI leave little of that. Running
out shows up as a failed camera capture ("no mem for DVP DMA buffer") or a
picture that won't decode, so this layer keeps to these rules:

- **Anything that can live in PSRAM does.** This layer's buffers (files,
  pictures, base64, timelines) and its worker tasks' stacks are allocated
  from PSRAM (`heap_caps_malloc(..., MALLOC_CAP_SPIRAM)`,
  `xTaskCreatePinnedToCoreWithCaps(..., MALLOC_CAP_SPIRAM)`). Its own
  statics in internal RAM come to about 0.2 KB.
- **The big internal users take turns.** The camera's stream needs about
  16 KB of internal RAM and the JPEG decoder about 15 KB, so a mutex keeps a
  capture and an `sd.show_image` (or a timeline's picture) from running at
  once. A capture copies the frame to PSRAM and encodes it after the stream
  stops.
- **Buffers are no bigger than the hardware needs.** The camera's DMA buffer
  is 12 KB, not 32 KB (`CONFIG_CAM_CTRL_DVP_DMA_BUFFER_SIZE` in
  `sdkconfig.stackchan`), and the camera runs at 320x240; that file's notes
  say why.
- **Code that doesn't have to be in IRAM isn't.** esp_new_jpeg and
  esp_audio_codec mark their inner loops for IRAM, which held about 10 KB of
  internal RAM all the time for code that only runs while a picture or
  sound is decoded. `components/stackchan_body/linker.lf` places it in flash
  instead, run through the cache.
- **The SDK's own settings stay as they are.** Its BLE controller, Wi-Fi and
  lwIP buffers, TLS buffers and the 64 KB it keeps for DMA
  (`CONFIG_HOMEHUB_DMA_RESERVE_KB`) are sized for pairing and the link to
  Muse; shrinking them from this layer risks those.

Measured with `tools/stackchan.py mem` a minute after boot, Muse connected:

| | Before `linker.lf` | After |
|---|---|---|
| Internal RAM free | 25.8 KB | 36.1 KB |
| Its largest block | 14.8 KB | 24.6 KB |
| `sd.show_image`, 320x240 JPEG | 103 ms | 97 ms |
| `sd.show_image`, 1280x960 JPEG | 248 ms | 256 ms |

Each time is the median of five calls, measured round trip over USB. The
opus sounds played for their full length either way.

To check a change of your own, compare `tools/stackchan.py mem` before and
after it, idle and right after using what you changed: `internal_min` is the
lowest internal RAM has been since boot.

## Layout

| Path | |
|---|---|
| `stackchan.cmake` | the layer: include it before `project()`. It also fetches the Muse SDK into `.muse-sdk/` |
| `CMakeLists.txt` | the plain StackChan firmware, built from this directory |
| `sdkconfig.stackchan` | this layer's settings, after the SDK's CoreS3 overlay |
| `components/stackchan_body/` | the body driver, its wire formats, and the commands (`integration/`) |
| `examples/my-stackchan/` | a firmware of your own on this layer |
| `scripts/wsl/` | set up ESP-IDF in WSL, build there, flash from Windows |
| `tools/stackchan.py` | run the commands over the USB cable, without Muse |
| `tests/` | host tests |

## Build

ESP-IDF v6.0.3, as the SDK requires (its `esp32/AGENTS.md`), and git.

```sh
git clone https://github.com/sters/muse-gadget-sdk-m5stack-stackchan
cd muse-gadget-sdk-m5stack-stackchan
idf.py -B build set-target esp32s3
idf.py -B build menuconfig     # set CONFIG_GADGET_SDK_TOKEN (gadgets.muse.ai > Account > SDK tokens)
idf.py -B build build
idf.py -B build -p PORT flash monitor
```

The image is about 2.2 MB, in the SDK's 4 MB app slot (`partitions_muse.csv`).

### On Windows, with WSL

ESP-IDF builds many times faster in WSL than on Windows or in Docker. The
scripts in `scripts/wsl/` keep the repository on the Windows side and build
on WSL's own disk; flashing goes through Windows, where the COM port is.

1. Once, in WSL (Ubuntu 24.04 tested). Everything goes into your home
   directory, no sudo: uv and its Python 3.12, ESP-IDF v6.0.3 in
   `~/esp/esp-idf-v6.0.3`, and ccache with a 10 GB cache.

   ```sh
   bash scripts/wsl/setup.sh
   ```

   It stops and prints the `apt-get` line if git, rsync, curl, tar, xz or
   libusb is missing.

2. Once, in Windows: `python -m pip install esptool` for flashing.

3. Then, from Windows PowerShell in the repository:

   ```powershell
   scripts\wsl\build.ps1 -Menuconfig                 # once: set CONFIG_GADGET_SDK_TOKEN
   scripts\wsl\build.ps1                             # build and flash to COM3
   scripts\wsl\build.ps1 -Monitor                    # build, flash, then show the log
   scripts\wsl\build.ps1 -NoFlash                    # build only
   scripts\wsl\build.ps1 -Project examples/my-stackchan -Port COM5
   ```

   Or `bash scripts/wsl/build.sh [-p PROJECT] [ACTION]` inside WSL.

Each build copies only changed files to `~/stackchan-build/<repository>/`,
where the build directories, their `sdkconfig` (with your token) and the
fetched SDK stay between runs. The first build takes about 1.5 minutes, a
rebuild after a change a few seconds.

Pairing works as on any SDK gadget: the Muse app, Settings > Devices, with
Developer mode on. The body (servos, LEDs, head touch) starts the first time
the device connects to Muse.

### The SDK always follows upstream `main`

> [!WARNING]
> The Muse SDK isn't vendored or pinned. Every CMake configure fetches the
> latest [upstream](https://github.com/facebookincubator/muse-gadget-sdk)
> `main` into `.muse-sdk/` (gitignored, shared by every firmware on this
> layer). The same commit of this repository can build differently, or stop
> building, from one day to the next when the SDK changes, including the
> product integration hooks this layer depends on. This layer was written
> against SDK commit `e8d2c98`.

- The configure log names the SDK commit used: `StackChan: Muse SDK at <hash> <date> <subject>`.
  Note it with any firmware you keep or report a problem against.
- `idf.py build` reconfigures only when CMake files change. To pick up a newer
  SDK, run `idf.py -B build reconfigure`.
- Offline, the copy already in `.muse-sdk/` is used, with a warning.
- To hold a version, pass a branch, tag or commit:
  `idf.py -B build -DSTACKCHAN_SDK_REF=e8d2c98b7a40d8298f7d69f2fe50160da38b2002 reconfigure`.
  It stays in the build's CMake cache until you change it.
- To build on an SDK checkout of your own (a fork, local changes), pass
  `-DGADGET_SDK_DIR=/path/to/muse-gadget-sdk/esp32`: nothing is fetched.

## Commands from your computer, without Muse

With the device on the USB cable, `tools/stackchan.py` runs any of the
commands above as if Muse had asked, Muse connected or not, and prints the
result. `mem` shows the heap: internal RAM free, its largest block, the least
it has had since boot, DMA-capable RAM and PSRAM. `register` shows how much
of `link.register` the commands took at the last connection.

```powershell
python tools/stackchan.py mem
python tools/stackchan.py stackchan.look yaw=30 pitch=20
python tools/stackchan.py audio.play path=test.opus
python tools/stackchan.py camera.capture --out photo.jpg
python tools/stackchan.py --put cat.jpg pictures/cat.jpg
python tools/stackchan.py --timeline show.json   # copied to timelines/, run at once
python tools/stackchan.py --monitor          # only the device's log
```

The port is COM3 unless `--port` or `STACKCHAN_PORT` says otherwise. Only one
program can have it open, so close a monitor (`build.ps1 -Monitor`) first;
`--log` shows the log while a command runs. The body starts with the first
command if Muse hasn't connected yet. A line is at most 1 KB, so `sd.write`
takes small pieces here; `--put` copies a whole file that way, at about
13 KB/s.

It goes through the SDK's USB console: `>sc <id> <command> [params as JSON]`,
answered with `@sc <id> <result JSON>`. The SDK keeps its one console hook to
itself, so the link wraps the setter (`-Wl,--wrap=muse_input_set_console_hook`)
to put this layer's hook in front of the SDK's. Should the SDK rename that
function, the link fails on `__real_muse_input_set_console_hook`; build with
`-DSTACKCHAN_CONSOLE=OFF` until this layer catches up.

## Your own firmware on this layer

The layering is `your firmware > this layer > the SDK`. Each level stacks:

- **Settings:** `STACKCHAN_OVERLAYS` load after this layer's, so they win.
- **Commands:** the SDK has one product hook. Your control component takes it
  and chains to this layer's first, so `stackchan.*` stay and yours are added.
  Answer with `stackchan_reply()` rather than `queue_result()`, so your
  commands work from `tools/stackchan.py` too.
- **Driver:** your code calls `stackchan_body.h` (`stackchan_body_look()`,
  `_motion()`, `_leds()`, `_status()`).
- **Guide:** one file per firmware; start from this layer's.

Start from [`examples/my-stackchan`](examples/my-stackchan): copy it into a
repository of yours with this one as a submodule, and change the include path
in its `CMakeLists.txt`. It adds `my.greet` (a nod and warm LEDs).

```cmake
set(STACKCHAN_OVERLAYS "${CMAKE_CURRENT_LIST_DIR}/sdkconfig.mine")
set(PRODUCT_CONTROL_COMPONENT my_control)
set(PRODUCT_CONTROL_EXTENSION_HEADER my_control.h)
set(PRODUCT_CONTROL_EXTENSION_IMPL my_control.inc)
include(path/to/stackchan.cmake)
project(my-stackchan)
stackchan_validate()
```

What no layer can change: the SDK's OTA, BLE, pairing and partitions, and the
8 KB limit on `link.register` that every layer's commands share. The SDK
doesn't register at all past it. Each connection logs the commands' size
(`link.register's commands: ... bytes`), as an error from 7.5 KB, and
`tools/stackchan.py register` shows it. Measured with Muse's own commands,
about 2.4 KB, and the rest of the message, about 0.4 KB, this layer's take
3.5 KB; the host tests hold them under 4 KB.

## Tests

```sh
python -m unittest discover -s tests
```

They need a C compiler (`CC`) for the wire-format checks.

## License

MIT, see [`LICENSE`](LICENSE). Parts follow M5Stack's StackChan firmware
(MIT), as [`NOTICE`](NOTICE) says. The SDK fetched into `.muse-sdk/` is Apache-2.0 under its
own terms, and pairing a gadget needs an SDK token and the
[Gadget SDK Terms](https://gadgets.muse.ai/sdk-terms).

`esp_audio_codec`, which the component manager fetches for `audio.play`, is
under the Espressif Modified MIT License: it may be used only with Espressif
chips, as here. Its prebuilt decoders include third-party code (libopus,
libogg, Vorbis, FLAC) under BSD-style licenses; a firmware image you
distribute should carry their notices, listed in
[ESP-ADF's copyrights](https://docs.espressif.com/projects/esp-adf/en/latest/COPYRIGHT.html).
