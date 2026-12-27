# AM9 video processing add-on for Kodi

GPU/NPU motion interpolation (MEMC) for the Amlogic AM9 as a binary add-on.

It is built for one of two interfaces, with the same engine and settings:

| Interface | Host | Pictures |
|---|---|---|
| `kodi.videoprocessor` 1.1.0, proposed to Kodi ([xbmc/xbmc#31680](https://github.com/xbmc/xbmc/pull/31680)) | [CoreELEC](https://github.com/albaintor/CoreELEC/tree/am9-video-processor) and its [Kodi](https://github.com/albaintor/xbmc-corelec/tree/am9-video-processor), or any Kodi with that interface | 2D, side by side, top and bottom, and MVC, 8 bit SDR, 23–30 fps, up to 1080p for each view |
| ABI 3, of the first AM9 images | [CoreELEC](https://github.com/albaintor/CoreELEC/tree/am9-video-processing-test-lean) and its [Kodi](https://github.com/albaintor/xbmc-corelec/tree/am9-video-processing-api-lean) | the same |

Pass `-DVP_KODI_DEVKIT=<directory of kodi/addon-instance/VideoProcessor.h>` to
CMake for the first one (`src/AM9Kodi.cpp`). The host of the first one also
gives 10 bit, HDR and 4K pictures, which the engine does not process yet: they
are shown as without the add-on. The two builds have the same add-on id, and
each installs only on its own host.

With the first interface, the add-on also:

- skips MVC pictures which neither view refers to, before they are decoded,
  when the hardware falls behind the film;
- gives the hardware decoder the first place in the memory while it plays 3D
  (`/sys/class/aml_ddr/priority`), and puts the previous value back;
- decodes MVC in software (edge264-mvc) when the hardware does not deliver, as
  a decoder of Kodi's own `kodi.binary.instance.videocodec` interface
  (`src/AM9Decoder.h`). The host decides when;
- uses twice the rate of the film only when Kodi has a display mode for it.
  Otherwise it uses 60 Hz, for films with each picture of the doubled rate
  shown longer, and tells the user when that is not possible either;
- logs every ten seconds of 3D how many pictures were skipped and how far the
  decoder is ahead (`3D: skipped ...`).

Version 1.1.0 of the first interface lets several add-ons process a video one after
another. The engine renders from the decoded pictures, not from those of another
add-on, so it only works as the first one: choose it in Settings > Player >
Videos > First video processing add-on.

`test-addon/` is a small add-on for the first interface without the engine, to
see whether the pictures of a stream arrive: copy, blended interpolation,
upscaling and tone mapping, in any format and at any place of a chain.

The rest of this page is about the engine and the ABI 3.

Kodi retains buffer ownership, hardware capture, source timestamps, A/V sync,
presentation cadence and stereo GUI/subtitles. The extension supplies its
own quality/rate settings, scene detection, motion inference and GPU rendering,
compressed-packet classification and adaptive skip policy, and optional
edge264-MVC software decoding. The host passes borrowed descriptors and
textures, not full-frame copies, across the ABI. Its hardware capture and
HDMI state machines remain essential for the AM9.

## Install on the AM9

1. Build the [ABI 3 integration test image](https://github.com/albaintor/CoreELEC/tree/am9-video-processing-test-lean).
2. Build the add-on ZIP separately using the image's cross toolchain:
   see [the build guide](https://github.com/albaintor/CoreELEC/blob/am9-video-processing-test-lean/tools/am9/video-processing.md).
3. Enable unknown sources if needed and install the ARM64 ZIP using Kodi's
   Add-ons > Install from zip file.
4. Open the **AM9 Motion Interpolation** add-on's Configure dialog. Select
   MEMC 2D, MEMC 3D and MEMC output frame rate (same choices as ABI 2).
   Both quality settings default to Off. Stop/reopen playback after changes.
   Select the video processor in Settings > Player > Videos if several
   compatible processors are enabled.

The OS image only provides the NPU kernel driver and capture transport. The
test ZIP contains the RIFE GPU model, identical pinned ADLA runtime/model
inputs and optional software MVC decoder. The previous ABI 2 image and ZIP
remain available as a reference. The ABI 3 image no longer includes a system
ADLA runtime or RIFE models. The system-runtime override marker
`/storage/.config/am9-system-adla` is ignored when that runtime is missing.

## Start of playback

The driver compiles the GLES programs on the render thread. The add-on builds
them all before the first interpolated picture and keeps the linked programs in
its `cache` directory for the next start. An add-on or driver update rebuilds
them. Three log lines time the start:

| Line | Meaning |
|---|---|
| `AM9 GLES setup ms=` | programs and textures, `cached` or `compiled` |
| `AM9 RIFE ADLA loaded` | NPU runtime and models, the Fast profile is used meanwhile |
| `AM9 GLES stereo warp` | the GPU is too slow at this rate, the warp raster is reduced |

## Build standalone

Requires a C/C++17 compiler, CMake, fmt, GLES 3 and EGL development files.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --target video-processing-am9-zip
```

For the local ARM64 test package, run `python3 tools/prepare-test-assets.py
/path/to/assets` and supply the resulting GPU model/license, ADLA root and
edge264 source to CMake using `VP_GPU_MODEL`, `VP_GPU_MODEL_LICENSE`,
`VP_ADLA_ROOT` and `VP_MVC_ROOT`. The assets script downloads exact
hash-verified inputs previously used by the ABI 2 image. It does not install
the vendor SDK into the host. The precompiled ADLA model source remains pinned
to the earlier test branch until redistribution rights are clarified; do not
redistribute a vendor-runtime ZIP without permission.

`tests/run.sh` exercises EGL/GLES rendering, ABI checks, settings,
scene detection, buffer lifetime and simulated asynchronous ADLA inference.
For the pinned edge264 source checkout, set `VP_MVC_ROOT` to also run the
32-pair distinct-eye/reversal and packet-classification test.

The test fixture is synthetic. Physical DMA-BUF/GPU import, NPU performance,
Kodi installation and actual HDMI 3D cadence remain device-validation tasks.


### Kodi adapter checks (1.1.0)

Run `VP_KODI_DEVKIT=/path/to/kodi-dev-kit/include sh tests/run.sh` with
the devkit from the image. This also builds the actual AM9Kodi adapter and
calls it through Kodi's C function table with simulated settings and display.
The tests cover 48 and 60 Hz, the strict 30 fps input ceiling, HDR rejection,
per-eye width, NV12 top/bottom input and reset. The graphics tests run on
EGL. Hardware performance and HDMI output require the target device.

Every 240 inputs, `AM9 input` reports direct planar mappings, CPU copies,
copied MiB and failures. Repacked inputs and software pictures reuse idle
storage. The engine's `target` is a request. Compare it with the host's
`Video processor` and `AML DRM` counters.
