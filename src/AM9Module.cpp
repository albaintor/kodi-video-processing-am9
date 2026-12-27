// SPDX-License-Identifier: GPL-2.0-or-later
#include "VideoProcessingAPI.h"
#include "AM9Adla.h"
#include "AM9RenderBackend.h"
#include "AM9MVC.h"

#include <memory>
#include <new>
#include <cmath>

namespace
{
using Field = std::shared_ptr<AM9::AdlaFlow>;

bool Geometry(uint32_t format,uint32_t views,uint32_t layout,uint32_t width,
              uint32_t height,uint32_t quality)
{
  return format==KODI_VP_I420 &&
         ((views==1 && layout==KODI_VP_LAYOUT_MONO) ||
          (views==2 && layout==KODI_VP_LAYOUT_SBS)) &&
         width>=32 && width<=1920*views && height>=32 && height<=1088 &&
         !(width%(2*views)) && !(height%2) && quality>=1 && quality<=4;
}
bool Valid(const KODI_VP_PAIR& pair)
{
  return Geometry(pair.format,pair.views,pair.layout,pair.width,pair.height,pair.quality);
}

uint32_t SupportsStream(const KODI_VP_STREAM_INFO* stream) noexcept
{
  return stream && Geometry(stream->format,stream->views,stream->layout,stream->width,
                            stream->height,stream->quality) &&
         std::isfinite(stream->source_fps) && stream->source_fps>=23.0 && stream->source_fps<=30.0;
}

uint32_t Configure(const KODI_VP_STREAM_INFO* stream,const KODI_VP_SETTINGS* settings,
                   KODI_VP_CONFIGURATION* configuration) noexcept
{
  if(!stream || !settings || !settings->get_int || !configuration)return 0;
  auto probe=*stream;
  const auto quality=settings->get_int(settings->context,stream->views==2?"memc3d":"memc2d",0);
  const auto cadence=settings->get_int(settings->context,"cadence",0);
  if(quality<1 || quality>4 || cadence<0 || cadence>2)return 0;
  probe.quality=quality;
  if(!SupportsStream(&probe))return 0;
  const bool twice=AM9::WantsDouble(cadence,stream->views==2);
  *configuration={uint32_t(quality),AM9::Target(stream->source_fps,twice),
                  AM9::Target(stream->source_fps),uint32_t(twice && AM9::FilmRate(stream->source_fps)),
                  uint32_t(cadence==1)};
  return 1;
}

struct PrepareContext
{
  std::unique_ptr<AM9::Adla> worker;
  AM9::MVCUnits units;
  AM9::MVCSkip skip;
  AM9::MVC decoder;
  uint64_t cutSerial{};
  std::vector<uint8_t> cutSamples;
};

bool Planes(const KODI_VP_PAIR& pair, const KODI_VP_FRAME& frame)
{
  for(int p=0;p<3;++p)
    if(!frame.planes[p].data || frame.planes[p].stride<int(pair.width>>(p!=0)))
      return false;
  return true;
}

std::string ModuleDirectory()
{
  Dl_info info{};
  if(dladdr(reinterpret_cast<const void*>(&ModuleDirectory),&info) && info.dli_fname)
  {
    const std::string path=info.dli_fname;
    const auto slash=path.find_last_of('/');
    if(slash!=std::string::npos)return path.substr(0,slash);
  }
  return {};
}

void* PrepareCreate(const KODI_VP_STREAM_INFO* stream) noexcept
{
  if(!SupportsStream(stream))return nullptr;
  try
  {
    auto context=std::make_unique<PrepareContext>();
    if(stream->quality!=4)return context.release();
    int mode=0;
    const bool device=access("/dev/adla0",R_OK|W_OK)==0;
    const bool disabled=access("/storage/.config/am9-disable-adla",F_OK)==0;
    const auto directory=ModuleDirectory();
    const auto addonRoot=directory+"/adla";
    const bool bundled=!directory.empty() &&
        access((addonRoot+"/librife-adla.so").c_str(),R_OK)==0 &&
        access((addonRoot+"/libadla.so").c_str(),R_OK)==0 &&
        access((addonRoot+"/libnnsdk.so").c_str(),R_OK)==0 &&
        (access("/storage/.config/am9-system-adla",F_OK)!=0 ||
         access("/usr/lib/librife-adla.so",R_OK)!=0);
    const std::string libraryPath=bundled?addonRoot+"/librife-adla.so":"/usr/lib/librife-adla.so";
    const std::string models=bundled?addonRoot+"/models":"/usr/share/am9/rife";
    const bool library=access(libraryPath.c_str(),R_OK)==0;
    const auto available=[&models](const char* subdirectory)
    {
      for(int i=0;i<4;++i)
      {
        const auto file=models+"/"+subdirectory+"if"+std::to_string(i)+".adla";
        if(access(file.c_str(),R_OK)!=0)return false;
      }
      return true;
    };
    std::unique_ptr<AM9::Adla> worker;
    if(device && library && !disabled)
    {
      mode=AM9::AdlaMode(stream->views,stream->source_fps,available("ultimate/"),available("hd/"));
      if(mode || available(""))worker=std::make_unique<AM9::Adla>(mode,libraryPath,models);
    }
    if(!worker)
      AM9::ModuleLog(KODI_VP_INFO,"AM9 ADLA unavailable deviceRW={} library={} disabled={}",device,library,disabled);
    AM9::ModuleLog(KODI_VP_INFO,"AM9 RIFE backend={} mode={} runtime={}",worker?"ADLA + GLES":"GLES",mode,bundled?"addon":"system");
    context->worker=std::move(worker);
    return context.release();
  }
  catch(...) { return nullptr; }
}

void PrepareDestroy(void* context) noexcept
{
  delete static_cast<PrepareContext*>(context);
}

void PrepareReset(void* context) noexcept
{
  auto& state=*static_cast<PrepareContext*>(context);
  state.cutSerial=0;
  state.cutSamples.clear();
  state.units.Reset();
  state.skip.Clear();
  state.decoder.Reset();
}

uint32_t PrepareAsync(void* context) noexcept
{
  return bool(static_cast<PrepareContext*>(context)->worker);
}

uint32_t PrepareCut(void* context,const KODI_VP_PAIR* pair) noexcept
{
  if(!pair || !Valid(*pair) || !Planes(*pair,pair->current) || !Planes(*pair,pair->future))return 1;
  try
  {
    auto& state=*static_cast<PrepareContext*>(context);
    auto& samples=state.cutSamples;
    if(state.cutSerial!=pair->current.serial || samples.empty())
    {
      samples.clear();
      for(uint32_t y=0;y<pair->height;y+=24)
        for(uint32_t x=0;x<pair->width;x+=24)
          samples.push_back(pair->current.planes[0].data[y*pair->current.planes[0].stride+x]);
    }
    int delta=0;
    size_t index=0;
    for(uint32_t y=0;y<pair->height;y+=24)
      for(uint32_t x=0;x<pair->width;x+=24)
      {
        const auto luma=pair->future.planes[0].data[y*pair->future.planes[0].stride+x];
        delta+=std::abs(int(samples[index])-luma);
        samples[index++]=luma;
      }
    state.cutSerial=pair->future.serial;
    return delta>int(index)*52;
  }
  catch(...) {return 1;}
}

uint32_t PacketDisposable(void* context,const uint8_t* data,uint32_t size,int32_t length) noexcept
{
  if(length<0 || length>4)return 0;
  try {return static_cast<PrepareContext*>(context)->units.Disposable(data,size,length);}
  catch(...) {return 0;}
}

void ObserveDecode(void* context,double interval,uint32_t awaited,double source) noexcept
{
  if(source>0)static_cast<PrepareContext*>(context)->skip.Decoded(interval,awaited!=0,source);
}
double DecodePace(void* context) noexcept
{
  return static_cast<PrepareContext*>(context)->skip.Pace();
}
uint32_t SkipPacket(void* context,double pts,double newest,double ahead,double source) noexcept
{
  if(!(source>0))return 0;
  try {return static_cast<PrepareContext*>(context)->skip.Take(pts,newest,ahead,source);}
  catch(...) {return 0;}
}
uint32_t SkippedBetween(void* context,double from,double to) noexcept
{
  return static_cast<PrepareContext*>(context)->skip.Crossed(from,to);
}

uint32_t DecoderOpen(void* context,const uint8_t* extra,uint32_t size,uint32_t annex) noexcept
{
  try {return static_cast<PrepareContext*>(context)->decoder.Open(extra,size,annex!=0);}
  catch(...) {return 0;}
}
uint32_t DecoderFeed(void* context,const uint8_t* data,uint32_t size,int64_t pts) noexcept
{
  try {return static_cast<PrepareContext*>(context)->decoder.Feed(data,size,pts);}
  catch(...) {return 0;}
}
uint32_t DecoderEnd(void* context) noexcept
{
  try {return static_cast<PrepareContext*>(context)->decoder.End();}
  catch(...) {return 0;}
}
uint32_t DecoderPeek(void* context,uint32_t reverse,KODI_VP_STEREO_FRAME* output) noexcept
{
  if(!output)return 0;
  auto& decoder=static_cast<PrepareContext*>(context)->decoder;
  while(!decoder.ready.empty())
  {
    const auto& frame=decoder.ready.front();
    const int w=frame.width_Y,h=frame.height_Y;
    const int left=AM9::ViewIndex(frame,0,reverse!=0),right=AM9::ViewIndex(frame,1,reverse!=0);
    if(w<32 || h<32 || w>1920 || h>1088 || frame.bit_depth_Y!=8 ||
       frame.bit_depth_C!=8 || frame.width_C*2!=w || frame.height_C*2!=h ||
       frame.stride_Y<w || frame.stride_C<w/2 || left<0 || right<0)
    {
      decoder.Pop();
      continue;
    }
    *output={};
    output->width=w;
    output->height=h;
    output->duplicate=left==right;
    output->pts_us=frame.views[0].pts;
    if(output->pts_us==INT64_MIN && left!=right)output->pts_us=frame.views[1].pts;
    for(int p=0;p<3;++p)
    {
      output->planes[0][p]=frame.views[left].planes[p];
      output->planes[1][p]=frame.views[right].planes[p];
      output->strides[p]=p?frame.stride_C:frame.stride_Y;
    }
    return 1;
  }
  return 0;
}
void DecoderPop(void* context) noexcept
{
  auto& decoder=static_cast<PrepareContext*>(context)->decoder;
  if(!decoder.ready.empty())decoder.Pop();
}

uint32_t PrepareReuses(void* context,uint64_t serial,uint32_t views) noexcept
{
  const auto& state=*static_cast<PrepareContext*>(context);
  return state.cutSerial==serial && !state.cutSamples.empty() &&
         (!state.worker || state.worker->Reuses(serial,views));
}

uint32_t PrepareSubmit(void* context,const KODI_VP_PREPARE_REQUEST* request,
                       KODI_VP_FIELD* output) noexcept
{
  if(!request || !output || !Valid(request->pair) ||
     !Planes(request->pair,request->pair.current) || !Planes(request->pair,request->pair.future) ||
     !std::isfinite(request->next_pts_us) || !std::isfinite(request->interval_us) ||
     !std::isfinite(request->start_pts_us) || !std::isfinite(request->end_pts_us) ||
     request->interval_us<=0 || request->end_pts_us<=request->start_pts_us)
    return 0;
  auto image=[](const KODI_VP_FRAME& frame)
  {
    AM9::Image result;
    for(int p=0;p<3;++p)
    {
      result.plane[p]=const_cast<uint8_t*>(frame.planes[p].data);
      result.stride[p]=frame.planes[p].stride;
    }
    return result;
  };
  auto& worker=static_cast<PrepareContext*>(context)->worker;
  if(!worker)return 0;
  uint32_t count=0;
  try
  {
    const auto& p=request->pair;
    auto fields=worker->Submit(image(p.current),image(p.future),
      p.width,p.height,p.views,request->next_pts_us,request->interval_us,
      request->start_pts_us,request->end_pts_us,p.current.serial,p.future.serial,
      (p.flags & KODI_VP_DUPLICATE_VIEW)!=0,(p.flags & KODI_VP_DISPLAY_CLOCKED)!=0);
    for(auto& field:fields)
    {
      if(count==KODI_VP_MAX_FIELDS)break;
      auto token=std::make_unique<Field>(std::move(field));
      const auto phase=(*token)->phase;
      const uint32_t exact=(*token)->exact;
      output[count++]={token.release(),phase,exact};
    }
  }
  catch(...) { /* existing handles remain valid */ }
  return count;
}

void FieldRelease(void* field) noexcept
{
  delete static_cast<Field*>(field);
}

std::string ModelPath()
{
  const auto directory=ModuleDirectory();
  const auto path=directory+"/flownet.bin";
  return !directory.empty() && access(path.c_str(),R_OK)==0?
      path:"/usr/share/kodi/am9/flownet.bin";
}

void* RenderCreate() noexcept
{
  try
  {
    const auto directory=ModuleDirectory();
    if(!directory.empty())AM9::programs.Open(directory+"/cache");
    return new AM9::RenderBackend(ModelPath());
  }
  catch(...) {return nullptr;}
}

void RenderClear(void* context) noexcept
{
  static_cast<AM9::RenderBackend*>(context)->Clear();
}

void RenderDestroy(void* context) noexcept
{
  auto* renderer=static_cast<AM9::RenderBackend*>(context);
  renderer->Clear();
  delete renderer;
}

uint32_t RenderInternal(void* context,const KODI_VP_RENDER_REQUEST* request,
                        KODI_VP_TEXTURES* textures,const uint32_t* current,
                        const uint32_t* future) noexcept
{
  if(!request || !textures || !Valid(request->pair) ||
     !Planes(request->pair,request->pair.current) || !Planes(request->pair,request->pair.future) ||
     !std::isfinite(request->phase) || request->phase<0 || request->phase>1)
    return 0;
  try { return static_cast<AM9::RenderBackend*>(context)->Render(*request,*textures,current,future); }
  catch(...) { return 0; }
}

uint32_t Render(void* context,const KODI_VP_RENDER_REQUEST* request,
                KODI_VP_TEXTURES* textures) noexcept
{
  return RenderInternal(context,request,textures,nullptr,nullptr);
}

#ifndef AM9_MODULE_NAME
#define AM9_MODULE_NAME "AM9 MEMC"
#endif
const KODI_VP_API api{KODI_VP_ABI_VERSION,sizeof(KODI_VP_API),AM9_MODULE_NAME,
  Configure,SupportsStream,PrepareCreate,PrepareDestroy,PrepareReset,PrepareAsync,PrepareCut,
  PacketDisposable,ObserveDecode,DecodePace,SkipPacket,SkippedBetween,DecoderOpen,DecoderFeed,DecoderEnd,DecoderPeek,DecoderPop,
  PrepareReuses,PrepareSubmit,FieldRelease,
  RenderCreate,RenderClear,RenderDestroy,Render};
}

// Used only by the Kodi wrapper linked into this same library. Do not change
// either the public Kodi API or the standalone ABI 3.
uint32_t AM9RenderHostTextures(void* context,const KODI_VP_RENDER_REQUEST* request,
                               KODI_VP_TEXTURES* textures,const uint32_t* current,
                               const uint32_t* future) noexcept
{
  return RenderInternal(context,request,textures,current,future);
}

extern "C" __attribute__((visibility("default")))
const KODI_VP_API* kodi_video_processor_query(const KODI_VP_HOST* host) noexcept
{
  if(!host || host->version!=KODI_VP_ABI_VERSION || host->size<sizeof(KODI_VP_HOST))
    return nullptr;
  AM9::moduleLog=host->log;
  return &api;
}
