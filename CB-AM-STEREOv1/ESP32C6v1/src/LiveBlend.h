// SPDX-License-Identifier: GPL-3.0-or-later
// V14 PCM12. Consume at most one received byte per 40 kHz pair.
// The parser and its state must be accessible while the radio owns the bus.
#pragma once
namespace isb {
struct LiveBlend {
  int request, applied;
  unsigned accepted, rejected, last;
  uint8_t state, digits, value;
  void init(int q8=-1){
    request=q8;applied=q8<0?0:q8;
    state=digits=value=0;accepted=rejected=last=0;
  }
  // False returns the first byte of a normal command to the outer parser.
  // No response bytes for BLEND (including malformed values) within PCMR.
  FAST bool consume(unsigned ch,unsigned sample){
    if(state && sample-last>=4800u){state=0;++rejected;}
    if(!state){
      if(ch=='\n'||ch=='\r'||ch==' '||ch=='\t')return true;
      if(ch!='B')return false;
      state=1;last=sample;digits=value=0;return true;
    }
    last=sample;
    if(ch=='\r')return true;
    if(ch=='\n'){
      if((state==6||state==7)&&digits){
        request=(unsigned(value)*256u+50u)/100u;
        ++accepted;
      }else ++rejected;
      state=0;return true;
    }
    if(state<5){
      unsigned expect=state==1?'L':state==2?'E':state==3?'N':'D';
      if(ch!=expect)state=8;else ++state;
    }else if(ch==' '||ch=='\t'){
      if(state==5)state=6;
      if(state==6 && digits)state=7;
    }else if(state==6 && ch>='0' && ch<='9'){
      unsigned v=unsigned(value)*10u+(ch-'0');
      if(v>100)state=8;else {value=uint8_t(v);digits=1;}
    }else state=8;
    return true;
  }
  FAST int side(int difference,bool locked){
    int to=locked?(request<0?256:request):0;
    if(applied<to)++applied;else if(applied>to)--applied;
    return (difference*applied)>>8;
  }
};
} // namespace isb
