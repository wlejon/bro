// Random scenes through Skia (CPU) and ours: scenes.exe N group
#include "common.h"
#include "gfx/canvas.h"
#include "gfx/cpu.h"
#include <include/core/SkMaskFilter.h>
#include <include/core/SkBlurTypes.h>
#include <include/core/SkColorFilter.h>
#include <include/core/SkImage.h>
#include <include/core/SkShader.h>
#include <include/core/SkPoint3.h>
#include <include/effects/SkGradient.h>
#include <include/effects/SkImageFilters.h>
#include <include/effects/SkLumaColorFilter.h>
#include <include/effects/SkPerlinNoiseShader.h>
#include <chrono>
#include <functional>
using gfx::Rect; using gfx::RRect;
static const int W=200;
static SkRect sk(const Rect&r){return SkRect::MakeLTRB(r.left,r.top,r.right,r.bottom);}
static SkRRect sk(const RRect&r){SkVector v[4];for(int k=0;k<4;++k)v[k]={r.radii[k].x,r.radii[k].y};SkRRect o;o.setRectRadii(sk(r.rect),v);return o;}
static SkMatrix sk(const gfx::Matrix&m){return SkMatrix::MakeAll(m.a,m.c,m.e,m.b,m.d,m.f,m.g,m.h,m.i);}
static SkColor4f sk(const gfx::Color&c){return {c.r,c.g,c.b,c.a};}
static SkBlendMode sk(gfx::Blend b){static const SkBlendMode t[]={SkBlendMode::kClear,SkBlendMode::kSrc,SkBlendMode::kDst,SkBlendMode::kSrcOver,SkBlendMode::kDstOver,SkBlendMode::kSrcIn,SkBlendMode::kDstIn,SkBlendMode::kSrcOut,SkBlendMode::kDstOut,SkBlendMode::kSrcATop,SkBlendMode::kDstATop,SkBlendMode::kXor,SkBlendMode::kPlus,SkBlendMode::kScreen,SkBlendMode::kOverlay,SkBlendMode::kDarken,SkBlendMode::kLighten,SkBlendMode::kColorDodge,SkBlendMode::kColorBurn,SkBlendMode::kHardLight,SkBlendMode::kSoftLight,SkBlendMode::kDifference,SkBlendMode::kExclusion,SkBlendMode::kMultiply,SkBlendMode::kHue,SkBlendMode::kSaturation,SkBlendMode::kColor,SkBlendMode::kLuminosity};return t[int(b)];}
struct Both { SkCanvas&s; gfx::Canvas&g; Rng&r;
  Rect rect(){float x=r.f(-20,170),y=r.f(-20,170),w=r.f(4,140),h=r.f(4,140);if(r.i(0,2)==0){x=std::round(x);y=std::round(y);w=std::round(w);h=std::round(h);}return Rect::xywh(x,y,w,h);}
  RRect rrect(){Rect b=rect();if(r.i(0,1)){float q=r.f(1,50);return RRect::make(b,q,q);}gfx::Point q[4];for(auto&p:q)p={r.f(0,50),r.f(0,50)};return RRect::make(b,q);}
  gfx::Color color(bool solid=false){return gfx::Color::rgba8(r.i(0,255),r.i(0,255),r.i(0,255),solid?255:r.i(30,255));}
  void both(const gfx::Paint&p,SkPaint&q){q.setColor4f(sk(p.color),nullptr);q.setAntiAlias(p.smooth);q.setBlendMode(sk(p.blend));if(p.stroke){q.setStyle(SkPaint::kStroke_Style);q.setStrokeWidth(p.stroke->width);q.setStrokeJoin(SkPaint::Join(int(p.stroke->join)));q.setStrokeCap(SkPaint::Cap(int(p.stroke->cap)));}if(p.blur>0)q.setMaskFilter(SkMaskFilter::MakeBlur(kNormal_SkBlurStyle,p.blur));}
};
static std::shared_ptr<std::vector<uint8_t>> picture(int w,int h){auto v=std::make_shared<std::vector<uint8_t>>(w*h*4);for(int y=0;y<h;++y)for(int x=0;x<w;++x){auto*p=&(*v)[(y*w+x)*4];p[0]=uint8_t(x*255/w);p[1]=uint8_t(y*255/h);p[2]=((x/4+y/4)&1)*200;p[3]=(x/8+y/8)%5?255:90;}return v;}
using K=gfx::Filter::Kind;
static gfx::FilterRef node(K k,std::array<float,6> p={},std::function<void(gfx::Filter&)> f={}){auto n=std::make_shared<gfx::Filter>();n->kind=k;n->p=p;if(f)f(*n);return n;}
static void scene(const std::string&g,Both&b){
  Rng&r=b.r;SkPaint q;gfx::Paint p;
  auto fill=[&](int n){for(int k=0;k<n;++k){gfx::Paint a;a.color=b.color();SkPaint c;b.both(a,c);RRect o=b.rrect();b.g.drawRRect(o,a);b.s.drawRRect(sk(o),c);}};
  auto turn=[&]{gfx::Matrix m=gfx::Matrix::translate(100,100)*gfx::Matrix::rotate(r.f(-3,3))*gfx::Matrix::scale(r.f(.4f,1.6f),r.f(.4f,1.6f))*gfx::Matrix::translate(-100,-100);b.g.concat(m);b.s.concat(sk(m));};
  {gfx::Paint a;a.color=b.color(true);a.blend=gfx::Blend::Src;SkPaint c;b.both(a,c);if(r.i(0,3)){b.g.drawAll(a);b.s.drawPaint(c);}}
  if(g=="rects"||g=="rrects"||g=="stroke"||g=="turned"||g=="hard"){if(g=="turned")turn();for(int k=0;k<6;++k){p.color=b.color();if(g=="hard")p.smooth=false;if(g=="stroke"){gfx::Stroke s;s.width=r.f(.5f,16);p.stroke=s;}SkPaint c;b.both(p,c);if(g=="rects"||g=="hard"||(g!="rrects"&&r.i(0,1))){Rect o=b.rect();b.g.drawRect(o,p);b.s.drawRect(sk(o),c);}else{RRect o=b.rrect();b.g.drawRRect(o,p);b.s.drawRRect(sk(o),c);}}}
  if(g=="gradient"){for(int k=0;k<4;++k){int n=r.i(2,5);std::vector<gfx::GradientStop> st;std::vector<SkColor4f> cs;std::vector<float> ps;float t=r.i(0,1)?0:r.f(0,.3f);for(int j=0;j<n;++j){auto c=b.color();st.push_back({t,c});cs.push_back(sk(c));ps.push_back(t);if(r.i(0,4))t=std::min(1.f,t+r.f(.05f,.5f));}
     auto tile=gfx::Tile(r.i(0,3));SkTileMode tm=tile==gfx::Tile::None?SkTileMode::kDecal:tile==gfx::Tile::Clamp?SkTileMode::kClamp:tile==gfx::Tile::Repeat?SkTileMode::kRepeat:SkTileMode::kMirror;
     SkGradient gr(SkGradient::Colors({cs.data(),cs.size()},{ps.data(),ps.size()},tm),{SkGradient::Interpolation::InPremul::kYes});gfx::Point a{r.f(0,200),r.f(0,200)},c{r.f(0,200),r.f(0,200)};SkPoint pts[2]={{a.x,a.y},{c.x,c.y}};SkPaint sp;sp.setAntiAlias(true);
     int kind=r.i(0,3);if(kind==0){p.shader=gfx::Shader::linear(a,c,st,tile);sp.setShader(SkShaders::LinearGradient(pts,gr));}
     else if(kind==1){float R=r.f(5,90);p.shader=gfx::Shader::radial(a,0,a,R,st,tile);sp.setShader(SkShaders::RadialGradient(pts[0],R,gr));}
     else if(kind==2){float r0=r.f(0,40),r1=r.f(41,90);p.shader=gfx::Shader::radial(a,r0,c,r1,st,tile);sp.setShader(SkShaders::TwoPointConicalGradient(pts[0],r0,pts[1],r1,gr));}
     else{gfx::Matrix m=gfx::Matrix::translate(a.x,a.y)*gfx::Matrix::rotate(1)*gfx::Matrix::translate(-a.x,-a.y);SkMatrix sm=sk(m);p.shader=gfx::Shader::sweep(a,0,1,st,tile,m);sp.setShader(SkShaders::SweepGradient(pts[0],0,360,gr,&sm));}
     Rect o=b.rect();b.g.drawRect(o,p);b.s.drawRect(sk(o),sp);}}
  if(g=="image"){int w=r.i(8,96),h=r.i(8,96);auto v=picture(w,h);auto im=gfx::Image::wrap(v->data(),w,h,false,v);SkPixmap pm(SkImageInfo::Make(w,h,kRGBA_8888_SkColorType,kUnpremul_SkAlphaType),v->data(),w*4);auto si=SkImages::RasterFromPixmapCopy(pm);
    for(int k=0;k<3;++k){int f=r.i(0,2);bool mip=r.i(0,1)&&f==1;Rect d=b.rect();Rect src=r.i(0,1)?Rect{0,0,float(w),float(h)}:Rect{r.f(0,w/2.f),r.f(0,h/2.f),r.f(w/2.f+1,float(w)),r.f(h/2.f+1,float(h))};bool in=r.i(0,1);
     SkSamplingOptions so=f==0?SkSamplingOptions():f==2?SkSamplingOptions(SkCubicResampler::Mitchell()):SkSamplingOptions(SkFilterMode::kLinear,mip?SkMipmapMode::kNearest:SkMipmapMode::kNone);gfx::Paint a;SkPaint c;b.both(a,c);
     b.g.drawImage(im,src,d,{gfx::Sampling::Filter(f),mip},a,in);b.s.drawImageRect(si,sk(src),sk(d),so,&c,in?SkCanvas::kStrict_SrcRectConstraint:SkCanvas::kFast_SrcRectConstraint);}}
  if(g=="clip"){for(int k=0;k<3;++k){int n=b.g.save();b.s.save();int c=r.i(1,3);for(int j=0;j<c;++j){int w=r.i(0,3);bool out=r.i(0,4)==0;auto op=out?SkClipOp::kDifference:SkClipOp::kIntersect;if(w==0){Rect o=b.rect().outset(20,20);b.g.clipRect(o,true,out);b.s.clipRect(sk(o),op,true);}else if(w==3){gfx::Path t;t.moveTo(r.f(0,200),r.f(0,200)).lineTo(r.f(0,200),r.f(0,200)).lineTo(r.f(0,200),r.f(0,200)).close();b.g.clipPath(t,out);b.s.clipPath(*SkParsePath::FromSVGString(gfx::toSvgPath(t).c_str()),op,true);}else{RRect o=b.rrect();b.g.clipRRect(o,out);b.s.clipRRect(sk(o),op,true);}}fill(3);b.g.restoreToCount(n);b.s.restore();}}
  if(g=="blend"){fill(3);for(int k=0;k<4;++k){p.blend=gfx::Blend(r.i(0,27));p.color=b.color();SkPaint c;b.both(p,c);Rect o=b.rect();if(getenv("V"))printf("mode %d %g,%g,%g,%g\n",int(p.blend),o.left,o.top,o.right,o.bottom);b.g.drawRect(o,p);b.s.drawRect(sk(o),c);}}
  if(g=="layer"){fill(2);for(int k=0;k<2;++k){gfx::Layer l;l.alpha=r.f(.2f,1);l.blend=gfx::Blend(r.i(0,2)?3:r.i(0,27));l.luminance=r.i(0,4)==0;SkPaint c;c.setAlphaf(l.alpha);c.setBlendMode(sk(l.blend));if(l.luminance)c.setColorFilter(SkLumaColorFilter::Make());bool cl=r.i(0,1);b.g.save();b.s.save();if(cl){RRect o=b.rrect();b.g.clipRRect(o);b.s.clipRRect(sk(o),true);}b.g.saveLayer(l);b.s.saveLayer(nullptr,&c);if(r.i(0,1))turn();fill(3);b.g.restore();b.s.restore();b.g.restore();b.s.restore();}}
  if(g=="shadow"){for(int k=0;k<3;++k){p.color=b.color();p.blur=r.f(.5f,20);SkPaint c;b.both(p,c);if(r.i(0,3)==0)turn();RRect o=r.i(0,1)?b.rrect():RRect::of(b.rect());int w=r.i(0,2);if(w==0){b.g.save();b.s.save();b.g.clipRRect(o);b.s.clipRRect(sk(o),true);b.g.drawAround(o,p);SkPathBuilder pb;pb.addRect(sk(o.rect.outset(200,200)));pb.addRRect(sk(o));pb.setFillType(SkPathFillType::kEvenOdd);b.s.drawPath(pb.detach(),c);b.g.restore();b.s.restore();}else{b.g.drawRRect(o,p);b.s.drawRRect(sk(o),c);}}}
  if(g.substr(0,2)=="f-"){std::string f=g.substr(2);fill(2);gfx::FilterRef n;sk_sp<SkImageFilter> s;auto c=b.color();SkColor sc=sk(c).toSkColor();
    float a=r.f(.5f,9),d=r.f(.5f,9);
    if(f=="blur"){n=node(K::Blur,{a,d});s=SkImageFilters::Blur(a,d,nullptr);}
    if(f=="offset"){n=node(K::Offset,{a,d});s=SkImageFilters::Offset(a,d,nullptr);}
    if(f=="matrix"){std::vector<float> m(20);for(int k=0;k<20;++k)m[k]=k==18?1:k%5==4?r.f(-.2f,.2f)*(k<15):k>=15?0:r.f(-.6f,1.2f);n=node(K::ColorMatrix,{},[&](auto&x){x.values=m;});s=SkImageFilters::ColorFilter(SkColorFilters::Matrix(m.data()),nullptr);}
    if(f=="linear"){n=node(K::ToLinear);s=SkImageFilters::ColorFilter(SkColorFilters::SRGBToLinearGamma(),nullptr);}
    if(f=="dropshadow"){n=node(K::Shadow,{a*3,d*3,a,a},[&](auto&x){x.color=c;});s=SkImageFilters::DropShadow(a*3,d*3,a,a,sc,nullptr);}
    if(f=="erode"){a=float(r.i(1,5));d=float(r.i(1,5));n=node(K::Erode,{a,d});s=SkImageFilters::Erode(a,d,nullptr);}
    if(f=="dilate"){a=float(r.i(1,5));d=float(r.i(1,5));n=node(K::Dilate,{a,d});s=SkImageFilters::Dilate(a,d,nullptr);}
    if(f=="noise"){bool fr=r.i(0,1);float fx=r.f(.01f,.2f),fy=r.f(.01f,.2f);int oc=r.i(1,4);float sd=float(r.i(0,50));SkISize t{100,80};bool st=r.i(0,1);Rect cr{20,20,120,100};n=node(K::Turbulence,{fx,fy,float(oc),sd,st?100.f:0,st?80.f:0},[&](auto&x){x.only=fr;x.crop=cr;});s=SkImageFilters::Shader(fr?SkShaders::MakeFractalNoise(fx,fy,oc,sd,st?&t:nullptr):SkShaders::MakeTurbulence(fx,fy,oc,sd,st?&t:nullptr),SkImageFilters::CropRect(sk(cr)));}
    if(f=="tile"){Rect t{40,40,float(r.i(60,100)),float(r.i(60,100))};Rect cr{10,10,180,190};n=node(K::Repeat,{},[&](auto&x){x.from=t;x.crop=cr;});s=SkImageFilters::Tile(sk(t),sk(cr),nullptr);}
    if(f=="displace"){float sc2=r.f(5,40);auto t=node(K::Blur,{6,6});n=node(K::Displace,{sc2,0,1},[&](auto&x){x.in={nullptr,t};});s=SkImageFilters::DisplacementMap(SkColorChannel::kR,SkColorChannel::kG,sc2,SkImageFilters::Blur(6,6,nullptr),nullptr);}
    if(f=="diffuse"||f=="specular"){int lk=r.i(0,2);float sf=r.f(1,8),kd=r.f(.5f,1.5f),ex=r.f(1,20);Rect cr{0,0,200,200};auto bl=node(K::Blur,{4,4});auto sb=SkImageFilters::Blur(4,4,nullptr);gfx::Filter::Light L;L.kind=gfx::Filter::Light::Kind(lk);float x=r.f(0,200),y=r.f(0,200),z=r.f(20,100);if(lk==0){float az=r.f(0,6),el=r.f(.2f,1.4f);L.at={cos(az)*cos(el),sin(az)*cos(el),sin(el)};}else L.at={x,y,z};L.target={100,100,0};L.exponent=ex/4;L.cone=r.f(20,60);
      c.a=1;sc=sk(c).toSkColor();n=node(f=="diffuse"?K::Diffuse:K::Specular,{sf,kd,ex},[&](auto&q){q.light=L;q.color=c;q.crop=cr;q.in={bl};});SkPoint3 P{L.at[0],L.at[1],L.at[2]},T{100,100,0};SkImageFilters::CropRect C(sk(cr));bool df=f=="diffuse";
      s=lk==0?(df?SkImageFilters::DistantLitDiffuse(P,sc,sf,kd,sb,C):SkImageFilters::DistantLitSpecular(P,sc,sf,kd,ex,sb,C)):lk==1?(df?SkImageFilters::PointLitDiffuse(P,sc,sf,kd,sb,C):SkImageFilters::PointLitSpecular(P,sc,sf,kd,ex,sb,C)):(df?SkImageFilters::SpotLitDiffuse(P,T,L.exponent,L.cone,sc,sf,kd,sb,C):SkImageFilters::SpotLitSpecular(P,T,L.exponent,L.cone,sc,sf,kd,ex,sb,C));}
    if(f=="arith"){auto t=node(K::Offset,{20,10});float k[4]={r.f(-1,1),r.f(0,1),r.f(0,1),r.f(-.2f,.3f)};Rect cr{0,0,200,200};n=node(K::Arithmetic,{k[0],k[1],k[2],k[3]},[&](auto&x){x.in={nullptr,t};x.crop=cr;});s=SkImageFilters::Arithmetic(k[0],k[1],k[2],k[3],true,nullptr,SkImageFilters::Offset(20,10,nullptr),SkImageFilters::CropRect(sk(cr)));}
    if(f=="backdrop"){n=node(K::Blur,{a,a},[](auto&x){x.tile=gfx::Tile::Clamp;});s=SkImageFilters::Blur(a,a,SkTileMode::kClamp,nullptr);Rect o=b.rect();b.g.save();b.s.save();b.g.clipRect(o);b.s.clipRect(sk(o),true);b.g.saveLayer(gfx::Layer{1,gfx::Blend::SrcOver,false,nullptr,n,{}});SkRect so=sk(o);b.s.saveLayer(SkCanvas::SaveLayerRec(&so,nullptr,s.get(),0));b.g.restore();b.s.restore();b.g.restore();b.s.restore();return;}
    gfx::Layer l;l.filter=n;SkPaint lp;lp.setImageFilter(s);if(r.i(0,2)==0){b.g.scale(1.5f,1.5f);b.s.scale(1.5f,1.5f);}b.g.saveLayer(l);b.s.saveLayer(nullptr,&lp);fill(2);b.g.restore();b.s.restore();}
}
int main(int argc,char**argv){int N=atoi(argv[1]);std::string g=argv[2];int only=argc>3?atoi(argv[3]):-1;int mx=0,bad=0;double mean=0,o8=0,o32=0,sm=0,om=0,worst=-1;int wk=0;
  for(int k=0;k<N;++k){if(only>=0&&k!=only)continue;SkBitmap bm;bm.allocPixels(SkImageInfo::Make(W,W,kRGBA_8888_SkColorType,kPremul_SkAlphaType));bm.eraseColor(0);std::vector<uint8_t> px(W*W*4);
    {SkCanvas c(bm);Rng r1{std::mt19937(k)};gfx::DisplayList l;gfx::Canvas gc(l,W,W);Both b{c,gc,r1};scene(g,b);gc.restoreToCount(1);auto t=std::chrono::steady_clock::now();gfx::draw(l,{px.data(),W*4,{0,0,W,W}});om+=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-t).count();}
    int m=0,n8=0,n32=0;double s=0;for(int i=0;i<W*W;++i){int e=0;for(int j=0;j<4;++j)e=std::max(e,std::abs(int(((uint8_t*)bm.getPixels())[i*4+j])-px[i*4+j]));m=std::max(m,e);s+=e;n8+=e>8;n32+=e>32;}
    mx=std::max(mx,m);mean+=s/(W*W);o8+=n8;o32+=n32;bad+=n32>20;double sc=n32*100.+n8+s*1e-3;
    if(sc>worst){worst=sc;wk=k;SkBitmap o;o.allocN32Pixels(W*3+8,W);o.eraseColor(SK_ColorRED);SkCanvas c(o);SkPaint bg;auto put=[&](int x0,auto fn){for(int y=0;y<W;++y)for(int x=0;x<W;++x){auto v=fn(y*W+x);*o.getAddr32(x0+x,y)=v;}};auto comp=[](const uint8_t*p,int i){int g=((i%200/8+i/200/8)&1)?200:255;auto f=[&](int c){return p[c]+g*(255-p[3])/255;};return SkColorSetARGB(255,f(0),f(1),f(2));};
      put(0,[&](int i){return comp((uint8_t*)bm.getPixels()+i*4,i);});put(W+4,[&](int i){return comp(&px[i*4],i);});put(2*W+8,[&](int i){auto e=[&](int j){return std::min(255,4*std::abs(int(((uint8_t*)bm.getPixels())[i*4+j])-px[i*4+j]));};return SkColorSetARGB(255,std::max(e(0),e(3)),std::max(e(1),e(3)),std::max(e(2),e(3)));});
      save("s_"+g+".png",o);}
  }
  if(only>=0)N=1;printf("%-12s max %3d mean %.3f  >8 %.1f  >32 %.2f  bad %d (worst %d)  ours %.3f ms\n",g.c_str(),mx,mean/N,o8/N,o32/N,bad,wk,om/N);}
