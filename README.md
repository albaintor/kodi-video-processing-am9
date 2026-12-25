# AM9 video processing add-on for Kodi

Independent native GPU/NPU MEMC add-on for the experimental
[CoreELEC Kodi video processor API](https://github.com/albaintor/xbmc-corelec/tree/am9-video-processing-api).
The host and add-on have separate sources, releases and builds. API 2 is the
first prototype integrated with Kodi's add-on manager.

Kodi retains capture, source-pair timing, A/V sync, stereo GUI/subtitles and
HDMI composition. The module receives normalized I420 pairs (mono or two
horizontal views) and handles the interpolation engine, RIFE, optional ADLA
worker and motion alignment. It passes only buffer descriptors and texture
names across the ABI; no extra full-frame copies are introduced by it.
It cannot turn a duplicated base-eye fallback into true stereo.

## Install on the AM9

1. Build the experimental host in the CoreELEC integration branch
   [am9-video-processing-test](https://github.com/albaintor/CoreELEC/tree/am9-video-processing-test).
2. Build the add-on package independently for the target device (see the
   integration branch's build instructions).
3. In Kodi, enable unknown sources if necessary, open Add-ons > Install from
   zip file, and select the target platform ZIP. The archive has an
   `addon.xml` declaring `kodi.videoprocessor` and ABI dependency 2.0.0.
4. In Settings > Player > Videos, select the enabled processor if more than
   one is installed. Use the existing 2D/3D quality and cadence settings.
   Disable both quality settings for unmodified playback. Restart Kodi after
   updating a loaded binary; uninstall/update when playback is stopped.

The add-on can be rebuilt and versioned without recompiling Kodi as long as
the ABI is compatible. It requires the host's GE2D/MVC capture adapter for
AM9. The default source build does not bundle proprietary binaries. The CoreELEC
test package can opt in to bundling the identical ADLA SDK, wrapper and RIFE
models from its pinned runtime build directory (`VP_ADLA_ROOT`). The
Amlogic NPU driver remains a system dependency. The module prefers bundled
runtime/models when present and retains the current system paths otherwise.
For A/B tests against the old system implementation, create
`/storage/.config/am9-system-adla` and reopen playback.
The GPU and NPU model licenses are included; the SDK's redistribution rights
are still unresolved, so do not distribute the test ZIP without permission.

## Build standalone

Requires a C++17 compiler, CMake, fmt, GLES 3 and EGL development files.
For the AM9 use the CoreELEC target toolchain and pass the licensed RIFE model.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --target video-processing-am9-zip
```

The versioned ZIP contains the module and manifest. On a desktop host the
binary is not compatible with an ARM64 CoreELEC device. The shipped
`include/VideoProcessingAPI.h` is the frozen ABI 2 public SDK header from the
host; source builds need no Kodi checkout. The API is experimental.

Run `tests/run.sh` for actual GLES 2D/stereo rendering, ABI version checks,
module lifetime, invalid stream fallback and simulated asynchronous NPU
inference with distinct-eye reconstruction. The fake SDK is test-only.
Physical DMA-BUF import, NPU throughput, HDMI cadence and the patched Kodi UI
must still be tested on the actual device.
