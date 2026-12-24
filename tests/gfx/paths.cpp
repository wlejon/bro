#include "common.h"
#include <chrono>
struct Case { std::string d; gfx::Matrix m; bool eo=false; std::optional<gfx::Stroke> s; };
static Gray skia(const Case& c,int w,int h,double&ms){
  SkBitmap bm;bm.allocPixels(SkImageInfo::MakeA8(w,h));bm.eraseColor(0);SkCanvas cv(bm);
  auto p=SkParsePath::FromSVGString(c.d.c_str());Gray g(w,h);if(!p)return g;
  p->setFillType(c.eo?SkPathFillType::kEvenOdd:SkPathFillType::kWinding);SkPaint q;q.setAntiAlias(true);
  if(c.s){q.setStyle(SkPaint::kStroke_Style);q.setStrokeWidth(c.s->width);q.setStrokeMiter(c.s->miterLimit);q.setStrokeCap(SkPaint::Cap(int(c.s->cap)));q.setStrokeJoin(SkPaint::Join(int(c.s->join)));
   if(c.s->dash.size())q.setPathEffect(SkDashPathEffect::Make(SkSpan(c.s->dash.data(),c.s->dash.size()),c.s->dashOffset));}
  auto t=std::chrono::steady_clock::now();
  cv.concat(SkMatrix::MakeAll(c.m.a,c.m.c,c.m.e,c.m.b,c.m.d,c.m.f,c.m.g,c.m.h,c.m.i));cv.drawPath(*p,q);
  ms+=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-t).count();
  for(int y=0;y<h;++y)memcpy(&g.p[size_t(y)*w],bm.getAddr8(0,y),w);return g;}
static Gray truth(const Case& c,int w,int h){const int S=16;Case b=c;b.m=gfx::Matrix::scale(float(S),float(S))*c.m;double t=0;Gray big=skia(b,w*S,h*S,t);Gray g(w,h);for(int y=0;y<h;++y)for(int x=0;x<w;++x){unsigned s=0;for(int j=0;j<S;++j)for(int i=0;i<S;++i)s+=big.p[size_t(y*S+j)*w*S+x*S+i];g.p[y*w+x]=uint8_t((s+S*S/2)/(S*S));}return g;}
static Gray ours(const Case& c,int w,int h,double&ms){Gray g(w,h);auto p=gfx::parseSvgPath(c.d);if(!p)return g;p->rule=c.eo?gfx::FillRule::EvenOdd:gfx::FillRule::NonZero;
  auto t=std::chrono::steady_clock::now();
  if(c.s)*p=gfx::strokeOutline(*p,*c.s,c.m.maxScale());
  auto cov=gfx::Coverage::fill(*p,c.m,{0,0,w,h});
  ms+=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-t).count();
  cov.writeTo(g.p.data(),w,{0,0,w,h});return g;}
