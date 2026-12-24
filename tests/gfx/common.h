#pragma once
#include "gfx/coverage.h"
#include <include/core/SkBitmap.h>
#include <include/core/SkCanvas.h>
#include <include/core/SkPath.h>
#include <include/core/SkPathBuilder.h>
#include <include/core/SkPaint.h>
#include <include/core/SkRRect.h>
#include <include/core/SkStream.h>
#include <include/core/SkSurface.h>
#include <include/effects/SkDashPathEffect.h>
#include <broimage/encode.h>
#include <include/utils/SkParsePath.h>
#include <cstdio>
#include <random>
#include <string>
using namespace bro;
static void save(const std::string& name,const SkBitmap& bm){std::vector<uint8_t> v;for(int y=0;y<bm.height();++y)for(int x=0;x<bm.width();++x){SkColor c=bm.getColor(x,y);v.insert(v.end(),{uint8_t(SkColorGetR(c)),uint8_t(SkColorGetG(c)),uint8_t(SkColorGetB(c)),uint8_t(SkColorGetA(c))});}broimage::encode_png_file(name,v.data(),bm.width(),bm.height(),4);}
struct Rng { std::mt19937 g; float f(float a,float b){return std::uniform_real_distribution<float>(a,b)(g);} int i(int a,int b){return std::uniform_int_distribution<int>(a,b)(g);} };
struct Gray { int w,h; std::vector<uint8_t> p; Gray(int w,int h):w(w),h(h),p(size_t(w)*h){} };
struct Diff { int max=0; double mean=0; int over8=0, over32=0; };
inline Diff compare(const Gray&a,const Gray&b){Diff d;for(size_t k=0;k<a.p.size();++k){int e=std::abs(a.p[k]-b.p[k]);d.max=std::max(d.max,e);d.mean+=e;d.over8+=e>8;d.over32+=e>32;}d.mean/=a.p.size();return d;}
inline void savePair(const char*name,const Gray&a,const Gray&b){ // skia | ours | diff x4
  SkBitmap bm;bm.allocN32Pixels(a.w*3+8,a.h);bm.eraseColor(SK_ColorRED);
  for(int y=0;y<a.h;++y)for(int x=0;x<a.w;++x){int p=a.p[y*a.w+x],q=b.p[y*a.w+x],e=std::min(255,std::abs(p-q)*4);
   *bm.getAddr32(x,y)=SkColorSetARGB(255,p,p,p);*bm.getAddr32(x+a.w+4,y)=SkColorSetARGB(255,q,q,q);*bm.getAddr32(x+2*a.w+8,y)=SkColorSetARGB(255,e,e,e);}
  save(name,bm);}
