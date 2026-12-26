// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * The engine behind the video processor interface of Kodi (kodi::addon::CInstanceVideoProcessor),
 * instead of the ABI 3 of the first AM9 images. Kodi gives one picture at a time, the engine takes
 * pairs: this keeps the last pictures and the motion fields prepared between them.
 */
#include "VideoProcessingAPI.h"

#include <kodi/General.h>
#include <kodi/addon-instance/VideoProcessor.h>

#include <algorithm>
#include <atomic>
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

// The engine asks for the rate of the display, which Kodi sets to the one of the output
std::atomic<double> outputFps{0.0};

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
  std::vector<uint8_t> copy; // or of a software decoder, which only lends its planes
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
  const KODI_VP_API* engine{nullptr};
  KODI_VP_FIELD fields[KODI_VP_MAX_FIELDS]{};
  uint32_t count{0};

  ~Pair()
  {
    for (uint32_t i = 0; i < count; ++i)
      engine->field_release(fields[i].handle);
  }
};

template<class Item>
void Keep(std::deque<std::shared_ptr<Item>>& items, std::shared_ptr<Item> item)
{
  // More than Kodi has between the decoder and the display
  constexpr size_t COUNT = 10;
  items.push_back(std::move(item));
  if (items.size() > COUNT)
    items.pop_front();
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
    if (!m_engine || stream.graphics != VIDEO_PROCESSOR_GRAPHICS_GLES ||
        stream.layout != VIDEO_PROCESSOR_LAYOUT_PLANAR || stream.bit_depth != 8 ||
        stream.stereo == VIDEO_PROCESSOR_STEREO_TOP_BOTTOM || stream.fps <= 0.0)
      return false;

    m_info = {};
    m_info.views = stream.stereo == VIDEO_PROCESSOR_STEREO_LEFT_RIGHT ? 2 : 1;
    m_info.layout = m_info.views == 2 ? KODI_VP_LAYOUT_SBS : KODI_VP_LAYOUT_MONO;
    m_info.source_fps = stream.fps;
    m_info.format = KODI_VP_I420;
    m_info.width = stream.width;
    m_info.height = stream.height;

    const KODI_VP_SETTINGS settings{nullptr, Setting};
    KODI_VP_CONFIGURATION configuration{};
    if (!m_engine->configure(&m_info, &settings, &configuration))
      return false;
    m_info.quality = configuration.quality;
    m_info.target_fps = configuration.preferred_fps;

    m_prepare = m_engine->prepare_create(&m_info);
    if (!m_prepare)
      return false;
    m_async = m_engine->prepare_async(m_prepare) != 0;
    m_interval = STREAM_TIME_BASE / m_info.target_fps;
    output.fps = m_info.target_fps;
    outputFps = m_info.target_fps;

    static std::atomic<uint64_t> streams{0};
    m_streamId = ++streams;
    return true;
  }

  void Reset() override
  {
    m_engine->prepare_reset(m_prepare);
    m_last.reset();
    m_memory.clear();
  }

  void Submit(const VIDEO_PROCESSOR_PICTURE& picture) override
  {
    std::shared_ptr<Source> last = std::move(m_last);
    std::shared_ptr<Source> source = Import(picture);
    if (!source)
      return;
    m_last = source;

    // The same rules as in Kodi, which shows pictures alone around a gap
    const double duration = last ? source->pts - last->pts : 0.0;
    const double expected = STREAM_TIME_BASE / m_info.source_fps;
    std::shared_ptr<Pair> pair;
    if (duration > expected * 0.5 && duration < expected * 1.6)
      pair = Prepare(*last, *source);
    else
      m_nextPts = source->pts;

    std::lock_guard<std::mutex> lock(m_mutex);
    Keep(m_sources, std::move(source));
    if (pair)
      Keep(m_pairs, std::move(pair));
  }

  bool Render(const VIDEO_PROCESSOR_TEXTURES& current,
              const VIDEO_PROCESSOR_TEXTURES* next,
              double position,
              uintptr_t* output) override
  {
    if (!next)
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
    if (pair->cut)
      request.pair.flags |= KODI_VP_SCENE_CUT;
    if (m_async)
      request.pair.flags |= KODI_VP_PREPARED;
    request.stream_id = m_streamId;
    request.output_id = request.presentation_id = ++m_outputId;
    request.target_fps = m_info.target_fps;
    request.display_fps = []() -> double { return outputFps; };
    request.phase = pair->cut ? 0.0f : static_cast<float>(std::clamp(position, 0.0, 1.0));
    request.eye = KODI_VP_MONO;
    if (request.phase > 0.025f)
    {
      for (uint32_t i = 0; i < pair->count && !request.prepared_field; ++i)
        if (!pair->fields[i].exact || std::fabs(pair->fields[i].phase - request.phase) < 1e-3f)
          request.prepared_field = pair->fields[i].handle;
    }

    KODI_VP_TEXTURES textures{};
    if (!m_engine->render(m_render, &request, &textures) || textures.layout != m_info.layout)
      return false;
    std::copy_n(textures.ids, 3, output);
    return true;
  }

  void ReleaseGraphics() override
  {
    if (m_render)
      m_engine->render_destroy(m_render);
    m_render = nullptr;
  }

