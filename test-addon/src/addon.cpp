// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Test add-on for the video processor interface of Kodi. It shows that the
 * pictures arrive, in memory and as textures, and that size, rate and color of
 * the output are taken into account. It is not meant to look good.
 */
#include "graphics.h"

#include <kodi/General.h>
#include <kodi/addon-instance/VideoProcessor.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdlib>
#include <deque>
#include <mutex>
#include <string>
#include <thread>

namespace
{
double Milliseconds()
{
  using namespace std::chrono;
  return duration<double, std::milli>(steady_clock::now().time_since_epoch()).count();
}
} // namespace

class ATTR_DLL_LOCAL CProcessor : public kodi::addon::CInstanceVideoProcessor
{
public:
  using CInstanceVideoProcessor::CInstanceVideoProcessor;

  ~CProcessor() override
  {
    {
      std::lock_guard<std::mutex> lock(m_mutex);
      m_stop = true;
    }
    m_wake.notify_all();
    if (m_worker.joinable())
      m_worker.join();
  }

  bool Open(const VIDEO_PROCESSOR_STREAM& stream, VIDEO_PROCESSOR_OUTPUT& output) override
  {
    const VIDEO_PROCESSOR_FORMAT& input = stream.input;
    const VIDEO_PROCESSOR_COLOR& color = input.color;
    const VIDEO_PROCESSOR_DISPLAY& display = stream.display;
    kodi::Log(ADDON_LOG_INFO,
              "add-on %u of the chain: source %s (%zu bytes of extra data) %ux%u, %u bit %s, "
              "%.3f fps, 3D %d, matrix %d, range %d, primaries %d, transfer %d, %.4f to %.0f cd/m2, "
              "MaxCLL %u, MaxFALL %u",
              stream.index + 1, stream.codec, stream.extra_data_size, input.width, input.height,
              stream.bit_depth,
              stream.layout == VIDEO_PROCESSOR_LAYOUT_PLANAR ? "planar" : "semi-planar", input.fps,
              input.stereo, color.space, color.range, color.primaries, color.transfer,
              color.mastering.luminance_min, color.mastering.luminance_max, color.max_cll,
              color.max_fall);
    kodi::Log(ADDON_LOG_INFO,
              "decoded %ux%u at %.3f fps; display %ux%u at %.3f Hz, HDR %s, %.4f to %.0f cd/m2, "
              "average %.0f",
              stream.decoded.width, stream.decoded.height, stream.decoded.fps, display.width,
              display.height, display.fps, display.hdr ? "yes" : "no", display.min_luminance,
              display.max_luminance, display.max_average_luminance);
#if defined(_WIN32)
    if (stream.graphics != VIDEO_PROCESSOR_GRAPHICS_D3D11)
#else
    if (stream.graphics != VIDEO_PROCESSOR_GRAPHICS_GLES)
#endif
    {
      kodi::Log(ADDON_LOG_ERROR, "graphics system %d is not supported", stream.graphics);
      return false;
    }

    m_stream = stream;
    m_mode = kodi::addon::GetSettingInt("mode", INTERPOLATION);
    m_marker = kodi::addon::GetSettingBoolean("marker", true);
    m_split = kodi::addon::GetSettingBoolean("split", false);
    m_hlg = color.transfer == INPUTSTREAM_COLORTRC_ARIB_STD_B67;

    if (m_mode == INTERPOLATION && input.fps > 0.0)
    {
      if (input.fps != stream.decoded.fps)
      {
        kodi::Log(ADDON_LOG_INFO, "interpolation: an add-on before has changed the rate");
        return false;
      }
      const bool ntsc = std::fabs(input.fps * 1.001 - std::round(input.fps * 1.001)) < 0.002;
      output.format.fps = kodi::addon::GetSettingInt("rate", 0) == 0
                              ? 2.0 * input.fps
                              : (ntsc ? 60000.0 / 1001.0 : 60.0);
    }
    if (m_mode == UPSCALING && display.width > input.width && display.height > input.height)
    {
      const double factor = std::min(double(display.width) / input.width,
                                     double(display.height) / input.height);
      output.format.width = unsigned(input.width * factor) & ~1u;
      output.format.height = unsigned(input.height * factor) & ~1u;
    }
    if (m_mode == TONE_MAPPING)
    {
      if (color.transfer != INPUTSTREAM_COLORTRC_SMPTE2084 && !m_hlg)
      {
        kodi::Log(ADDON_LOG_INFO, "tone mapping: the source is not HDR");
        return false;
      }
      VIDEO_PROCESSOR_COLOR mapped = {};
      mapped.space = INPUTSTREAM_COLORSPACE_BT709;
      mapped.range = color.range;
      mapped.primaries = INPUTSTREAM_COLORPRIMARY_BT709;
      mapped.transfer = INPUTSTREAM_COLORTRC_BT709;
      output.format.color = mapped;
    }
    output.prefetch = 3;
    m_output = output;
    kodi::Log(ADDON_LOG_INFO,
              "mode %d, output %ux%u, %.3f fps, transfer %d; Kodi would set the display to %.3f Hz",
              m_mode, output.format.width, output.format.height, output.format.fps,
              output.format.color.transfer,
              GetDisplayFps(output));
    m_worker = std::thread(&CProcessor::Work, this);
    return true;
  }

