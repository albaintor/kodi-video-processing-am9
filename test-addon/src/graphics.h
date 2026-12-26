// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <kodi/addon-instance/VideoProcessor.h>

#include <memory>

enum Mode
{
  ORIGINAL = 0,
  COPY = 1,
  INTERPOLATION = 2,
  UPSCALING = 3,
  TONE_MAPPING = 4
};

// What the shaders need to know, in the layout of a constant buffer
struct Parameters
{
  float scale{1.0f}; // of the sampled values
  float position{0.0f}; // 0 current to 1 next
  float semiPlanar{0.0f};
  float plane{0.0f}; // plane to write

  float mode{0.0f};
  float hlg{0.0f};
  float split{0.0f};
  float marker{-1.0f}; // x of the moving line, negative without

  float paired{0.0f};
  float restart{0.0f};
  float texel[2]{};

  float range[3]{}; // black, luma span, chroma span
  float last{0.0f}; // second step of the measure

  float step[2]{}; // distance of its samples
  float unused[2]{};
};
static_assert(sizeof(Parameters) % 16 == 0);

class IGraphics
{
public:
  virtual ~IGraphics() = default;

  // Leaves the state of the context as it was
  virtual bool Draw(const VIDEO_PROCESSOR_TEXTURES& current,
                    const VIDEO_PROCESSOR_TEXTURES& next,
                    Parameters parameters,
                    uintptr_t* output) = 0;
};

std::unique_ptr<IGraphics> CreateGraphics(const VIDEO_PROCESSOR_STREAM& stream,
                                          const VIDEO_PROCESSOR_OUTPUT& output);
