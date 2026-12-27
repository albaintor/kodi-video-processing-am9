// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * The engine behind the video processor interface of Kodi (kodi::addon::CInstanceVideoProcessor),
 * instead of the ABI 3 of the first AM9 images. Kodi gives one picture at a time, the engine takes
 * pairs: this keeps the last pictures and the motion fields prepared between them.
 */
#include "AM9Decoder.h"
#include "AM9Priority.h"
#include "AM9Repack.h"
#include "VideoProcessingAPI.h"

#include <kodi/General.h>
#include <kodi/addon-instance/VideoProcessor.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cerrno>
#include <cmath>
#include <cstring>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <vector>

#include <fcntl.h>
#include <linux/dma-buf.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

extern "C" const KODI_VP_API* kodi_video_processor_query(const KODI_VP_HOST* host) noexcept;
uint32_t AM9RenderHostTextures(void* context, const KODI_VP_RENDER_REQUEST* request,
                               KODI_VP_TEXTURES* textures, const uint32_t* current,
                               const uint32_t* future) noexcept;

namespace
{
void Log(uint32_t level, const char* message)
{
  kodi::Log(level == KODI_VP_ERROR     ? ADDON_LOG_ERROR
            : level == KODI_VP_WARNING ? ADDON_LOG_WARNING
                                       : ADDON_LOG_INFO,
            "%s", message);
}

const KODI_VP_API* Engine()
{
  static const KODI_VP_HOST host{KODI_VP_ABI_VERSION, sizeof(KODI_VP_HOST), Log};
  return kodi_video_processor_query(&host);
}

int32_t Setting(void*, const char* key, int32_t fallback)
{
  return kodi::addon::GetSettingInt(key, fallback);
}

// A buffer of the decoder. Kodi reuses a few of them, so they stay mapped.
struct Memory
{
  int fd{-1};
  size_t size{0};
  uint8_t* data{nullptr};

  explicit Memory(int source) : fd(fcntl(source, F_DUPFD_CLOEXEC, 0))
  {
    const off_t end = fd < 0 ? -1 : lseek(fd, 0, SEEK_END);
    void* map = end > 0 ? mmap(nullptr, end, PROT_READ, MAP_SHARED, fd, 0) : MAP_FAILED;
    if (map == MAP_FAILED)
      return;
    size = end;
    data = static_cast<uint8_t*>(map);
  }
  ~Memory()
  {
    if (data)
      munmap(data, size);
    if (fd >= 0)
      close(fd);
  }
  Memory(const Memory&) = delete;
  Memory& operator=(const Memory&) = delete;

  void Sync(bool begin) const
  {
    dma_buf_sync sync{};
    sync.flags = DMA_BUF_SYNC_READ | (begin ? DMA_BUF_SYNC_START : DMA_BUF_SYNC_END);
    while (ioctl(fd, DMA_BUF_IOCTL_SYNC, &sync) < 0 && errno == EINTR)
    {
    }
  }
};

struct Source
{
  double pts{0.0};
  std::shared_ptr<Memory> memory; // of a hardware decoder
  std::vector<uint8_t> copy; // of a software decoder, which only lends its planes, or repacked
  bool duplicate{false}; // both views are the same
  KODI_VP_FRAME frame{};

  static void Sync(void* source, uint32_t begin)
  {
    const auto& memory = static_cast<Source*>(source)->memory;
    if (memory)
      memory->Sync(begin != 0);
  }
};

struct Pair
{
  uint64_t current{0};
  uint64_t next{0};
  bool cut{false};
  uint32_t flags{0};
  uint32_t periods{1}; // of the source, more than one around a skipped picture
  const KODI_VP_API* engine{nullptr};
  KODI_VP_FIELD fields[KODI_VP_MAX_FIELDS]{};
  uint32_t count{0};

