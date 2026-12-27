// SPDX-License-Identifier: GPL-2.0-or-later
// Drive the private Kodi texture path with ordinary GL R8 textures.
#include "VideoProcessingAPI.h"
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>
#include <array>
#include <cassert>
#include <cstdio>
#include <vector>

extern "C" const KODI_VP_API* kodi_video_processor_query(const KODI_VP_HOST*) noexcept;
uint32_t AM9RenderHostTextures(void*,const KODI_VP_RENDER_REQUEST*,KODI_VP_TEXTURES*,
                               const uint32_t*,const uint32_t*) noexcept;

int main()
{
  EGLDisplay display=eglGetDisplay(EGL_DEFAULT_DISPLAY);
  assert(eglInitialize(display,nullptr,nullptr));
  assert(eglBindAPI(EGL_OPENGL_ES_API));
  const EGLint cf[]={EGL_SURFACE_TYPE,EGL_PBUFFER_BIT,EGL_RENDERABLE_TYPE,EGL_OPENGL_ES3_BIT,
                     EGL_RED_SIZE,8,EGL_GREEN_SIZE,8,EGL_BLUE_SIZE,8,EGL_NONE};
  EGLConfig config{};
  EGLint count{};
  assert(eglChooseConfig(display,cf,&config,1,&count) && count);
  const EGLint ps[]={EGL_WIDTH,128,EGL_HEIGHT,64,EGL_NONE};
  const EGLint cs[]={EGL_CONTEXT_CLIENT_VERSION,3,EGL_NONE};
  EGLSurface surface=eglCreatePbufferSurface(display,config,ps);
  EGLContext context=eglCreateContext(display,config,EGL_NO_CONTEXT,cs);
  assert(eglMakeCurrent(display,surface,surface,context));

  KODI_VP_HOST host{KODI_VP_ABI_VERSION,sizeof(KODI_VP_HOST),[](uint32_t,const char*){}};
  const auto* api=kodi_video_processor_query(&host);
  assert(api);
  void* renderer=api->render_create();
  assert(renderer);
  KODI_VP_RENDER_REQUEST req{};
  req.pair.width=128; req.pair.height=64; req.pair.views=2;
  req.pair.format=KODI_VP_I420; req.pair.layout=req.pair.presentation_layout=KODI_VP_LAYOUT_SBS;
  req.pair.quality=1; req.pair.flags=KODI_VP_DISPLAY_CLOCKED;
  req.stream_id=1; req.target_fps=59.94;
  GLuint names[2][3]{};
  std::vector<uint8_t> pixels[2][3];
  unsigned cpuReads=0;
  for(int f=0;f<2;++f)
  {
    auto& frame=f?req.pair.future:req.pair.current;
    frame.serial=f+1;
    frame.buffer=&cpuReads;
    frame.sync_cpu=[](void* ptr,uint32_t){++*static_cast<unsigned*>(ptr);};
    glGenTextures(3,names[f]);
    for(int p=0;p<3;++p)
    {
      int w=128>>(p!=0),h=64>>(p!=0);
      pixels[f][p].resize(w*h,128);
      if(!p)for(int y=0;y<h;++y)for(int x=0;x<w;++x)
        pixels[f][p][y*w+x]=x<w/2?32+16*f:220-16*f;
      frame.planes[p]={pixels[f][p].data(),w,-1,0};
      glBindTexture(GL_TEXTURE_2D,names[f][p]);
      glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_LINEAR);
      glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_LINEAR);
      glTexImage2D(GL_TEXTURE_2D,0,GL_R8,w,h,0,GL_RED,GL_UNSIGNED_BYTE,pixels[f][p].data());
    }
  }
  KODI_VP_TEXTURES result{};
  req.phase=0.5f; req.output_id=req.presentation_id=1;
  assert(AM9RenderHostTextures(renderer,&req,&result,names[0],names[1]));
  assert(result.ids[0] && cpuReads==0);
  GLuint fbo{};
  glGenFramebuffers(1,&fbo);
  glBindFramebuffer(GL_FRAMEBUFFER,fbo);
  glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,result.ids[0],0);
  assert(glCheckFramebufferStatus(GL_FRAMEBUFFER)==GL_FRAMEBUFFER_COMPLETE);
  std::array<uint8_t,4> sample{};
  glReadPixels(32,32,1,1,GL_RGBA,GL_UNSIGNED_BYTE,sample.data());
  assert(sample[0]<100);
  glReadPixels(96,32,1,1,GL_RGBA,GL_UNSIGNED_BYTE,sample.data());
  assert(sample[0]>150);
  glBindFramebuffer(GL_FRAMEBUFFER,0);
  glDeleteFramebuffers(1,&fbo);
  // A held endpoint must be the original future texture, not an expired warp.
  req.phase=1.0f; req.output_id=req.presentation_id=2;
  req.pair.flags|=KODI_VP_HELD;
  assert(AM9RenderHostTextures(renderer,&req,&result,names[0],names[1]));
  assert(result.ids[0]==names[1][0] && cpuReads==0);
  api->render_destroy(renderer);
  for(auto& set:names)for(auto texture:set)assert(glIsTexture(texture));
  for(auto& set:names)glDeleteTextures(3,set);
  assert(glGetError()==GL_NO_ERROR);
  eglMakeCurrent(display,EGL_NO_SURFACE,EGL_NO_SURFACE,EGL_NO_CONTEXT);
  eglDestroyContext(display,context);
  eglDestroySurface(display,surface);
  eglTerminate(display);
  std::puts("Kodi borrowed planar textures: stereo warp, endpoint, no CPU upload, ownership passed");
}
