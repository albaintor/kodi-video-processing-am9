// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

namespace AM9
{
// Quantize the presentation time, never the audio or HDMI clock.
// Two intervals at 5:2 produce A, AB, B, B, BC. Both B slots use
// the same source texture. Keep quarter steps across a skipped unit.
inline float FilmPhase(float phase,unsigned steps)
{
  if(!steps)return phase;
  const float scale=static_cast<float>(steps);
  return std::round(phase*scale)/scale;
}

// Allow millisecond timecode rounding in Matroska without accumulating drift.
inline bool Due(double next,double end) { return next<end-1000.0; }

struct Image
{
  uint8_t* plane[3]{};
  int stride[3]{};
};

}
