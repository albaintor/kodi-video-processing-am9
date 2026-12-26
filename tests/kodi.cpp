// SPDX-License-Identifier: GPL-2.0-or-later
// Drive the actual Kodi adapter through the devkit's C callbacks.
#include "../src/AM9Kodi.cpp"
#include <cassert>
#include <cstdio>

static int quality = 1;
static int cadence = 0;
static double display = 60.0;

int main()
{
  AddonGlobalInterface api{};
  AddonToKodiFuncTable_Addon host{};
  AddonToKodiFuncTable_kodi_addon settings{};
  api.toKodi = &host;
  host.kodi_addon = &settings;
  host.addon_log_msg = [](KODI_ADDON_BACKEND_HDL, int, const char*) {};
  settings.get_setting_int = [](KODI_ADDON_BACKEND_HDL, const char* name, int* value) {
    *value = std::strcmp(name, "cadence") == 0 ? cadence : quality;
    return true;
  };
  kodi::addon::CPrivateBase::m_interface = &api;

  VIDEO_PROCESSOR_STREAM s{};
  s.codec = "h264";
  s.graphics = VIDEO_PROCESSOR_GRAPHICS_GLES;
  s.layout = VIDEO_PROCESSOR_LAYOUT_PLANAR;
  s.bit_depth = 8;
  s.width = 1920;
  s.height = 1080;
  s.fps = 24;
  auto check = [&](double expected, bool submit = false) {
    KodiToAddonFuncTable_VideoProcessor calls{};
    AddonToKodiFuncTable_VideoProcessor callbacks{};
    callbacks.get_display_fps = [](KODI_HANDLE, const VIDEO_PROCESSOR_OUTPUT*) { return display; };
    AddonInstance_VideoProcessor processor{&callbacks, &calls};
    KODI_ADDON_INSTANCE_STRUCT instance{};
    KODI_ADDON_INSTANCE_FUNC functions{};
    instance.functions = &functions;
    instance.videoprocessor = &processor;
    kodi::addon::IInstanceInfo info(&instance);
    CProcessor addon(info);
    VIDEO_PROCESSOR_OUTPUT out{s.width, s.height, s.stereo, s.fps, s.color, 0};
    const bool opened = calls.open(&processor, &s, &out);
    assert(opened == (expected > 0));
    if (!opened)
      return;
    assert(std::abs(out.fps - expected) < .001);
    if (submit)
    {
      std::vector<uint8_t> pixels(s.width * s.height * 3 / 2, 128);
      VIDEO_PROCESSOR_PICTURE frame{};
      frame.planes[0] = {pixels.data(), int(s.width), -1, 0, 0};
      frame.planes[1] = {pixels.data() + s.width * s.height, int(s.width), -1, 0, 0};
      for (int i = 0; i < 32; ++i)
      {
        frame.id = i + 1;
        frame.pts = 1000000.0 * i / s.fps;
        assert(!calls.submit(&processor, &frame));
        if (i == 15)
          calls.reset(&processor);
      }
    }
    calls.reset(&processor);
  };
  quality = 0;
  check(0);
  quality = 1;
  check(60);
  cadence = 1;
  display = 48;
  check(48);
  display = 60;
  check(60);
  cadence = 0;
  for (double fps : {0., 22., 30.001, 48., 50., 60.})
  {
    s.fps = fps;
    check(0);
  }
  s.fps = 30000. / 1001;
  check(60000. / 1001);
  s.fps = 30;
  check(60);
  s.bit_depth = 10;
  check(0);
  s.bit_depth = 8;
  s.color.transfer = INPUTSTREAM_COLORTRC_SMPTE2084;
  check(0);
  s.color.transfer = INPUTSTREAM_COLORTRC_ARIB_STD_B67;
  check(0);
  s.color.transfer = INPUTSTREAM_COLORTRC_BT709;
  s.width = 3840;
  check(0);
  s.stereo = VIDEO_PROCESSOR_STEREO_LEFT_RIGHT;
  check(60);
  s.stereo = VIDEO_PROCESSOR_STEREO_TOP_BOTTOM;
  s.layout = VIDEO_PROCESSOR_LAYOUT_SEMI_PLANAR;
  s.width = 128;
  s.height = 128;
  check(60, true);
  std::puts("Kodi adapter: stream selection, cadence, submit and reset passed");
}
