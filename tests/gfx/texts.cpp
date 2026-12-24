// Text through Skia (CPU) and ours: texts.exe N group [case]
#include "common.h"
#include "gfx/cpu.h"
#include "gfx/font.h"
#include <include/core/SkFont.h>
#include <include/core/SkFontMetrics.h>
#include <include/core/SkFontMgr.h>
#include <include/core/SkTypeface.h>
#ifdef _WIN32
#include <include/ports/SkTypeface_win.h>
static sk_sp<SkFontMgr> fonts(){return SkFontMgr_New_DirectWrite();}
static const char*kFonts[]={"Arial","Segoe UI","Times New Roman","Consolas","Georgia","Verdana","Calibri","Cambria","Comic Sans MS","Impact"};
static const char*kEmoji="Segoe UI Emoji";
static const SkFontHinting kHint=SkFontHinting::kNormal;
#elif defined(__APPLE__)
#include <include/ports/SkFontMgr_mac_ct.h>
static sk_sp<SkFontMgr> fonts(){return SkFontMgr_New_CoreText(nullptr);}
static const char*kFonts[]={"Arial","Helvetica Neue","Times New Roman","Menlo","Georgia","Verdana","Courier New","Avenir","Comic Sans MS","Impact"};
static const char*kEmoji="Apple Color Emoji";
static const SkFontHinting kHint=SkFontHinting::kNormal;
#else
#include <include/ports/SkFontMgr_fontconfig.h>
#include <include/ports/SkFontScanner_FreeType.h>
static sk_sp<SkFontMgr> fonts(){return SkFontMgr_New_FontConfig(nullptr,SkFontScanner_Make_FreeType());}
static const char*kFonts[]={"Liberation Sans","Liberation Serif","Liberation Mono","DejaVu Sans","DejaVu Serif","DejaVu Sans Mono","Noto Sans","Noto Serif","Liberation Sans","DejaVu Sans"};
static const char*kEmoji="Noto Color Emoji";
static const SkFontHinting kHint=SkFontHinting::kSlight;
#endif
#include <chrono>
static const int W=400,H=160;
static char32_t next(const char*&p){unsigned c=(unsigned char)*p++;if(c<0x80)return c;int n=c>=0xF0?3:c>=0xE0?2:1;char32_t v=c&(0x3F>>n);while(n--)v=v<<6|((unsigned char)*p++&0x3F);return v;}
int main(int argc,char**argv){int N=atoi(argv[1]);std::string g=argv[2];int only=argc>3?atoi(argv[3]):-1;auto mgr=fonts();
 const char*words[]={"Hamburgefonstiv 0123","The quick brown fox","jumps, over: (lazy) dogs!","WAVE Typography @ 12px","miniatures & lilliput"};
 int mx=0,bad=0;double mean=0,o8=0,o32=0,worst=-1,ms=0;int wk=0;double ink=0;
 for(int k=0;k<N;++k){if(only>=0&&k!=only)continue;Rng r{std::mt19937(k)};std::vector<uint8_t> px(W*H*4);SkBitmap bm;bm.allocPixels(SkImageInfo::Make(W,H,kRGBA_8888_SkColorType,kPremul_SkAlphaType));
  bool emoji=g=="emoji";const char*fam=emoji?kEmoji:kFonts[r.i(0,9)];int wt=r.i(0,2)==0?700:400;bool it=r.i(0,3)==0;float size=g=="big"?r.f(60,300):r.i(0,1)?float(r.i(9,40)):r.f(8,48);
  gfx::Font f;f.face=gfx::matchFamily(fam,{wt,it});f.size=size;auto tf=mgr->matchFamilyStyle(fam,SkFontStyle(wt,5,it?SkFontStyle::kItalic_Slant:SkFontStyle::kUpright_Slant));if(!f.face||!tf){printf("no face %s\n",fam);continue;}
  SkFont sf(tf,size);sf.setEdging(SkFont::Edging::kAntiAlias);sf.setSubpixel(true);sf.setHinting(kHint);if(g=="full"){f.hint=gfx::Hint::Full;sf.setHinting(SkFontHinting::kNormal);}if(g=="none"){f.hint=gfx::Hint::None;sf.setHinting(SkFontHinting::kNone);sf.setLinearMetrics(true);sf.setBaselineSnap(false);}
  if(g=="bold"){f.bold=true;sf.setEmbolden(true);}if(g=="skew"){f.skewX=-.25f;sf.setSkewX(-.25f);}
  SkFontMetrics sm;sf.getMetrics(&sm);auto om=f.metrics();auto near=[&](float a,float b,const char*w){if(std::fabs(a-b)>1e-3f*size)printf("%s %s: %g vs %g\n",fam,w,a,b);};
  near(sm.fAscent,om.ascent,"ascent");near(sm.fDescent,om.descent,"descent");near(sm.fLeading,om.leading,"leading");near(sm.fTop,om.top,"top");near(sm.fBottom,om.bottom,"bottom");near(sm.fXHeight,om.xHeight,"x");near(sm.fCapHeight,om.capHeight,"cap");near(sm.fUnderlinePosition,om.underline,"ul");near(sm.fStrikeoutPosition,om.strikeout,"so");near(sm.fUnderlineThickness,om.underlineThickness,"ut");
  const char*t=emoji?"\xF0\x9F\x98\x80\xF0\x9F\x90\xB6\xE2\x9D\xA4\xF0\x9F\x9A\x80\xF0\x9F\x8E\x89":g=="big"?"Rag":words[r.i(0,4)];std::vector<uint16_t> gl;std::vector<gfx::Point> at;std::vector<SkPoint> sp;float x=10;
  for(const char*p=t;*p;){char32_t c=next(p);uint16_t a=f.glyph(c),b=sf.unicharToGlyph(c);if(a!=b)printf("glyph %d vs %d\n",a,b);gl.push_back(a);at.push_back({x,0});sp.push_back({x,0});float w=f.advance(a);near(w,sf.getWidth(b),"advance");x+=w;}
  gfx::Color c=gfx::Color::rgba8(r.i(0,255),r.i(0,255),r.i(0,255),r.i(0,1)?255:r.i(60,255)),bg=gfx::Color::rgba8(r.i(0,255),r.i(0,255),r.i(0,255));
  if(getenv("GREY")){float v=atoi(getenv("GREY"))/255.f;c={v,v,v,1};bg={1-v,1-v,1-v,1};}if(getenv("UP")){wt=400;it=false;f.face=gfx::matchFamily(fam,{wt,it});sf.setTypeface(mgr->matchFamilyStyle(fam,SkFontStyle()));}
  gfx::Matrix m=gfx::Matrix::translate(r.f(0,4),g=="big"?140:r.f(50,90));if(g=="turned")m=gfx::Matrix::translate(20,60)*gfx::Matrix::rotate(r.f(-.3f,.5f))*gfx::Matrix::scale(r.f(.6f,1.4f),r.f(.6f,1.4f));if(g=="scaled")m=m*gfx::Matrix::scale(r.f(.5f,2),r.f(.5f,2));
  SkCanvas sc(bm);sc.clear(SkColor4f{bg.r,bg.g,bg.b,1});SkPaint q;q.setAntiAlias(true);q.setColor4f({c.r,c.g,c.b,c.a},nullptr);sc.setMatrix(SkMatrix::MakeAll(m.a,m.c,m.e,m.b,m.d,m.f,0,0,1));sc.drawGlyphs({gl.data(),gl.size()},{sp.data(),sp.size()},{0,0},sf,q);
  gfx::DisplayList l;gfx::Canvas gc(l,W,H);gc.clear(bg);gc.setMatrix(m);gfx::Paint p;p.color=c;auto t0=std::chrono::steady_clock::now();gfx::drawGlyphs(gc,f,gl,at,p);gfx::draw(l,{px.data(),W*4,{0,0,W,H}});ms+=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-t0).count();
  auto*s=(uint8_t*)bm.getPixels();int mm=0,n8=0,n32=0;double sum=0;for(int i=0;i<W*H;++i){int e=0;for(int j=0;j<4;++j)e=std::max(e,std::abs(int(s[i*4+j])-px[i*4+j]));mm=std::max(mm,e);sum+=e;n8+=e>8;n32+=e>32;}
  mx=std::max(mx,mm);mean+=sum/(W*H);o8+=n8;o32+=n32;bad+=n32>0;double z=n32*100.+n8+sum*1e-3;
  if(z>worst){worst=z;wk=k;SkBitmap o;o.allocN32Pixels(W*2,H*2);o.eraseColor(SK_ColorRED);for(int y=0;y<H;++y)for(int xx=0;xx<W;++xx){int i=(y*W+xx)*4;*o.getAddr32(xx,y)=SkColorSetRGB(s[i],s[i+1],s[i+2]);*o.getAddr32(xx+W,y)=SkColorSetRGB(px[i],px[i+1],px[i+2]);auto d=[&](int j){return std::min(255,4*std::abs(int(s[i+j])-px[i+j]));};*o.getAddr32(xx,y+H)=SkColorSetRGB(d(0),d(1),d(2));}save("t_"+g+".png",o);if(only>=0)printf("%s %g wt %d it %d\n",fam,size,wt,it);}
 }
 if(only>=0)N=1;printf("%-8s max %3d mean %.3f  >8 %.1f  >32 %.2f  bad %d (worst %d)  ours %.3f ms\n",g.c_str(),mx,mean/N,o8/N,o32/N,bad,wk,ms/N);}