  ~Pair()
  {
    for (uint32_t i = 0; i < count; ++i)
      engine->field_release(fields[i].handle);
  }
};

constexpr size_t HISTORY = 14;

template<class Item>
void Keep(std::deque<std::shared_ptr<Item>>& items, std::shared_ptr<Item> item)
{
  // More than Kodi has between the decoder and the display: 16 outputs, two or more per picture
  items.push_back(std::move(item));
  if (items.size() > HISTORY)
    items.pop_front();
}

bool SameRate(double a, double b)
{
  return std::fabs(a - b) < 0.01;
}

// The size of the length in front of each unit of an H.264 packet, 0 for start codes
int LengthSize(const VIDEO_PROCESSOR_PACKET& packet)
{
  for (const int size : {4, 3, 2, 1})
  {
    size_t at = 0;
    while (at + size < packet.size)
    {
      size_t length = 0;
      for (int i = 0; i < size; ++i)
        length = length << 8 | packet.data[at + i];
      if (length == 0)
        break;
      at += size + length;
    }
    if (at == packet.size)
      return size;
  }
  return 0;
}
} // namespace

class ATTR_DLL_LOCAL CProcessor : public kodi::addon::CInstanceVideoProcessor
{
public:
  using CInstanceVideoProcessor::CInstanceVideoProcessor;

  ~CProcessor() override
  {
    m_pairs.clear();
    if (m_prepare)
      m_engine->prepare_destroy(m_prepare);
  }

  bool Open(const VIDEO_PROCESSOR_STREAM& stream, VIDEO_PROCESSOR_OUTPUT& output) override
  {
    const VIDEO_PROCESSOR_FORMAT& source = stream.decoded;
    if (!m_engine || stream.graphics != VIDEO_PROCESSOR_GRAPHICS_GLES ||
        stream.bit_depth != 8 || !std::isfinite(source.fps) || source.fps < 23.0 ||
        source.fps > 30.0 || source.color.transfer == INPUTSTREAM_COLORTRC_SMPTE2084 ||
        source.color.transfer == INPUTSTREAM_COLORTRC_ARIB_STD_B67 ||
        source.width > 3840 || source.height > 2176 ||
        (source.stereo == VIDEO_PROCESSOR_STEREO_TOP_BOTTOM && source.height % 4 != 0))
      return false;
    // The engine renders from the decoded pictures
    if (stream.index > 0)
    {
      kodi::Log(ADDON_LOG_WARNING, "AM9 MEMC has to be the first video processing add-on");
      return false;
    }

    m_originalFrames = access("/storage/.config/am9-original-frames", F_OK) == 0;
    m_useHostTextures = access("/storage/.config/am9-dmabuf-no-egl", F_OK) != 0 &&
                       access("/storage/.config/am9-no-host-textures", F_OK) != 0;
    m_layout.width = source.width;
    m_layout.height = source.height;
    m_layout.stacked = source.stereo == VIDEO_PROCESSOR_STEREO_TOP_BOTTOM;
    m_layout.joined = stream.layout == VIDEO_PROCESSOR_LAYOUT_SEMI_PLANAR;

    m_info = {};
    m_info.views = source.stereo == VIDEO_PROCESSOR_STEREO_NONE ? 1 : 2;
    m_info.layout = m_info.views == 2 ? KODI_VP_LAYOUT_SBS : KODI_VP_LAYOUT_MONO;
    m_info.source_fps = source.fps;
    m_info.format = KODI_VP_I420;
    m_info.width = m_layout.EngineWidth();
    m_info.height = m_layout.EngineHeight();

    const KODI_VP_SETTINGS settings{nullptr, Setting};
    KODI_VP_CONFIGURATION configuration{};
    if (!m_engine->configure(&m_info, &settings, &configuration))
      return false;
    m_info.quality = configuration.quality;
    m_info.target_fps = ChooseRate(configuration, output);

    m_prepare = m_engine->prepare_create(&m_info);
    if (!m_prepare)
      return false;
    m_async = m_engine->prepare_async(m_prepare) != 0;
    m_interval = STREAM_TIME_BASE / m_info.target_fps;
    m_period = STREAM_TIME_BASE / m_info.source_fps;
    output.format.fps = m_info.target_fps;
    // The decoder is barely fast enough for two views, and the neural engine needs some time
    output.prefetch = m_info.views == 2 ? 6 : m_async ? 2 : 0;
    kodi::Log(ADDON_LOG_INFO, "AM9 MEMC source=%.3f target=%.3f views=%u per-eye=%ux%u",
              source.fps, output.format.fps, m_info.views, m_info.width / m_info.views, m_info.height);
    if (m_info.views != 2)
      m_priority.Release();
    else if (m_priority.Raise())
      kodi::Log(ADDON_LOG_INFO, "3D: the decoder goes first in the memory");

    static std::atomic<uint64_t> streams{0};
    m_streamId = ++streams;
    return true;
  }

