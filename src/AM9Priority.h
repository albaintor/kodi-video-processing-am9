// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <cstdio>
#include <cstring>
#include <mutex>

namespace AM9
{
// The hardware decoder shares the memory with the GPU, the NPU and the display. When two views are
// shown in full width it waits for them too long, so let it go first for as long as it is needed.
class DecoderPriority
{
public:
  explicit DecoderPriority(const char* path = "/sys/class/aml_ddr/priority") : m_path(path) {}
  ~DecoderPriority() { Release(); }
  DecoderPriority(const DecoderPriority&) = delete;
  DecoderPriority& operator=(const DecoderPriority&) = delete;

  // Returns whether this changed anything
  bool Raise()
  {
    State& state = Get();
    std::lock_guard<std::mutex> lock(state.mutex);
    if (m_raised)
      return false;
    // The next stream can be opened before the previous one is gone
    if (state.users == 0 && !Read(state))
      return false;
    if (state.users == 0 && !Write(state.port, state.maxWrite, 'w'))
      return false;
    if (state.users == 0)
      Write(state.port, state.maxRead, 'r');
    m_raised = true;
    return ++state.users == 1;
  }

  void Release()
  {
    State& state = Get();
    std::lock_guard<std::mutex> lock(state.mutex);
    if (!m_raised)
      return;
    m_raised = false;
    if (--state.users > 0)
      return;
    Write(state.port, state.write, 'w');
    Write(state.port, state.read, 'r');
  }

private:
  struct State
  {
    std::mutex mutex;
    int users{0};
    unsigned port{0}, write{0}, maxWrite{0}, read{0}, maxRead{0};
  };

  static State& Get()
  {
    static State state;
    return state;
  }

  bool Read(State& state) const
  {
    FILE* file = std::fopen(m_path, "re");
    if (!file)
      return false;
    char line[256];
    char name[32];
    bool found = false;
    while (!found && std::fgets(line, sizeof(line), file))
      found = std::sscanf(line, "%u %31s %x %x %x %x", &state.port, name, &state.write,
                          &state.maxWrite, &state.read, &state.maxRead) == 6 &&
              std::strcmp(name, "VDEC") == 0;
    std::fclose(file);
    return found;
  }

  bool Write(unsigned port, unsigned value, char direction) const
  {
    FILE* file = std::fopen(m_path, "we");
    if (!file)
      return false;
    const bool written = std::fprintf(file, "%u %x %c\n", port, value, direction) > 0;
    return std::fclose(file) == 0 && written;
  }

  const char* const m_path;
  bool m_raised{false};
};
} // namespace AM9
