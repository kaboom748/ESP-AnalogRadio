// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// ESP-AnalogRadio WemosV16SoloOpt V3, platform.cpp (e1c6373), adapted for
// the D1 AM stream. Non-stock clock only inside the masked TX section.
// No flash, SDK, logging or dynamic allocation while the APB is boosted.
extern "C" {
  uint8_t rom_i2c_readReg(uint8_t,uint8_t,uint8_t);
  void rom_i2c_writeReg(uint8_t,uint8_t,uint8_t,uint8_t);
}
namespace isb {
struct RadioClock {
  static constexpr unsigned CPU=0x3ff00014u, DIV=0x60000014u, CAL=0x60000d40u;
  static constexpr unsigned QCTL=0x6000036cu,QRES=0x60000370u,RTC=0x6000071cu;
  static constexpr unsigned FRC=0x60000624u,FCTL=0x60000628u;
  static constexpr unsigned ready=0x80000000u,periods=1000;
  struct Ticks {
    uint32_t cpu,bus,xtal;
    FAST bool valid(unsigned target) const {
      if(xtal<10000 || xtal>1000000 || cpu>8000000 || bus>60000)return false;
      return cpu*26>=(target-3)*xtal && cpu*26<=(target+3)*xtal &&
        bus*6656>=(target/2-2)*xtal && bus*6656<=(target/2+2)*xtal;
    }
    unsigned khz(bool peripheral=false) const {
      return xtal?unsigned((uint64_t(peripheral?bus*256:cpu)*26000u)/xtal):0;
    }
  } fast,stock;
  unsigned dport,divider,cal,error;
  bool changed,verified,restored;
  static FAST void barrier(){__asm__ volatile("memw\n\tisync" ::: "memory");}
  static HOT void measure(Ticks &t){
    t.cpu=t.bus=t.xtal=0;
    wr(QCTL,periods);barrier();
    const unsigned rtc=rd(RTC),timer=rd(FRC),start=tick();
    wr(QCTL,ready|periods);barrier();
    bool busy=false;
    while(tick()-start<8000000u){
      unsigned v=rd(QRES);
      if(!(v&ready)){busy=true;continue;}
      if(!busy)continue;
      unsigned cycles=tick()-start,dt=rd(FRC)-timer,elapsed=rd(RTC)-rtc;
      if(elapsed>=periods && elapsed<=periods+1){
        t.cpu=cycles;t.bus=dt;t.xtal=v&0xfffffu;
      }
      break;
    }
    wr(QCTL,periods);barrier();
    wr(0x60000914u,0x73);
  }
  static FAST void pll(uint8_t d){
    rom_i2c_writeReg(103,4,1,d);
    rom_i2c_writeReg(103,4,2,0x91);
  }
  static FAST void calibration(unsigned c){
    wr(CAL,(rd(CAL)&~0x0cu)|c);barrier();
  }
  HOT bool profile(uint8_t d,unsigned c){
    return (rd(FCTL)&0x8cu)==0x88u && rd(CPU)==dport &&
      (rd(CAL)&12u)==c && rom_i2c_readReg(103,4,1)==d &&
      rom_i2c_readReg(103,4,2)==0x91;
  }
  static HOT bool drain(){
    const unsigned start=tick();
    while((rd(UST)>>16)&255u)if(tick()-start>6000000u)return false;
    unsigned last=tick();
    while(tick()-last<3000u){}
    return true;
  }
  HOT bool enter(){
    dport=rd(CPU);divider=rd(DIV);cal=rd(CAL)&12u;
    if(!(dport&1u) || !profile(0x88,cal) || !drain() ||
        !(rom_i2c_readReg(98,1,7)&128u)){error=1;return false;}
    changed=true;
    calibration(8);
    if((rd(CAL)&12u)!=8){error=2;return false;}
    // Switch the PLL at 1x so the CPU never doubles an unsettled clock.
    wr(CPU,dport&~1u);barrier();
    unsigned pause=tick();
    while(tick()-pause<1600u){}
    pll(0xc8);
    pause=tick();
    while(tick()-pause<32000u){}
    wr(CPU,dport);barrier();
    measure(fast);measure(fast);
    if(!fast.valid(320) || !profile(0xc8,8) ||
        !(rom_i2c_readReg(98,1,7)&128u)){error=3;return false;}
    // 160 MHz APB / 107 = 1.4953 Mbaud. Only issue grants after switching.
    wr(DIV,107);barrier();
    if((rd(DIV)&0xfffffu)!=107){error=4;return false;}
    verified=true;return true;
  }
  HOT void leave(){
    if(!changed)return;
    if(!drain())error=5;
    wr(CPU,dport&~1u);barrier();
    pll(0x88);calibration(cal);
    pll(0x88);wr(CPU,dport);barrier();
    wr(DIV,divider);barrier();
    measure(stock);measure(stock);
    if(!stock.valid(160))measure(stock);
    restored=profile(0x88,cal) && rd(DIV)==divider && stock.valid(160);
    // Never resume flash execution or SDK timers at an unknown frequency.
    if(!restored)for(;;)__asm__ volatile("nop");
  }
};
static RadioClock txClock;
} // namespace isb

