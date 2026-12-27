// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
/*
 * The engine takes three planes with the views side by side. Kodi can have the views one above the
 * other, or U and V in one plane. The sources are copied on the way in, and the output of the engine
 * is brought to the layout of the source on the way out.
 */
#include "AM9GL.h"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>

namespace AM9
{
struct Layout
{
  int width{}, height{};  // of the source
  bool stacked{};         // the views are one above the other
  bool joined{};          // U and V are in one plane

  bool Differs() const {return stacked || joined;}
  int EngineWidth() const {return stacked?2*width:width;}
  int EngineHeight() const {return stacked?height/2:height;}
};

// Write three planes without padding, one after the other.
inline void Unpack(const Layout& l,const uint8_t* const from[3],const int stride[3],uint8_t* to)
{
  const int views=l.stacked?2:1;
  const auto rows=[&](int height,auto copy){
    for(int y=0;y<height/views;++y)
      for(int view=0;view<views;++view)
        copy(ptrdiff_t(y)+view*(height/views));
  };
  rows(l.height,[&](ptrdiff_t y){
    std::memcpy(to,from[0]+y*stride[0],l.width);
    to+=l.width;
  });
  const int width=l.width/2;
  for(int p=1;p<3;++p)
    rows(l.height/2,[&](ptrdiff_t y){
      if(l.joined)
      {
        const uint8_t* line=from[1]+y*stride[1]+(p-1);
        for(int x=0;x<width;++x)to[x]=line[2*x];
      }
      else std::memcpy(to,from[p]+y*stride[p],width);
      to+=width;
    });
}

// Runs in Kodi's current context, like the engine.
class Repack
{
  Pass pass;
  Tex targets[2][3];
  unsigned writeIndex{};
  GLuint fbo{};
  bool failed{};
public:
  std::string error;
  void Clear()
  {
    pass.Clear();
    for(auto& target:targets)for(auto& plane:target)plane.Clear();
    writeIndex=0;
    if(fbo)glDeleteFramebuffers(1,&fbo);
    fbo=0;
    failed=false;
  }
  bool Run(const Layout& l,const uint32_t (&ids)[3],uintptr_t* output)
  {
    if(failed)return false;
    State saved;
    if(!fbo)
    {
      if(!pass.Init(R"(
uniform sampler2D a,b;
uniform vec2 size;
uniform int stacked,joined;
layout(location=0) out vec4 first;
layout(location=1) out vec4 second;
void main(){
 vec2 uv=gl_FragCoord.xy/size;
 if(stacked!=0){
   // The textures can be smaller than the output. Do not blend the views.
   float view=step(.5,uv.y),edge=.5/float(textureSize(a,0).x);
   uv=vec2(clamp((uv.x+view)*.5,view*.5+edge,(view+1.)*.5-edge),uv.y*2.-view);
 }
 float x=texture(a,uv).r,y=texture(b,uv).r;
 first=joined!=0?vec4(x,y,0.,1.):vec4(x);
 second=vec4(y);
})",error)){failed=true;return false;}
      glGenFramebuffers(1,&fbo);
    }
    // Alternate targets so Kodi never samples the texture being repacked.
    auto& planes=targets[writeIndex^=1];
    if(!planes[0].id)
    {
      glActiveTexture(GL_TEXTURE0);
      planes[0].Init(l.width,l.height,GL_R8);
      planes[1].Init(l.width/2,l.height/2,l.joined?GL_RGBA8:GL_R8);
      if(!l.joined)planes[2].Init(l.width/2,l.height/2,GL_R8);
    }
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER,fbo);
    pass.Use();
    glUniform1i(pass.Loc("stacked"),l.stacked);
    bool ok=true;
    for(int p=0;p<2 && ok;++p)
    {
      pass.Bind("a",0,Tex{ids[p],0,0});
      pass.Bind("b",1,Tex{ids[p?2:0],0,0});
      glUniform1i(pass.Loc("joined"),p && l.joined);
      glUniform2f(pass.Loc("size"),planes[p].w,planes[p].h);
      ok=pass.Draw(planes[p],0,0,p?planes[2].id:0);
    }
    for(int p=0;p<3;++p)output[p]=planes[p].id;
    return ok;
  }
};
}
