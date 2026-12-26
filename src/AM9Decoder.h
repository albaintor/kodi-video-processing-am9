// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
/*
 * 3D MVC in software, for the streams that the hardware refuses. It is a decoder of Kodi's own
 * interface for them, which gives both views side by side.
 */
#include "AM9MVC.h"

#include <kodi/General.h>
#include <kodi/addon-instance/VideoCodec.h>

#include <cmath>
#include <cstdint>
#include <cstring>

class ATTR_DLL_LOCAL CDecoder : public kodi::addon::CInstanceVideoCodec
{
public:
  using CInstanceVideoCodec::CInstanceVideoCodec;

  bool Open(const kodi::addon::VideoCodecInitdata& data) override
  {
    if (data.GetCodecType() != VIDEOCODEC_H264)
      return false;
    const uint8_t* extra = data.GetExtraData();
    const unsigned int size = data.GetExtraDataSize();
    // A configuration record starts with its version, a byte stream with zeros
    const bool annex = !extra || size < 7 || extra[0] != 1;
    m_opened = m_decoder.Open(extra, size, annex);
    kodi::Log(m_opened ? ADDON_LOG_INFO : ADDON_LOG_WARNING, "3D MVC decoder %ux%u %s: %s",
              data.GetWidth(), data.GetHeight(), annex ? "Annex B" : "avcC",
              m_opened ? "opened" : "not available");
    return m_opened;
  }

  bool AddData(const DEMUX_PACKET& packet) override
  {
    if (m_ended)
      Reset();
    if (packet.iSize > 0 &&
        !m_decoder.Feed(packet.pData, packet.iSize,
                        packet.pts == STREAM_NOPTS_VALUE ? INT64_MIN : std::llround(packet.pts)))
      kodi::Log(ADDON_LOG_ERROR, "3D MVC decoder: damaged packet of %d bytes", packet.iSize);
    return true;
  }

  VIDEOCODEC_RETVAL GetPicture(VIDEOCODEC_PICTURE& picture) override
  {
    // Kodi asks until the end, whatever happens
    if (!m_opened)
      return VC_EOF;
    if ((picture.flags & VIDEOCODEC_PICTURE_FLAG_DRAIN) && !m_ended)
    {
      m_ended = true;
      if (!m_decoder.End())
        return VC_ERROR;
    }

    for (; !m_decoder.ready.empty(); m_decoder.Pop())
    {
      const auto& frame = m_decoder.ready.front();
      const int w = frame.width_Y;
      const int h = frame.height_Y;
      const int second = AM9::ViewIndex(frame, 1, false);
      if (w < 32 || h < 32 || w > 1920 || h > 1088 || w % 2 || h % 2 || frame.bit_depth_Y != 8 ||
          frame.bit_depth_C != 8 || frame.width_C * 2 != w || frame.height_C * 2 != h ||
          frame.stride_Y < w || frame.stride_C < w / 2 || second < 0)
        continue;

      picture.videoFormat = VIDEOCODEC_FORMAT_YV12;
      picture.width = 2 * w;
      picture.height = h;
      picture.stride[0] = 2 * w;
      picture.stride[1] = picture.stride[2] = w;
      picture.planeOffsets[0] = 0;
      picture.planeOffsets[1] = 2 * w * h;
      picture.planeOffsets[2] = picture.planeOffsets[1] + w * h / 2;
      picture.decodedDataSize = 3 * w * h;
      if (!GetFrameBuffer(picture))
      {
        m_decoder.Pop();
        return VC_ERROR;
      }

      for (int p = 0; p < 3; ++p)
      {
        const int length = p ? w / 2 : w;
        const int stride = p ? frame.stride_C : frame.stride_Y;
        uint8_t* to = picture.decodedData + picture.planeOffsets[p];
        for (int y = 0; y < (p ? h / 2 : h); ++y)
          for (const int view : {0, second})
          {
            std::memcpy(to, frame.views[view].planes[p] + static_cast<ptrdiff_t>(y) * stride,
                        length);
            to += length;
          }
      }

      picture.pts = frame.views[0].pts != INT64_MIN ? frame.views[0].pts : frame.views[second].pts;
      if (picture.pts == INT64_MIN)
        picture.pts = static_cast<int64_t>(STREAM_NOPTS_VALUE);
      m_decoder.Pop();

      ++(second ? m_pairs : m_single);
      if (m_pairs + m_single == 1 || (m_pairs + m_single) % 1440 == 0)
        kodi::Log(ADDON_LOG_INFO, "3D MVC decoder: %u pairs, %u with one view", m_pairs, m_single);
      return VC_PICTURE;
    }
    return m_ended ? VC_EOF : VC_BUFFER;
  }

  const char* GetName() override { return "edge264-mvc"; }

  void Reset() override
  {
    m_decoder.Reset();
    m_ended = false;
  }

private:
  AM9::MVC m_decoder;
  bool m_opened{false};
  bool m_ended{false};
  unsigned int m_pairs{0};
  unsigned int m_single{0};
};
