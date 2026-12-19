# CERAS - Capture Encode Record and Export Screen

[![CI](https://github.com/kleinpanic/CERAS/actions/workflows/ci.yml/badge.svg)](https://github.com/kleinpanic/CERAS/actions/workflows/ci.yml)

## Overview

**CERAS** is a Linux screen recorder written in C. It captures the screen (the whole X display, one monitor, or a single window) with X11, records audio from ALSA, and encodes both into one file with the FFmpeg libraries. A small GTK+3 window holds the controls, and it can also show a live webcam preview.

It needs an X11 session (it grabs the screen with Xlib and finds monitors with XRandR).

## Code Architecture

- **GUI (`src/gui.c`, `include/gui.h`, `include/config.h`):**
  GTK+3 window ("CtheScreen") with:
  - Start/Stop Recording, Camera On/Off and Audio On/Off toggles.
  - Capture source: `All`, `Window`, or any connected monitor (listed via XRandR).
  - Encoding quality (Low/Medium/High), capture resolution (Full/1080p/720p/480p), FPS (15-60, default 30).
  - Audio codec (AAC, PCM or Opus) and webcam resolution (Default or 640x480).
  - An info line with elapsed time, file size and output path.
  - Colours come from `include/config.h`.

- **Screen capture (`src/recorder.c`):**
  - Full-screen or per-monitor capture with `XGetImage`, offset by the monitor's XRandR geometry.
  - Window capture: click a window with the crosshair cursor; its size is re-read every frame, and frames are scaled to the size the recording started with.

- **Audio capture (`src/audio.c`):**
  ALSA `default` capture device, 44.1 kHz stereo S16. The Audio toggle turns capture on or off during a recording. If no capture device can be opened, the recording is video only.

- **Encoding (`src/encoder.c`):**
  - Video: H.264 (YUV 4:2:0, 400 kb/s, GOP 12).
  - Audio: AAC (64 kb/s), PCM s16le (lossless, written to a `.mov`), or Opus (64 kb/s, resampled to 48 kHz).
  - Encoders are drained when recording stops, so the last frames are kept.

- **Main (`src/main.c`):**
  Command-line options, the GTK main loop, and the capture, audio and webcam threads. The webcam preview reads `/dev/video0` through libavdevice (v4l2); it is shown in the window only, not recorded.

## Dependencies

- **GTK+ 3:** `libgtk-3-dev`
- **FFmpeg libraries** (libavcodec, libavformat, libavutil, libswscale, libavdevice, libswresample), version 5.1 or newer: `libavcodec-dev libavformat-dev libavutil-dev libswscale-dev libavdevice-dev libswresample-dev`
- **ALSA:** `libasound2-dev`
- **X11, XRandR, Xext:** `libx11-dev libxrandr-dev libxext-dev`
- `pkg-config` and a C compiler

## Build

On Debian/Ubuntu:

```bash
sudo apt-get install build-essential pkg-config libgtk-3-dev \
    libavcodec-dev libavformat-dev libavutil-dev libswscale-dev \
    libavdevice-dev libswresample-dev \
    libasound2-dev libx11-dev libxrandr-dev libxext-dev
make
```

This compiles `src/*.c` into `obj/` and links the `ceras` binary in the project root.

- `make WERROR=1` builds with `-Wall -Wextra -Werror` (what CI uses).
- `make check` runs an offline encoder test (no X server or sound card) that writes AAC, PCM and Opus test files under `obj/testhome/`.
- `make clean` removes `obj/` and `ceras`.

## Usage

```bash
./ceras            # open the recorder window
./ceras --help     # (-h) show options and exit
./ceras --version  # (-v) print the version from include/version.h and exit
./ceras --debug    # (-d) print extra debug messages
```

1. Pick the capture source, resolution, FPS and audio codec, then press **Start Recording**.
   - `Window`: click the window to record after pressing Start.
   - The resolution choice applies to `All` only: it sets the size of the captured area from the display's top-left corner (it crops, it does not scale; pick a size no larger than the display). `Full` uses the whole display. Monitor and window sources use their own size.
2. Press **Stop Recording**. A dialog offers the file name: keep it, type a new name (relative to `~/Videos/Screenrecords/`, or an absolute path), or press **Cancel** to delete the recording.

Recordings are saved as `~/Videos/Screenrecords/screenrecording_YYYYMMDD_HHMMSS.mp4` (`.mov` when PCM audio is selected).

The Quality selector is not wired to the encoder yet: video is always 400 kb/s.

## Future Improvements

* Implement an AVFrame pooling system or ring buffer to reduce allocation overhead.
* Investigate hardware-accelerated encoding (NVENC/QuickSync/VA-API) for improved performance.
* Explore asynchronous file I/O to prevent disk write delays during long recordings.
* Use XShm for faster screen capture.
* Enhance debug logging throughout the code.

See [TODO.md](TODO.md) for more.

## License

MIT, see [LICENSE](LICENSE).
