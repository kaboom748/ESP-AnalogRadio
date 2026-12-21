// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Included by service.cpp after the DSP. All changes are volatile and
// made outside the 144 kpair/s loop. There is no path from here to key().
namespace power {
struct Curve { unsigned lo,mid,hi; };
struct Plan {
  unsigned apwr,trim256,gain,rf,bb,band;
  bool keyed;
};
static Curve curve24{};
#if CONFIG_IDF_TARGET_ESP32C5
static Curve curve5{};
#endif
static Plan last{};

static Curve *curve(unsigned band) {
  if(band==24)return &curve24;
#if CONFIG_IDF_TARGET_ESP32C5
  if(band==5)return &curve5;
#endif
  return nullptr;
}
// Anchors are extra *attenuation* at APWR 0, 96 and 191, in units of
// 1/8 dB. Interpolate to 1/256 dB so the control never steps backwards.
static bool make(const Curve &c,unsigned apwr,unsigned band,Plan &p) {
  if(apwr>isb::txApwrMax||c.lo>48||c.mid>48||c.hi>48||!curve(band))return false;
  const bool low=apwr<=96;
  const unsigned x=low?apwr:apwr-96, n=low?96:95;
  const unsigned a=low?c.lo:c.mid, b=low?c.mid:c.hi;
  const unsigned trim=(32u*((n-x)*a+x*b)+n/2)/n;
  const int gain=isb::apwrGain(apwr,2660,511,511,trim);
  if(gain<=0 || gain>(2660<<(isb::txFraction-16)))return false;
  p={apwr,trim,unsigned(gain),0,0,band,false};
  return true;
}
static bool prepare(unsigned band,unsigned apwr) {
  last={};
  const Curve *c=curve(band);
  return c && make(*c,apwr,band,last);
}
static bool checked(const Curve &c,unsigned band) {
  unsigned previous=UINT32_MAX;
  for(unsigned k=0;k<=isb::txApwrMax;++k){
    Plan p;
    if(!make(c,k,band,p) || p.gain>=previous ||
       p.gain>unsigned(isb::apwrGain(k,2660,511,511)))return false;
    previous=p.gain;
  }
  return true;
}
static void diagnostics() {
  info("OK DIAG TXPOWER apwr=%u rf=%u bb=%u coarse8=0 digital8=%u gainq20=%u trim256=%u band=%u keyed=%u\n",
       last.apwr,last.rf,last.bb,last.apwr,last.gain,last.trim256,last.band,unsigned(last.keyed));
}
static void printCurve(unsigned band,const Curve &c){
  info("OK TXCAL %u %u %u %u\n",band,c.lo,c.mid,c.hi);
}
// Strictly bounded fields. Ignore neither a trailing token nor overlong digits.
static bool field(const char *&p,unsigned &value) {
  if(*p!=' ')return false;
  ++p;
  const char *first=p;
  value=0;
  while(*p>='0' && *p<='9'){
    if(p-first>=3)return false;
    value=10u*value+unsigned(*p-'0');
    ++p;
  }
  return p!=first;
}
static bool command(const char *line) {
  if(!strcmp(line,"TXCAL?")){
    printCurve(24,curve24);
#if CONFIG_IDF_TARGET_ESP32C5
    printCurve(5,curve5);
#endif
    return true;
  }
  if(!strncmp(line,"TXCAL ",6)){
    const char *s=line+5;
    Curve c{};
    unsigned band;
    if(field(s,band)&&field(s,c.lo)&&field(s,c.mid)&&field(s,c.hi)&&!*s&&checked(c,band)){
      *curve(band)=c;
      printCurve(band,c);
    }else info("ERR TXCAL\n");
    return true;
  }
  if(!strncmp(line,"TXPLAN ",7)){
    const char *s=line+6;
    Plan p{};
    unsigned band,apwr;
    if(field(s,band)&&field(s,apwr)&&!*s&&curve(band)&&make(*curve(band),apwr,band,p)){
      info("OK TXPLAN band=%u apwr=%u trim256=%u gainq20=%u\n",band,apwr,p.trim256,p.gain);
    }else info("ERR TXPLAN\n");
    return true;
  }
  return false;
}
} // namespace power
