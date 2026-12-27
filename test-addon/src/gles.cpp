// SPDX-License-Identifier: GPL-2.0-or-later
#include "graphics.h"

#include <kodi/General.h>

#include <GLES3/gl3.h>
#include <cstdlib>
#include <initializer_list>
#include <string>

namespace
{
// GLSL ES 1.00, so that it also runs in an OpenGL ES 2 context.
const char* const VERTEX = R"(
attribute vec2 corner;
varying vec2 uv;
void main() { uv = corner; gl_Position = vec4(corner * 2.0 - 1.0, 0.0, 1.0); }
)";

// Average and maximum of the luma, in two steps and smoothed over time.
const char* const MEASURE = R"(
precision highp float;
varying vec2 uv;
uniform sampler2D source;
uniform sampler2D previous;
uniform vec3 step; // distance of the samples, 1 for the last step
uniform float scale;
uniform float restart;
void main()
{
  vec2 sum = vec2(0.0);
  for (int y = 0; y < 16; ++y)
    for (int x = 0; x < 16; ++x)
    {
      vec2 at = uv + (vec2(float(x), float(y)) - 7.5) * step.xy;
      vec2 v = texture2D(source, at).rg * scale;
      if (step.z < 0.5) v.g = v.r;
      sum = vec2(sum.r + v.r / 256.0, max(sum.g, v.g));
    }
  if (step.z > 0.5)
  {
    vec2 old = texture2D(previous, vec2(0.5)).rg;
    sum = mix(old, sum, max(restart, abs(old.r - sum.r) > 0.08 ? 1.0 : 0.1));
  }
  gl_FragColor = vec4(sum, 0.0, 1.0);
}
)";

const char* const PROCESS = R"(
precision highp float;
varying vec2 uv;
uniform sampler2D c0, c1, c2; // current picture
uniform sampler2D n0, n1, n2; // next picture
uniform sampler2D measured;
uniform float scale;
uniform float position; // 0 current to 1 next
uniform float semiPlanar;
uniform float plane; // plane to write
uniform float mode; // 2 interpolation, 3 upscaling, 4 tone mapping
uniform vec2 texel;
uniform vec3 range; // black, luma span, chroma span
uniform float hlg;
uniform float split;
uniform float marker; // x of the moving line, negative without
uniform float paired;

vec3 current(vec2 at)
{
  vec2 c = semiPlanar > 0.5 ? texture2D(c1, at).rg : vec2(texture2D(c1, at).r, texture2D(c2, at).r);
  return vec3(texture2D(c0, at).r, c) * scale;
}

vec3 next(vec2 at)
{
  vec2 c = semiPlanar > 0.5 ? texture2D(n1, at).rg : vec2(texture2D(n1, at).r, texture2D(n2, at).r);
  return vec3(texture2D(n0, at).r, c) * scale;
}

float luma(vec2 at) { return texture2D(c0, at).r * scale; }

vec3 pq(vec3 v)
{
  vec3 p = pow(clamp(v, 0.0, 1.0), vec3(1.0 / 78.84375));
  return 10000.0 * pow(max(p - 0.8359375, 0.0) / (18.8515625 - 18.6875 * p), vec3(1.0 / 0.1593017578125));
}

vec3 toLight(vec3 v) // cd/m2
{
  if (hlg < 0.5) return pq(v);
  v = clamp(v, 0.0, 1.0);
  vec3 low = v * v / 3.0;
  vec3 high = (exp((v - 0.55991073) / 0.17883277) + 0.28466892) / 12.0;
  vec3 s = mix(low, high, step(vec3(0.5), v));
  return 1000.0 * s * pow(max(dot(s, vec3(0.2627, 0.6780, 0.0593)), 1e-6), 0.2);
}

vec3 toneMap(vec3 c)
{
  float y = (c.x - range.x) / range.y;
  vec2 uvs = (c.yz - 0.50098) / range.z;
  vec3 rgb = toLight(vec3(y + 1.4746 * uvs.y, y - 0.16455 * uvs.x - 0.57135 * uvs.y, y + 1.8814 * uvs.x));
  // Brightest part of the scene, measured on the GPU
  float top = (texture2D(measured, vec2(0.5)).g - range.x) / range.y;
  float peak = max(toLight(vec3(top)).r / 203.0, 1.0);
  rgb /= 203.0;
  float l = max(max(rgb.r, rgb.g), max(rgb.b, 1e-6));
  rgb *= (1.0 + l / (peak * peak)) / (1.0 + l);
  rgb = vec3(dot(rgb, vec3(1.6605, -0.5876, -0.0728)), dot(rgb, vec3(-0.1246, 1.1329, -0.0083)),
             dot(rgb, vec3(-0.0182, -0.1006, 1.1187)));
  rgb = pow(clamp(rgb, 0.0, 1.0), vec3(1.0 / 2.2));
  y = dot(rgb, vec3(0.2126, 0.7152, 0.0722));
  return vec3(range.x + y * range.y, 0.50098 + (rgb.b - y) / 1.8556 * range.z,
              0.50098 + (rgb.r - y) / 1.5748 * range.z);
}