  void Reset() override
  {
    kodi::Log(ADDON_LOG_INFO, "reset");
    m_restart = true;
  }

  bool Decode(const VIDEO_PROCESSOR_PACKET& packet) override
  {
    ++m_packets;
    m_bytes += static_cast<unsigned long>(packet.size);
    return true;
  }

  bool Submit(const VIDEO_PROCESSOR_PICTURE& picture) override
  {
    // Read a few values to be sure that the memory is there
    const unsigned long sum = Sum(picture);
    const auto& luma = picture.planes[0];
    if (!m_submitted++)
      kodi::Log(ADDON_LOG_INFO, "first picture in memory: CPU %s, stride %d, DMA-BUF %s, modifier %llx",
                luma.data ? "yes" : "no", luma.stride, luma.dma_fd >= 0 ? "yes" : "no",
                static_cast<unsigned long long>(luma.dma_modifier));
    m_sum += sum;

    // Every fourth one is read again later, as a neural engine would do
    if (!luma.data || m_submitted % 4 != 0)
      return false;
    {
      std::lock_guard<std::mutex> lock(m_mutex);
      m_later.push_back({picture, sum});
    }
    m_wake.notify_all();
    return true;
  }

  bool Render(const VIDEO_PROCESSOR_TEXTURES& current,
              const VIDEO_PROCESSOR_TEXTURES* next,
              double position,
              VIDEO_PROCESSOR_TEXTURES& output) override
  {
    const double start = Milliseconds();
    const bool rendered = m_mode != ORIGINAL && Draw(current, next, position, output.planes);
    Report(current, next, position, Milliseconds() - start);
    return rendered;
  }

  void ReleaseGraphics() override
  {
    kodi::Log(ADDON_LOG_INFO, "release graphics");
    m_graphics.reset();
    m_failed = false;
  }

private:
  unsigned long Sum(const VIDEO_PROCESSOR_PICTURE& picture) const
  {
    const auto& luma = picture.planes[0];
    unsigned long sum = 0;
    if (luma.data)
      for (unsigned int i = 0; i < 64; ++i)
        sum += luma.data[size_t(luma.stride) * (m_stream.decoded.height * i / 64) + luma.stride / 128 * i +
                         (m_stream.bit_depth > 8 ? 1 : 0)];
    return sum;
  }

  void Work()
  {
    std::unique_lock<std::mutex> lock(m_mutex);
    while (true)
    {
      m_wake.wait(lock, [this] { return m_stop || !m_later.empty(); });
      if (m_later.empty())
        return;
      const Later later = m_later.front();
      m_later.pop_front();
      lock.unlock();
      std::this_thread::sleep_for(std::chrono::milliseconds(120));
      ++m_kept;
      if (Sum(later.picture) != later.sum)
        ++m_changed;
      ReleasePicture(later.picture.id);
      lock.lock();
    }
  }

