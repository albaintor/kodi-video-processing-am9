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

inline bool WantsDouble(int setting,bool stereo)
{
  return setting==1 || (setting==2 && stereo);
}

inline bool FilmRate(double fps)
{
  return std::abs(fps-24000.0/1001)<.01 || std::abs(fps-24.0)<.01;
}

inline double Target(double fps,bool doubled=false)
{
  if(doubled)return fps*2.0;
  return std::abs(fps-23.976)<0.012 || std::abs(fps-29.97)<0.012 ? 60000.0/1001 : 60.0;
}

// The MVC firmware decodes close to real time. When it falls behind, the
// startup lead drains, every pair arrives after its interval and nothing is
// interpolated until the decoder happens to outrun the film again. Decoded
// pictures cannot buy time back; an isolated non-reference access unit that
// never reaches the decoder returns one source period, and the pair around
// it is interpolated across two periods.
class MVCSkip
{
  static constexpr double RESERVE=4.0;   // source periods, of six at startup
  std::vector<double> pending;           // skipped, not yet passed by the output
  double first{-1.0}, recent{-1.0e18};
  double pace{};                         // decoding time of a pair
  // Before it is known. Too low costs seconds of late pairs at the start, too
  // high a few pictures more.
public:
  // A seek does not change the speed of the decoder.
  void Clear()
  {
    const double kept=pace;
    *this=MVCSkip{};
    pace=kept;
  }
  double Pace() const {return pace;}
  // The interval between two pictures that were both awaited is the decoding
  // time. A picture found ready only tells that the decoder keeps up.
  void Decoded(double interval,bool awaited,double source)
  {
    const double sample=awaited?std::clamp(interval,source*.25,source*3.0):source*.9;
    pace=pace>0.0?pace+(sample-pace)*.03:source*1.12;
  }
  // The compressed buffer holds seconds of film: this packet is displayed
  // long after the decision. Expect the reserve at that moment, from the
  // skips not reached yet and the time the decoder loses until then.
  bool Take(double pts,double newest,double ahead,double source)
  {
    if(first<0.0)first=pts;
    const double gained=static_cast<double>(pending.size());
    const double queued=std::clamp((pts-newest)/source-gained,0.0,240.0);
    const double loss=std::max(0.0,(pace>0.0?pace:source*1.12)-source);
    const double expected=ahead+gained*source-queued*loss;
    // Let the first pictures through. Never skip two neighbours, and space
    // the skips further apart unless pairs are about to expire.
    if(expected>=RESERVE*source || pts<first+source*8.0 ||
       std::abs(pts-recent)<source*(expected<source?1.5:3.5))
      return false;
    recent=pts;
    pending.push_back(pts);
    return true;
  }
  // Retire the skips before this output, true if one of them lies in between.
  bool Crossed(double from,double to)
  {
    bool inside=false;
    pending.erase(std::remove_if(pending.begin(),pending.end(),[&](double pts){
      if(pts>=to)return false;
      inside|=pts>from;
      return true;
    }),pending.end());
    return inside;
  }
};

}