  void Reset() override
  {
    m_engine->prepare_reset(m_prepare);
    m_last.reset();
    m_memory.clear();
    m_lengthSize = -1;
    m_skipped = m_disposable = m_observed = 0;
    m_ahead = 0;
    m_lastSubmit = {};
    {
      std::lock_guard<std::mutex> lock(m_mutex);
      m_pairs.clear();
      m_sources.clear();
    }
    m_firstPts = STREAM_NOPTS_VALUE;
    m_shownPts = STREAM_NOPTS_VALUE;
  }

  bool Decode(const VIDEO_PROCESSOR_PACKET& packet) override
  {
    if (m_info.views != 2)
      return true;

    // The engine follows all packets, to find those that neither view refers to
    if (m_lengthSize < 0)
      m_lengthSize = LengthSize(packet);
    const bool disposable =
        m_engine->packet_disposable(m_prepare, packet.data, packet.size, m_lengthSize) != 0;
    if (packet.pts == STREAM_NOPTS_VALUE)
      return true;
    if (m_firstPts == STREAM_NOPTS_VALUE)
      m_firstPts = packet.pts;
    m_disposable += disposable;

    const double newest = m_last ? m_last->pts : m_firstPts;
    if (!disposable ||
        !m_engine->skip_packet(m_prepare, packet.pts, newest, GetAhead(), m_period))
      return true;
    ++m_skipped;
    return false;
  }

  bool Submit(const VIDEO_PROCESSOR_PICTURE& picture) override
  {
    if (m_info.views == 2)
      Observe();

    std::shared_ptr<Source> last = std::move(m_last);
    std::shared_ptr<Source> source = Import(picture);
    if (!source)
    {
      if (++m_failed == 1)
        kodi::Log(ADDON_LOG_WARNING, "AM9 MEMC source import failed, using original picture");
      return false;
    }
    if (++m_received == 240)
    {
      kodi::Log(ADDON_LOG_INFO, "AM9 input direct=%u copied=%u copy=%.2f MiB failed=%u",
                m_received - m_copied, m_copied, double(m_copyBytes) / 1048576.0, m_failed);
      m_received = m_copied = m_failed = 0;
      m_copyBytes = 0;
    }
    m_last = source;

    // Kodi shows pictures alone around a gap, unless one was skipped there
    const double duration = last ? source->pts - last->pts : 0.0;
    const bool skipped = last && m_engine->skipped_between(m_prepare, last->pts, source->pts);
    std::shared_ptr<Pair> pair;
    if (duration > m_period * 0.5 && duration < m_period * (skipped ? 2.6 : 1.6))
      pair = Prepare(*last, *source);
    else
      m_nextPts = source->pts;

    std::lock_guard<std::mutex> lock(m_mutex);
    Keep(m_sources, std::move(source));
    if (pair)
      Keep(m_pairs, std::move(pair));
    return false; // the memory stays mapped, and Kodi keeps the picture until it was rendered
  }