private:
  std::shared_ptr<Source> Import(const VIDEO_PROCESSOR_PICTURE& picture)
  {
    auto source = std::make_shared<Source>();
    source->pts = picture.pts;
    source->frame.serial = picture.id;
    source->frame.buffer = source.get();
    source->frame.sync_cpu = Source::Sync;

    const auto& planes = picture.planes;
    if (planes[0].dma_fd >= 0)
    {
      struct stat status = {};
      if (planes[0].dma_modifier != 0 || fstat(planes[0].dma_fd, &status) != 0)
        return nullptr;
      auto& memory = m_memory[status.st_ino];
      if (!memory)
        memory = std::make_shared<Memory>(planes[0].dma_fd);
      source->memory = memory;
      for (int i = 0; i < 3; ++i)
      {
        const size_t rows = m_info.height >> (i ? 1 : 0);
        if (!memory->data || planes[i].dma_fd != planes[0].dma_fd || planes[i].stride <= 0 ||
            planes[i].dma_offset + planes[i].stride * rows > memory->size)
          return nullptr;
        source->frame.planes[i] = {memory->data + planes[i].dma_offset, planes[i].stride,
                                   memory->fd, planes[i].dma_offset};
      }
      return source;
    }

    source->copy.resize(static_cast<size_t>(m_info.width) * m_info.height * 3 / 2);
    uint8_t* to = source->copy.data();
    for (int i = 0; i < 3; ++i)
    {
      const int width = m_info.width >> (i ? 1 : 0);
      const int rows = m_info.height >> (i ? 1 : 0);
      if (!planes[i].data)
        return nullptr;
      source->frame.planes[i] = {to, width, -1, 0};
      for (int y = 0; y < rows; ++y, to += width)
        std::memcpy(to, planes[i].data + static_cast<ptrdiff_t>(y) * planes[i].stride, width);
    }
    return source;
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

    KODI_VP_PREPARE_REQUEST request{};
    request.pair = Describe(current, next);
    request.next_pts_us = m_nextPts;
    request.interval_us = m_interval;
    request.start_pts_us = current.pts;
    request.end_pts_us = next.pts;

    // The engine keeps what it needs of the current picture from when it was the next one
    const bool read = !m_engine->prepare_reuses(m_prepare, pair->current, m_info.views);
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
  uint64_t m_streamId{0};
  bool m_async{false};
  double m_interval{0.0};

  // decoder thread
  void* m_prepare{nullptr};
  std::map<ino_t, std::shared_ptr<Memory>> m_memory;
  std::shared_ptr<Source> m_last;
  double m_nextPts{0.0};

  std::mutex m_mutex;
  std::deque<std::shared_ptr<Source>> m_sources;
  std::deque<std::shared_ptr<Pair>> m_pairs;

  // render thread
  void* m_render{nullptr};
  uint64_t m_outputId{0};
};

class ATTR_DLL_LOCAL CAddon : public kodi::addon::CAddonBase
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

ADDONCREATOR(CAddon)
