// SPDX-License-Identifier: GPL-2.0-or-later
// The memory priority of the decoder against a model of /sys/class/aml_ddr/priority on an S6.
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>

static unsigned vdec[2] = {0, 0}; // write, read
static unsigned others = 0;
static int writes = 0;
static bool present = true, writable = true;

static ssize_t Store(void*, const char* data, size_t size)
{
  const std::string text(data, size);
  unsigned port = 0, value = 0;
  char direction = 0;
  const int count = std::sscanf(text.c_str(), "%u %x %c", &port, &value, &direction);
  ++writes;
  if (count < 2 || port != 8)
    ++others;
  else
    for (int i = 0; i < 2; ++i)
      if (count < 3 || direction == "wr"[i])
        vdec[i] = value;
  return static_cast<ssize_t>(size);
}

namespace std
{
FILE* model(const char*, const char* mode)
{
  if (!present || (mode[0] == 'w' && !writable))
    return nullptr;
  if (mode[0] == 'w')
    return fopencookie(nullptr, "w", {nullptr, Store, nullptr, nullptr});
  static char text[2048];
  int at = std::snprintf(text, sizeof(text),
                         "\nusage Example:\n\techo 2 0xf (r) > priority\n\tparm0: port id\n"
                         "\tid\t name \t\tw_current \tw_max \t\tr_current \tr_max\n");
  const struct { int id; const char* name; unsigned w, r; } ports[] = {
      {0, "ARM", 0, 0}, {7, "HEVC_F", 0, 0}, {8, "VDEC", vdec[0], vdec[1]}, {16, "AMFC", 4, 4}};
  for (const auto& port : ports)
    at += std::snprintf(text + at, sizeof(text) - at,
                        "%10d\t %*s \t%-8x \t%-8x\t%-8x \t%-8x\n", port.id, -12, port.name, port.w,
                        0xf, port.r, 0xf);
  return fmemopen(text, at, "r");
}
} // namespace std
#define fopen model
#include "AM9Priority.h"
#undef fopen

static int failed = 0;
static void Check(const char* what, bool ok)
{
  failed += !ok;
  std::printf("%s: %s\n", what, ok ? "ok" : "FAILED");
}
static bool Is(unsigned write, unsigned read)
{
  return vdec[0] == write && vdec[1] == read;
}

int main()
{
  vdec[0] = 2;
  vdec[1] = 3;
  {
    AM9::DecoderPriority priority;
    Check("raised", priority.Raise() && Is(15, 15));
    Check("raised once", !priority.Raise() && writes == 2);
  }
  Check("restored", Is(2, 3));

  // The next stream opens before the previous one is closed
  auto first = std::make_unique<AM9::DecoderPriority>();
  auto second = std::make_unique<AM9::DecoderPriority>();
  first->Raise();
  second->Raise();
  first.reset();
  Check("kept for the next stream", Is(15, 15));
  second->Release();
  Check("restored after the last stream", Is(2, 3));
  second.reset();
  Check("released once", Is(2, 3));

  {
    writable = false;
    AM9::DecoderPriority priority;
    Check("not permitted", !priority.Raise() && Is(2, 3));
    present = false;
    Check("not available", !priority.Raise());
  }
  present = writable = true;
  Check("nothing to restore", Is(2, 3) && others == 0);
  return failed;
}