  bool Render(const VIDEO_PROCESSOR_TEXTURES& current,
              const VIDEO_PROCESSOR_TEXTURES* next,
              double position,
              VIDEO_PROCESSOR_TEXTURES& output) override
  {
    m_shownPts = current.pts + (next ? position * (next->pts - current.pts) : 0.0);
    if (!next || m_originalFrames)
      return false;

    std::shared_ptr<Source> first;
    std::shared_ptr<Source> second;
    std::shared_ptr<Pair> pair;
    {
      std::lock_guard<std::mutex> lock(m_mutex);
      for (const auto& source : m_sources)
      {
        if (source->frame.serial == current.id)
          first = source;
        if (source->frame.serial == next->id)
          second = source;
      }
      for (const auto& candidate : m_pairs)
        if (candidate->current == current.id && candidate->next == next->id)
          pair = candidate;
    }
    if (!first || !second || !pair)
      return false;
    if (!m_render)
      m_render = m_engine->render_create();
    if (!m_render)
      return false;

    KODI_VP_RENDER_REQUEST request{};
    request.pair = Describe(*first, *second);
    request.pair.flags = pair->flags;
    if (pair->cut)
      request.pair.flags |= KODI_VP_SCENE_CUT;
    if (m_async)
      request.pair.flags |= KODI_VP_PREPARED;
    request.stream_id = m_streamId;
    request.output_id = request.presentation_id = ++m_outputId;
    request.target_fps = m_info.target_fps;
    // The API predicts a mode at Open. Only Kodi observes the applied mode.
    const bool clocked = (pair->flags & KODI_VP_DISPLAY_CLOCKED) != 0;
    request.phase = pair->cut && !clocked ? 0.0f : static_cast<float>(std::clamp(position, 0.0, 1.0));
    if (clocked && request.phase >= 0.999f)
      request.pair.flags |= KODI_VP_HELD;
    request.eye = KODI_VP_MONO;
    // Only the unmodified planar SBS DMA path has exactly the same texture
    // layout and sample scale as the module's source representation.
    uint32_t currentTextures[3]{}, futureTextures[3]{};
    if (clocked && m_useHostTextures && !m_layout.Differs() &&
        first->memory && second->memory && current.scale == 1.0f && next->scale == 1.0f)
    {
      for (int i = 0; i < 3; ++i)
      {
        currentTextures[i] = static_cast<uint32_t>(current.planes[i]);
        futureTextures[i] = static_cast<uint32_t>(next->planes[i]);
      }
      if (!m_reportHostTextures)
      {
        kodi::Log(ADDON_LOG_INFO, "AM9 MVC using Kodi's planar GLES textures (single DMA-BUF import)");
        m_reportHostTextures = true;
      }
    }
    request.film_steps = m_repeat ? 2 * pair->periods : 0;
    if (request.phase > 0.025f)
    {
      for (uint32_t i = 0; i < pair->count && !request.prepared_field; ++i)
        if (!pair->fields[i].exact || std::fabs(pair->fields[i].phase - request.phase) < 1e-3f)
          request.prepared_field = pair->fields[i].handle;
    }

    KODI_VP_TEXTURES textures{};
    if (!AM9RenderHostTextures(m_render, &request, &textures, currentTextures, futureTextures) ||
        textures.layout != m_info.layout)
      return false;
    if (m_layout.Differs())
    {
      if (m_repack.Run(m_layout, textures.ids, output.planes))
        return true;
      if (!m_repack.error.empty())
        kodi::Log(ADDON_LOG_ERROR, "repacking failed: %s", m_repack.error.c_str());
      m_repack.error.clear();
      return false;
    }
    std::copy_n(textures.ids, 3, output.planes);
    return true;
  }

  void ReleaseGraphics() override
  {
    if (m_render)
      m_engine->render_destroy(m_render);
    m_render = nullptr;
    m_repack.Clear();
  }

private:
  double ChooseRate(const KODI_VP_CONFIGURATION& configuration, VIDEO_PROCESSOR_OUTPUT output)
  {
    const double wanted = configuration.preferred_fps;
    const double usual = configuration.fallback_fps;
    static std::atomic<bool> notified{false};
    output.format.fps = wanted;
    if (SameRate(wanted, usual) || SameRate(GetDisplayFps(output), wanted))
    {
      notified = false;
      return wanted;
    }

    // Twice the rate of a film, with each picture shown for as long as usual at 60 Hz
    output.format.fps = usual;
    m_repeat = configuration.repeat_fallback && SameRate(GetDisplayFps(output), usual);
    kodi::Log(ADDON_LOG_WARNING, "no display mode for %.3f fps, using %.3f%s", wanted, usual,
              m_repeat ? " with repeated pictures" : "");
    if (!m_repeat && configuration.notify_fallback && !notified.exchange(true))
      kodi::QueueFormattedNotification(QUEUE_WARNING,
                                       kodi::addon::GetLocalizedString(30012).c_str(), wanted);
    return usual;
  }

  // How far the decoder is ahead of the display
  double GetAhead() const
  {
    const double shown = m_shownPts;
    const double ahead =
        shown != STREAM_NOPTS_VALUE && m_last ? m_last->pts - shown : 5.0 * m_period;
    // The display still has the pictures of before a seek
    return std::fabs(ahead) < 2.0 * STREAM_TIME_BASE ? ahead : 5.0 * m_period;
  }