vec3 sharpen(vec3 c)
{
  float a = luma(uv + vec2(texel.x, 0.0)), b = luma(uv - vec2(texel.x, 0.0));
  float d = luma(uv + vec2(0.0, texel.y)), e = luma(uv - vec2(0.0, texel.y));
  float low = min(c.x, min(min(a, b), min(d, e))), high = max(c.x, max(max(a, b), max(d, e)));
  c.x = clamp(c.x + 0.6 * (c.x - 0.25 * (a + b + d + e)), low, high);
  return c;
}

void main()
{
  vec3 c = current(uv);
  bool left = split < 0.5 || uv.x < 0.5;
  if (left)
  {
    if (mode > 3.5) c = toneMap(c);
    else if (mode > 2.5) c = sharpen(c);
    else if (mode > 1.5 && paired > 0.5) c = mix(c, next(uv), position);
  }
  if (split > 0.5 && abs(uv.x - 0.5) < 0.001) c = vec3(0.9, 0.5, 0.5);

  if (marker >= 0.0)
  {
    // A line that moves with every output picture, over a scale of 24 parts
    if (uv.y > 0.95)
    {
      c = vec3(fract(uv.x * 24.0) < 0.04 ? 0.6 : 0.12, 0.5, 0.5);
      if (abs(uv.x - marker) < 0.004) c = vec3(0.9, 0.5, 0.5);
    }
    // Green: made by the add-on from two pictures, blue: from one
    if (uv.x < 0.03 && uv.y < 0.05) c = paired > 0.5 ? vec3(0.57, 0.21, 0.13) : vec3(0.25, 0.85, 0.43);
  }

  if (plane < 0.5) gl_FragColor = vec4(c.x);
  else if (semiPlanar > 0.5) gl_FragColor = vec4(c.yz, 0.0, 1.0);
  else gl_FragColor = vec4(plane < 1.5 ? c.y : c.z);
}
)";

GLint GetInteger(GLenum name)
{
  GLint value = 0;
  glGetIntegerv(name, &value);
  return value;
}

// Puts back the state that the passes change.
class SavedState
{
public:
  static constexpr int UNITS = 7;

  SavedState()
  {
    glGetIntegerv(GL_VIEWPORT, m_viewport);
    glGetBooleanv(GL_COLOR_WRITEMASK, m_mask);
    for (size_t i = 0; i < 4; ++i)
      m_enabled[i] = glIsEnabled(CAPS[i]);
    for (int i = 0; i < UNITS; ++i)
    {
      glActiveTexture(GL_TEXTURE0 + i);
      m_textures[i] = GetInteger(GL_TEXTURE_BINDING_2D);
    }
    glGetVertexAttribiv(0, GL_VERTEX_ATTRIB_ARRAY_ENABLED, &m_attribute);
    glGetVertexAttribiv(0, GL_VERTEX_ATTRIB_ARRAY_SIZE, &m_size);
    glGetVertexAttribiv(0, GL_VERTEX_ATTRIB_ARRAY_TYPE, &m_type);
    glGetVertexAttribiv(0, GL_VERTEX_ATTRIB_ARRAY_NORMALIZED, &m_normalized);
    glGetVertexAttribiv(0, GL_VERTEX_ATTRIB_ARRAY_STRIDE, &m_stride);
    glGetVertexAttribiv(0, GL_VERTEX_ATTRIB_ARRAY_BUFFER_BINDING, &m_attributeBuffer);
    glGetVertexAttribPointerv(0, GL_VERTEX_ATTRIB_ARRAY_POINTER, &m_pointer);
  }