  bool Draw(const VIDEO_PROCESSOR_TEXTURES& current,
            const VIDEO_PROCESSOR_TEXTURES* next,
            double position,
            uintptr_t* output)
  {
    if (!m_graphics && !m_failed)
    {
      m_graphics = CreateGraphics(m_stream, m_output);
      m_failed = !m_graphics;
      m_restart = true;
    }
    if (!m_graphics)
      return false;

    Parameters p;
    p.scale = current.scale;
    p.position = float(position);
    p.paired = next ? 1.0f : 0.0f;
    p.semiPlanar = m_stream.layout == VIDEO_PROCESSOR_LAYOUT_SEMI_PLANAR ? 1.0f : 0.0f;
    p.mode = float(m_mode);
    p.hlg = m_hlg ? 1.0f : 0.0f;
    p.split = m_split ? 1.0f : 0.0f;
    p.restart = m_restart.exchange(false) ? 1.0f : 0.0f;
    p.texel[0] = 1.0f / m_stream.input.width;
    p.texel[1] = 1.0f / m_stream.input.height;

    const float unit = float(1 << (m_stream.bit_depth - 8)) / float((1 << m_stream.bit_depth) - 1);
    const bool full = m_stream.input.color.range == INPUTSTREAM_COLORRANGE_FULLRANGE;
    p.range[0] = full ? 0.0f : 16 * unit;
    p.range[1] = full ? 1.0f : 219 * unit;
    p.range[2] = full ? 1.0f : 224 * unit;

    // One crossing takes two seconds
    const double time = current.pts + (next ? position * (next->pts - current.pts) : 0.0);
    if (m_marker)
      p.marker = float(std::fmod(std::fabs(time), 2e6) / 2e6);

    return m_graphics->Draw(current, next ? *next : current, p, output);
  }

  // One line every five seconds
  void Report(const VIDEO_PROCESSOR_TEXTURES& current,
              const VIDEO_PROCESSOR_TEXTURES* next,
              double position,
              double duration)
  {
    if (!m_rendered)
      kodi::Log(ADDON_LOG_INFO, "first picture rendered: id %llu, next %s, position %.2f, scale %.3f",
                static_cast<unsigned long long>(current.id), next ? "yes" : "no", position, current.scale);
    ++m_rendered;
    m_unpaired += next ? 0 : 1;
    m_duration += duration;
    m_longest = std::max(m_longest, duration);
    if (current.id < m_lastId)
      ++m_backwards;
    m_lastId = current.id;

    const double now = Milliseconds();
    if (m_since == 0.0)
      m_since = now;
    if (now - m_since < 5000.0)
      return;
    const double seconds = (now - m_since) / 1000.0;
    const unsigned long submitted = m_submitted;
    kodi::Log(ADDON_LOG_INFO,
              "%.1f outputs/s (expected %.1f), %.1f sources/s, single %lu, out of order %lu, "
              "CPU %.2f ms (max %.2f), luma sum %lu, packets %lu (%lu kB), kept %lu of which "
              "changed %lu",
              (m_rendered - m_renderedBefore) / seconds, m_output.format.fps,
              (submitted - m_submittedBefore) / seconds, m_unpaired, m_backwards,
              m_duration / double(m_rendered - m_renderedBefore), m_longest, m_sum.load(),
              m_packets.load(), m_bytes.load() / 1024, m_kept.load(), m_changed.load());
    m_renderedBefore = m_rendered;
    m_submittedBefore = submitted;
    m_unpaired = 0;
    m_duration = m_longest = 0.0;
    m_since = now;
  }

  VIDEO_PROCESSOR_STREAM m_stream{};
  VIDEO_PROCESSOR_OUTPUT m_output{};
  int m_mode{COPY};
  bool m_marker{true}, m_split{false}, m_hlg{false};

  std::unique_ptr<IGraphics> m_graphics;
  bool m_failed{false};
  std::atomic<bool> m_restart{true};

  struct Later
  {
    VIDEO_PROCESSOR_PICTURE picture;
    unsigned long sum;
  };
  std::thread m_worker;
  std::mutex m_mutex;
  std::condition_variable m_wake;
  std::deque<Later> m_later;
  bool m_stop{false};

  std::atomic<unsigned long> m_submitted{0}, m_sum{0}, m_packets{0}, m_bytes{0}, m_kept{0},
      m_changed{0};
  unsigned long m_rendered{0}, m_renderedBefore{0}, m_submittedBefore{0};
  unsigned long m_unpaired{0}, m_backwards{0};
  uint64_t m_lastId{0};
  double m_duration{0.0}, m_longest{0.0}, m_since{0.0};
};

class ATTR_DLL_LOCAL CTestAddon : public kodi::addon::CAddonBase
{
public:
  ADDON_STATUS CreateInstance(const kodi::addon::IInstanceInfo& instance,
                              KODI_ADDON_INSTANCE_HDL& hdl) override
  {
    if (!instance.IsType(ADDON_INSTANCE_VIDEOPROCESSOR))
      return ADDON_STATUS_NOT_IMPLEMENTED;
    hdl = new CProcessor(instance);
    return ADDON_STATUS_OK;
  }
};

ADDONCREATOR(CTestAddon)