  void Observe()
  {
    const auto now = std::chrono::steady_clock::now();
    const double interval =
        std::chrono::duration<double, std::micro>(now - m_lastSubmit).count();
    m_lastSubmit = now;
    // Far enough ahead, it waits for the display instead of the other way round
    const double ahead = GetAhead();
    if (m_last && interval < STREAM_TIME_BASE / 2)
      m_engine->observe_decode(m_prepare, interval, ahead < 5.0 * m_period, m_period);

    m_ahead += ahead;
    if (++m_observed < 240)
      return;
    kodi::Log(ADDON_LOG_INFO, "3D: skipped %u of %u disposable, ahead %.0f ms, decoding %.1f ms",
              m_skipped, m_disposable, m_ahead / m_observed / 1000.0,
              m_engine->decode_pace(m_prepare) / 1000.0);
    m_skipped = m_disposable = m_observed = 0;
    m_ahead = 0.0;
  }

  std::shared_ptr<Source> Import(const VIDEO_PROCESSOR_PICTURE& picture)
  {
    // Recycle only an evicted, idle CPU buffer. Render may still own the oldest one.
    auto source = std::make_shared<Source>();
    if (m_layout.Differs() || picture.planes[0].dma_fd < 0)
    {
      std::lock_guard<std::mutex> lock(m_mutex);
      if (m_sources.size() >= HISTORY && m_sources.front().use_count() == 1)
      {
        source->copy.swap(m_sources.front()->copy);
        m_sources.pop_front();
      }
    }
    source->pts = picture.pts;
    source->frame.serial = picture.id;
    source->frame.buffer = source.get();
    source->frame.sync_cpu = Source::Sync;

    const auto& planes = picture.planes;
    const int count = m_layout.joined ? 2 : 3;
    if (planes[0].dma_fd >= 0)
    {
      struct stat status = {};
      if (planes[0].dma_modifier != 0 || fstat(planes[0].dma_fd, &status) != 0)
        return nullptr;
      auto& memory = m_memory[status.st_ino];
      if (!memory)
        memory = std::make_shared<Memory>(planes[0].dma_fd);
      const uint8_t* data[3] = {};
      int strides[3] = {};
      for (int i = 0; i < count; ++i)
      {
        const size_t rows = m_layout.height >> (i ? 1 : 0);
        if (!memory->data || planes[i].dma_fd != planes[0].dma_fd || planes[i].dma_modifier != 0 ||
            planes[i].stride < (i && !m_layout.joined ? m_layout.width / 2 : m_layout.width) ||
            planes[i].dma_offset + planes[i].stride * rows > memory->size)
          return nullptr;
        data[i] = memory->data + planes[i].dma_offset;
        strides[i] = planes[i].stride;
        source->frame.planes[i] = {data[i], strides[i], memory->fd, planes[i].dma_offset};
      }
      if (!m_layout.Differs())
      {
        source->memory = memory;
        return source;
      }
      memory->Sync(true);
      Copy(*source, data, strides);
      memory->Sync(false);
      return source;
    }

    const uint8_t* const data[3] = {planes[0].data, planes[1].data, planes[2].data};
    const int strides[3] = {planes[0].stride, planes[1].stride, planes[2].stride};
    for (int i = 0; i < count; ++i)
      if (!data[i] || std::abs(int64_t(strides[i])) < (i && !m_layout.joined ? m_layout.width / 2 : m_layout.width))
        return nullptr;
    Copy(*source, data, strides);
    return source;
  }

  void Copy(Source& source, const uint8_t* const (&data)[3], const int (&strides)[3])
  {
    const int width = m_info.width;
    const int height = m_info.height;
    source.copy.resize(static_cast<size_t>(width) * height * 3 / 2);
    ++m_copied;
    m_copyBytes += source.copy.size();
    uint8_t* const to = source.copy.data();
    AM9::Unpack(m_layout, data, strides, to);
    source.frame.planes[0] = {to, width, -1, 0};
    source.frame.planes[1] = {to + static_cast<size_t>(width) * height, width / 2, -1, 0};
    source.frame.planes[2] = {source.frame.planes[1].data + static_cast<size_t>(width) * height / 4,
                              width / 2, -1, 0};

    // The motion of one view is enough when a decoder had to repeat it
    source.duplicate = m_info.views == 2;
    for (int y = 0; y < height && source.duplicate; y += 24)
      source.duplicate =
          std::memcmp(to + static_cast<size_t>(y) * width,
                      to + static_cast<size_t>(y) * width + width / 2, width / 2) == 0;
  }