  ~SavedState()
  {
    glBindBuffer(GL_ARRAY_BUFFER, m_attributeBuffer);
    glVertexAttribPointer(0, m_size, m_type, m_normalized, m_stride, m_pointer);
    m_attribute ? glEnableVertexAttribArray(0) : glDisableVertexAttribArray(0);
    glBindBuffer(GL_ARRAY_BUFFER, m_buffer);
    for (int i = 0; i < UNITS; ++i)
    {
      glActiveTexture(GL_TEXTURE0 + i);
      glBindTexture(GL_TEXTURE_2D, m_textures[i]);
    }
    glActiveTexture(m_unit);
    for (size_t i = 0; i < 4; ++i)
      m_enabled[i] ? glEnable(CAPS[i]) : glDisable(CAPS[i]);
    glColorMask(m_mask[0], m_mask[1], m_mask[2], m_mask[3]);
    glUseProgram(m_program);
    glBindFramebuffer(GL_FRAMEBUFFER, m_framebuffer);
    glViewport(m_viewport[0], m_viewport[1], m_viewport[2], m_viewport[3]);
  }

private:
  static constexpr GLenum CAPS[4] = {GL_BLEND, GL_SCISSOR_TEST, GL_DEPTH_TEST, GL_CULL_FACE};
  GLint m_viewport[4]{};
  GLboolean m_mask[4]{};
  GLboolean m_enabled[4]{};
  GLint m_textures[UNITS]{};
  GLint m_attribute{0}, m_size{4}, m_type{GL_FLOAT}, m_normalized{0}, m_stride{0};
  GLint m_attributeBuffer{0};
  void* m_pointer{nullptr};
  const GLint m_unit{GetInteger(GL_ACTIVE_TEXTURE)};
  const GLint m_buffer{GetInteger(GL_ARRAY_BUFFER_BINDING)};
  const GLint m_program{GetInteger(GL_CURRENT_PROGRAM)};
  const GLint m_framebuffer{GetInteger(GL_FRAMEBUFFER_BINDING)};
};

GLuint Compile(const char* vertex, const char* fragment)
{
  const GLuint program = glCreateProgram();
  for (const GLenum type : {GL_VERTEX_SHADER, GL_FRAGMENT_SHADER})
  {
    const char* source = type == GL_VERTEX_SHADER ? vertex : fragment;
    const GLuint shader = glCreateShader(type);
    glShaderSource(shader, 1, &source, nullptr);
    glCompileShader(shader);
    glAttachShader(program, shader);
    glDeleteShader(shader);
    GLint done = 0;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &done);
    if (!done)
    {
      char text[1024]{};
      glGetShaderInfoLog(shader, sizeof(text), nullptr, text);
      kodi::Log(ADDON_LOG_ERROR, "shader: %s", text);
    }
  }
  glBindAttribLocation(program, 0, "corner");
  glLinkProgram(program);
  GLint done = 0;
  glGetProgramiv(program, GL_LINK_STATUS, &done);
  if (done)
    return program;
  glDeleteProgram(program);
  return 0;
}

// A texture that can be drawn to.
struct Target
{
  GLuint texture{0}, framebuffer{0};
  int width{0}, height{0};

  bool Create(int w, int h, bool deep)
  {
    Delete();
    width = w;
    height = h;
    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_2D, texture);
    if (deep)
      glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB10_A2, w, h, 0, GL_RGBA, GL_UNSIGNED_INT_2_10_10_10_REV, nullptr);
    else
      glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    for (const GLenum name : {GL_TEXTURE_MIN_FILTER, GL_TEXTURE_MAG_FILTER})
      glTexParameteri(GL_TEXTURE_2D, name, GL_LINEAR);
    for (const GLenum name : {GL_TEXTURE_WRAP_S, GL_TEXTURE_WRAP_T})
      glTexParameteri(GL_TEXTURE_2D, name, GL_CLAMP_TO_EDGE);
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
    return glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
  }

  void Delete()
  {
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteTextures(1, &texture);
    framebuffer = texture = 0;
  }
};

class CGles : public IGraphics
{
public:
  CGles(const VIDEO_PROCESSOR_STREAM& stream, const VIDEO_PROCESSOR_OUTPUT& output)
    : m_planes(stream.layout == VIDEO_PROCESSOR_LAYOUT_PLANAR ? 3 : 2)
  {
    const SavedState saved;
    const char* version = reinterpret_cast<const char*>(glGetString(GL_VERSION)); // "OpenGL ES 3.2 ..."
    const bool es3 = version && std::atoi(version + std::string(version).find_first_of("0123456789")) >= 3;
    const bool deep = es3 && stream.bit_depth > 8;
    kodi::Log(ADDON_LOG_INFO, "%s, %s, output in %d bit", version ? version : "?",
              reinterpret_cast<const char*>(glGetString(GL_RENDERER)), deep ? 10 : 8);

    m_process = Compile(VERTEX, PROCESS);
    m_measure = Compile(VERTEX, MEASURE);

    static const GLfloat corners[] = {0, 0, 1, 0, 0, 1, 1, 1};
    glGenBuffers(1, &m_corners);
    glBindBuffer(GL_ARRAY_BUFFER, m_corners);
    glBufferData(GL_ARRAY_BUFFER, sizeof(corners), corners, GL_STATIC_DRAW);

    m_ready = m_process && m_measure;
    const VIDEO_PROCESSOR_FORMAT& format = output.format;
    for (auto& targets : m_targets)
      for (int i = 0; i < m_planes; ++i)
        m_ready = m_ready && targets[i].Create(format.width >> (i ? 1 : 0), format.height >> (i ? 1 : 0), deep);
    m_ready = m_ready && m_grid.Create(16, 16, es3) && m_measured[0].Create(1, 1, es3) &&
              m_measured[1].Create(1, 1, es3);
  }