int main(int argc,char**argv){
  const int N=argc>1?atoi(argv[1]):400;const int W=160;
  const char*groups[]={"convex","polygon","curves","arcs","evenodd","stroke","strokecurve","dash","affine","persp","big"};
  const char*only=argc>2?argv[2]:nullptr;for(int gi=0;gi<11;++gi){if(only&&strcmp(only,groups[gi]))continue;double skm=0,sk32=0,sk8=0;Diff tot;double sm=0,om=0;double worst=-1;int bad=0;
   for(int k=0;k<N;++k){Rng r{std::mt19937(unsigned(gi*100000+k))};Case c;char b[256];auto pt=[&]{snprintf(b,sizeof b,"%.3f %.3f ",r.f(8,W-8),r.f(8,W-8));return std::string(b);};
    std::string g=groups[gi];
    if(g=="convex"){float cx=r.f(40,120),cy=r.f(40,120),rad=r.f(3,38);int n=r.i(3,9);float a0=r.f(0,6);for(int j=0;j<n;++j){snprintf(b,sizeof b,"%c%.3f %.3f ",j?'L':'M',cx+rad*cos(a0+j*6.2831853/n),cy+rad*sin(a0+j*6.2831853/n));c.d+=b;}c.d+="Z";}
    else if(g=="polygon"){int n=r.i(3,9);for(int j=0;j<n;++j)c.d+=(j?"L":"M")+pt();c.d+="Z";}
    else if(g=="curves"||g=="evenodd"||g=="affine"||g=="persp"){c.d="M"+pt();int n=r.i(1,5);for(int j=0;j<n;++j)c.d+=r.i(0,1)?"C"+pt()+pt()+pt():"Q"+pt()+pt();c.d+="Z";c.eo=g=="evenodd";}
    else if(g=="arcs"){c.d="M"+pt();for(int j=0;j<2;++j){snprintf(b,sizeof b,"A%.2f %.2f %.1f %d %d ",r.f(5,60),r.f(5,60),r.f(0,180),r.i(0,1),r.i(0,1));c.d+=b;c.d+=pt();}c.d+="Z";}
    else if(g=="big"){c.d="M"+pt()+"C"+pt()+pt()+pt();c.d+="Z";c.m=gfx::Matrix::translate(-900,-900)*gfx::Matrix::scale(12,12);}
    else{gfx::Stroke s;s.width=r.f(0.5f,14);s.cap=gfx::Stroke::Cap(r.i(0,2));s.join=gfx::Stroke::Join(r.i(0,2));c.d="M"+pt();int n=r.i(1,4);
      for(int j=0;j<n;++j)c.d+=g=="stroke"?"L"+pt():r.i(0,1)?"C"+pt()+pt()+pt():"Q"+pt()+pt();if(r.i(0,1))c.d+="Z";
      if(g=="dash"){s.dash={r.f(2,20),r.f(2,20)};s.dashOffset=r.f(-20,20);}c.s=s;}
    if(g=="affine")c.m=gfx::Matrix::translate(80,80)*gfx::Matrix::rotate(r.f(0,6))*gfx::Matrix::scale(r.f(.2f,1.5f),r.f(.2f,1.5f))*gfx::Matrix::translate(-80,-80);
    if(g=="persp"){c.m=gfx::Matrix{1,0,0,1,0,0,r.f(-.003f,.006f),r.f(-.003f,.006f),1};}
    Gray a=skia(c,W,W,sm),o=ours(c,W,W,om),tr=truth(c,W,W);Diff ds=compare(a,tr);skm+=ds.mean;sk32+=ds.over32;sk8+=ds.over8;a=tr;Diff d=compare(a,o);tot.max=std::max(tot.max,d.max);tot.mean+=d.mean;tot.over8+=d.over8;tot.over32+=d.over32;bad+=d.over32>0;
    double score=d.over32*1000+d.over8+d.max;if(score>worst){worst=score;savePair(("worst_"+g+".png").c_str(),a,o);FILE*f=fopen(("worst_"+g+".txt").c_str(),"w");fprintf(f,"%s\nm %g %g %g %g %g %g\n",c.d.c_str(),c.m.a,c.m.b,c.m.c,c.m.d,c.m.e,c.m.f);if(c.s){fprintf(f,"w %.9g cap %d join %d dash %zu\n",c.s->width,int(c.s->cap),int(c.s->join),c.s->dash.size());if(c.s->dash.size())fprintf(f,"%.9g %.9g off %.9g\n",c.s->dash[0],c.s->dash[1],c.s->dashOffset);fprintf(f,"%s\n",gfx::toSvgPath(gfx::strokeOutline(*gfx::parseSvgPath(c.d),*c.s,1)).c_str());}fclose(f);}
   }
   printf("%-12s ours: max %3d mean %.4f >8 %.2f >32 %.3f in %d cases | skia: mean %.4f >8 %.2f >32 %.3f | ms skia %.4f ours %.4f\n",groups[gi],tot.max,tot.mean/N,double(tot.over8)/N,double(tot.over32)/N,bad,skm/N,sk8/N,sk32/N,sm/N,om/N);
  }}