  KODI_VP_PAIR Describe(const Source& current, const Source& next) const
  {
    KODI_VP_PAIR pair{};
    pair.current = current.frame;
    pair.future = next.frame;
    pair.format = m_info.format;
    pair.width = m_info.width;
    pair.height = m_info.height;
    pair.views = m_info.views;
    pair.layout = pair.presentation_layout = m_info.layout;
    pair.quality = m_info.quality;
    return pair;
  }

  std::shared_ptr<Pair> Prepare(Source& current, Source& next)
  {
    auto pair = std::make_shared<Pair>();
    pair->engine = m_engine;
    pair->current = current.frame.serial;
    pair->next = next.frame.serial;
    pair->periods = std::max(1L, std::lround((next.pts - current.pts) / m_period));
    const bool duplicate = current.duplicate && next.duplicate;
    if (duplicate)
      pair->flags |= KODI_VP_DUPLICATE_VIEW;
    // Two full views from the hardware. The engine then refines the motion on the pictures.
    if (m_info.views == 2 && m_info.width > 1920 && next.memory)
      pair->flags |= KODI_VP_DISPLAY_CLOCKED;

    KODI_VP_PREPARE_REQUEST request{};
    request.pair = Describe(current, next);
    request.pair.flags = pair->flags;
    request.next_pts_us = m_nextPts;
    request.interval_us = m_interval;
    request.start_pts_us = current.pts;
    request.end_pts_us = next.pts;

    // The engine keeps what it needs of the current picture from when it was the next one
    const bool read =
        !m_engine->prepare_reuses(m_prepare, pair->current, duplicate ? 1 : m_info.views);
    if (read)
      Source::Sync(&current, 1);
    Source::Sync(&next, 1);
    pair->cut = m_engine->prepare_cut(m_prepare, &request.pair) != 0;
    if (m_async && !pair->cut)
      pair->count = m_engine->prepare_submit(m_prepare, &request, pair->fields);
    Source::Sync(&next, 0);
    if (read)
      Source::Sync(&current, 0);

    // Matroska rounds timestamps to the millisecond
    while (m_nextPts < next.pts - 1000.0)
      m_nextPts += m_interval;
    return pair;
  }

  const KODI_VP_API* const m_engine{Engine()};
  KODI_VP_STREAM_INFO m_info{};
  AM9::Layout m_layout;
  AM9::DecoderPriority m_priority;
  uint64_t m_streamId{0};
  bool m_async{false};
  bool m_originalFrames{false};
  bool m_useHostTextures{true};
  bool m_reportHostTextures{false};
  bool m_repeat{false}; // show each picture of twice the rate of a film for longer
  double m_interval{0.0};
  double m_period{0.0}; // of the source

  unsigned m_received{}, m_copied{}, m_failed{};
  uint64_t m_copyBytes{};
  // decoder thread
  void* m_prepare{nullptr};
  std::map<ino_t, std::shared_ptr<Memory>> m_memory;
  std::shared_ptr<Source> m_last;
  double m_nextPts{0.0};
  int m_lengthSize{-1};
  double m_firstPts{STREAM_NOPTS_VALUE};
  std::chrono::steady_clock::time_point m_lastSubmit;
  unsigned int m_observed{0};
  unsigned int m_disposable{0};
  unsigned int m_skipped{0};
  double m_ahead{0.0};

  std::atomic<double> m_shownPts{STREAM_NOPTS_VALUE};
  std::mutex m_mutex;
  std::deque<std::shared_ptr<Source>> m_sources;
  std::deque<std::shared_ptr<Pair>> m_pairs;

  // render thread
  void* m_render{nullptr};
  AM9::Repack m_repack;
  uint64_t m_outputId{0};
};

class ATTR_DLL_LOCAL CAddon : public kodi::addon::CAddonBase
{
public:
  ADDON_STATUS CreateInstance(const kodi::addon::IInstanceInfo& instance,
                              KODI_ADDON_INSTANCE_HDL& hdl) override
  {
    if (instance.IsType(ADDON_INSTANCE_VIDEOPROCESSOR))
      hdl = new CProcessor(instance);
    else if (instance.IsType(ADDON_INSTANCE_VIDEOCODEC))
      hdl = new CDecoder(instance);
    else
      return ADDON_STATUS_NOT_IMPLEMENTED;
    return ADDON_STATUS_OK;
  }
};

ADDONCREATOR(CAddon)
