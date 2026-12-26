// SPDX-License-Identifier: GPL-2.0-or-later
#include "VideoProcessingModule.h"
#include <algorithm>
#include <array>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <iterator>
#include <vector>

using Pair = std::array<uint64_t,2>;
static void Log(uint32_t,const char* text) { std::cout << text << '\n'; }
static bool Decode(const KODI_VP_API& api,const std::vector<uint8_t>& data,bool reverse,
                   std::vector<Pair>& out)
{
  const KODI_VP_STREAM_INFO info{1,2,24,KODI_VP_I420,416,160,KODI_VP_LAYOUT_SBS,60};
  auto* context=api.prepare_create(&info);
  if(!context)return false;
  const auto destroy=[&]{api.prepare_destroy(context);};
  if(!api.decoder_open(context,nullptr,0,1)){destroy();return false;}
  auto drain=[&] {
    KODI_VP_STEREO_FRAME frame{};
    while(api.decoder_peek(context,reverse,&frame))
    {
      if(frame.width!=208 || frame.height!=160 || frame.duplicate)return false;
      Pair hashes{};
      for(int eye=0;eye<2;++eye)
      {
        uint64_t hash=14695981039346656037ull;
        for(int p=0;p<3;++p)
        {
          if(!frame.planes[eye][p])return false;
          for(unsigned y=0;y<(frame.height>>(p!=0));++y)
            for(unsigned x=0;x<(frame.width>>(p!=0));++x)
              hash=(hash^frame.planes[eye][p][y*frame.strides[p]+x])*1099511628211ull;
        }
        hashes[eye]=hash;
      }
      out.push_back(hashes);
      api.decoder_pop(context);
    }
    return true;
  };
  // Feed one Annex B NAL at a time; the same path accepts whole access units.
  std::vector<size_t> starts;
  for(size_t i=0;i+3<data.size();++i)
  {
    if(data[i]==0 && data[i+1]==0 &&
       (data[i+2]==1 || (data[i+2]==0 && data[i+3]==1)))
    {
      starts.push_back(i);
      i+=data[i+2]==1?2:3;
    }
  }
  starts.push_back(data.size());
  for(size_t i=0;i+1<starts.size();++i)
    if(!api.decoder_feed(context,&data[starts[i]],starts[i+1]-starts[i],int64_t(i)*41708) || !drain())
      {destroy();return false;}
  const bool ok=api.decoder_end(context) && drain();
  api.prepare_reset(context);
  destroy();
  return ok;
}
int main(int argc,char** argv)
{
  if(argc!=3)return 1;
  const KODI_VP_HOST host{KODI_VP_ABI_VERSION,sizeof(KODI_VP_HOST),Log};
  VideoProcessing::Module module;
  if(!module.Open(argv[1],host))return 2;
  const auto* api=module.Api();
  std::ifstream input(argv[2],std::ios::binary);
  const std::vector<uint8_t> data((std::istreambuf_iterator<char>(input)),{});
  std::vector<Pair> normal,reverse;
  if(!Decode(*api,data,false,normal)||!Decode(*api,data,true,reverse)||
     normal.size()!=32||reverse.size()!=32)return 3;
  unsigned distinct=0;
  for(size_t i=0;i<normal.size();++i)
  {
    if(normal[i][0]!=reverse[i][1] || normal[i][1]!=reverse[i][0])return 4;
    distinct+=normal[i][0]!=normal[i][1];
  }
  if(distinct!=32)return 5;
  // Both slices must be non-reference; changed parameter sets never skipped.
  const KODI_VP_STREAM_INFO info{1,2,24,KODI_VP_I420,416,160,KODI_VP_LAYOUT_SBS,60};
  auto* ctx=api->prepare_create(&info);
  if(!ctx)return 6;
  const uint8_t disposable[]={0,0,1,1,0x80,0,0,1,20,0x80};
  const uint8_t reference[]={0,0,1,0x61,0x80,0,0,1,20,0x80};
  const bool ok=api->packet_disposable(ctx,disposable,sizeof(disposable),0) &&
                !api->packet_disposable(ctx,reference,sizeof(reference),0);
  api->prepare_destroy(ctx);
  if(!ok)return 7;
  std::cout<<"MVC ABI: "<<distinct<<" distinct stereo pairs; eye reversal and reference-preserving classification passed\n";
}