  ~CGles() override
  {
    for (auto& targets : m_targets)
      for (Target& target : targets)
        target.Delete();
    for (Target* target : {&m_measured[0], &m_measured[1], &m_grid})
      target->Delete();
    glDeleteProgram(m_process);
    glDeleteProgram(m_measure);
    glDeleteBuffers(1, &m_corners);
  }

  bool IsReady() const { return m_ready; }

  bool Draw(const VIDEO_PROCESSOR_TEXTURES& current,
            const VIDEO_PROCESSOR_TEXTURES& next,
            Parameters p,
            uintptr_t* output) override
  {
    const SavedState saved;
    for (const GLenum cap : {GL_BLEND, GL_SCISSOR_TEST, GL_DEPTH_TEST, GL_CULL_FACE})
      glDisable(cap);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glBindBuffer(GL_ARRAY_BUFFER, m_corners);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, nullptr);
    glEnableVertexAttribArray(0);

    // Dynamic tone mapping follows the brightness of the scene
    if (p.mode == TONE_MAPPING && (current.id != m_lastMeasured || p.restart > 0.0f))
    {
      m_lastMeasured = current.id;
      Use(m_measure);
      Unit("source", 0);
      Unit("previous", 1);
      const GLint step = glGetUniformLocation(m_program, "step");
      Bind(0, GLuint(current.planes[0]));
      Uniform("scale", p.scale);
      glUniform3f(step, 1.0f / 256, 1.0f / 256, 0.0f);
      Fill(m_grid);

      m_latest = 1 - m_latest;
      Bind(0, m_grid.texture);
      Bind(1, m_measured[1 - m_latest].texture);
      Uniform("scale", 1.0f);
      Uniform("restart", p.restart);
      glUniform3f(step, 1.0f / 16, 1.0f / 16, 1.0f);
      Fill(m_measured[m_latest]);
    }

    Use(m_process);
    static const char* const names[] = {"c0", "c1", "c2", "n0", "n1", "n2", "measured"};
    for (int i = 0; i < 3; ++i)
    {
      Bind(i, GLuint(current.planes[i < m_planes ? i : 1]));
      Bind(3 + i, GLuint(next.planes[i < m_planes ? i : 1]));
    }
    Bind(6, m_measured[m_latest].texture);
    for (int i = 0; i < 7; ++i)
      Unit(names[i], i);

    Uniform("scale", p.scale);
    Uniform("position", p.position);
    Uniform("paired", p.paired);
    Uniform("semiPlanar", p.semiPlanar);
    Uniform("mode", p.mode);
    Uniform("hlg", p.hlg);
    Uniform("split", p.split);
    Uniform("marker", p.marker);
    glUniform2f(glGetUniformLocation(m_program, "texel"), p.texel[0], p.texel[1]);
    glUniform3f(glGetUniformLocation(m_program, "range"), p.range[0], p.range[1], p.range[2]);
    // The previous picture stays, an add-on after this one may need both
    m_picture = 1 - m_picture;
    for (int i = 0; i < m_planes; ++i)
    {
      Uniform("plane", float(i));
      Fill(m_targets[m_picture][i]);
      output[i] = m_targets[m_picture][i].texture;
    }
    if (const GLenum error = glGetError(); error != GL_NO_ERROR && !m_error++)
      kodi::Log(ADDON_LOG_ERROR, "GL error 0x%x", error);
    return true;
  }

private:
  static void Bind(int unit, GLuint texture)
  {
    glActiveTexture(GL_TEXTURE0 + unit);
    glBindTexture(GL_TEXTURE_2D, texture);
  }

  void Uniform(const char* name, float x) { glUniform1f(glGetUniformLocation(m_program, name), x); }
  void Unit(const char* name, int i) { glUniform1i(glGetUniformLocation(m_program, name), i); }

  void Use(GLuint program)
  {
    m_program = program;
    glUseProgram(program);
  }

  static void Fill(const Target& target)
  {
    glBindFramebuffer(GL_FRAMEBUFFER, target.framebuffer);
    glViewport(0, 0, target.width, target.height);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
  }

  const int m_planes;
  bool m_ready{false};
  GLuint m_process{0}, m_measure{0}, m_corners{0}, m_program{0};
  Target m_targets[2][3], m_grid, m_measured[2];
  int m_picture{0};
  int m_latest{0};
  uint64_t m_lastMeasured{0};
  unsigned long m_error{0};
};
} // namespace

std::unique_ptr<IGraphics> CreateGraphics(const VIDEO_PROCESSOR_STREAM& stream,
                                          const VIDEO_PROCESSOR_OUTPUT& output)
{
  auto graphics = std::make_unique<CGles>(stream, output);
  return graphics->IsReady() ? std::move(graphics) : nullptr;
}
