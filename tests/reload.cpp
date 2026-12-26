// SPDX-License-Identifier: GPL-2.0-or-later
// An updated add-on must be the one that runs at the next playback.
#include "VideoProcessingRegistry.h"

#include <cstdio>
#include <cstring>
#include <fstream>
#include <iostream>
#include <string>

static bool Install(const char* from, const std::string& to)
{
  const std::string partial = to + ".new";
  {
    std::ifstream in(from, std::ios::binary);
    std::ofstream out(partial, std::ios::binary | std::ios::trunc);
    out << in.rdbuf();
    if (!in || !out) return false;
  }
  return std::rename(partial.c_str(), to.c_str()) == 0;
}

int main(int argc, char** argv)
{
  if (argc != 4) return 1;
  const KODI_VP_HOST host{KODI_VP_ABI_VERSION, sizeof(KODI_VP_HOST), [](uint32_t, const char*) {}};
  const std::string installed = std::string(argv[3]) + "/installed.so";
  using VideoProcessing::Registry;
  if (!Install(argv[1], installed)) return 2;
  {
    const auto module = Registry::Open("reload", installed, host);
    if (!module || std::strcmp(module->Api()->name, "AM9 MEMC")) return 3;
  }
  if (Registry::InUse("reload") || !Install(argv[2], installed)) return 4;
  const auto module = Registry::Open("reload", installed, host);
  if (!module || std::strcmp(module->Api()->name, "AM9 updated"))
  {
    std::cerr << "The previous library is still loaded\n";
    return 5;
  }
  std::cout << "An updated library replaces the previous one\n";
}
