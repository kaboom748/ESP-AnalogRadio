// SPDX-License-Identifier: GPL-3.0-or-later
// ESP32-C5. Modem diagnostic route based on ESPsoup and ZSDR ring measurements.
// No solder bridges. Do not attach loads to the eight matrix pads below.
#pragma once
#include "driver/gpio.h"
#include "esp_rom_gpio.h"
#include "esp_private/gdma.h"
#include "hal/dma_types.h"
#include "hal/parlio_ll.h"
#include "soc/gpio_sig_map.h"
#include "c5_radio.h"
#include "esp_wifi.h"
namespace iqbus {
constexpr unsigned NP=12, BLOCK=4000;
static const int pins[]={0,1,3,4,5,7,10,23};
static constexpr unsigned LANE=0x600a9018, MODE=0x600a9008;
alignas(16) static dma_descriptor_t desc[NP];
alignas(16) static uint32_t ring[NP][BLOCK/4];
static gdma_channel_handle_t chan;
static bool connected,running,mapped;
static unsigned oldLane,oldMode,step;
static int side=1,iqOrder=1;
struct Stats{unsigned blocks,fault,late,peak,first,elapsed,sat,active,high,low;};
static Stats st;
static inline uint32_t tick(){uint32_t a;asm volatile("rdcycle %0":"=r"(a));return a;}
static inline void fence(){asm volatile("fence iorw,iorw":::"memory");}
static void stop(){
 auto *d=&PARL_IO;
 if(mapped){
   parlio_ll_rx_start_soft_recv(d,false);
   parlio_ll_rx_start(d,false);
   if(running){gdma_stop(chan);running=false;}
   parlio_ll_rx_enable_clock(d,false);
   parlio_ll_enable_bus_clock(0,false);
   for(int pin:pins)gpio_reset_pin((gpio_num_t)pin);
   REG_WRITE(LANE,oldLane); REG_WRITE(MODE,oldMode);
   fence(); mapped=false;
 }
 if(connected){gdma_disconnect(chan);connected=false;}
 if(chan){gdma_del_channel(chan);chan=nullptr;}
 c5_radio_idle();
}
static esp_err_t start(uint64_t hz,int fine,int gain,int lsb,int order){
 st={};
 if(lsb<0||lsb>6||gain<0||gain>83||abs(fine)>50000)return ESP_ERR_INVALID_ARG;
 // IF exactly 12.5 periods per 25 us. Shift final 500 Hz rounding in software.
 uint64_t f=hz+fine;
 side=f<(c5_frequency_is_5g(hz)?C5_RF_5_TX_MIN_HZ:C5_RF_24_TX_MIN_HZ)+500000u?-1:1; iqOrder=order;
 c5_radio_set_rx_gain(gain);
 esp_err_t e=c5_radio_receive(f-side*500000,0);
 if(e!=ESP_OK)return e;
 int64_t residual=(int64_t(f)-int64_t(c5_radio_frequency_hz())-side*500000);
 step=uint32_t(residual*4294967296LL/40000);
 gdma_channel_alloc_config_t a={};
 a.direction=GDMA_CHANNEL_DIRECTION_RX;
 if((e=gdma_new_ahb_channel(&a,&chan))!=ESP_OK)return e;
 if((e=gdma_connect(chan,GDMA_MAKE_TRIGGER(GDMA_TRIG_PERIPH_PARLIO,0)))!=ESP_OK)return e;
 connected=true;
 gdma_transfer_config_t tr={};tr.max_data_burst_size=16;
 if((e=gdma_config_transfer(chan,&tr))!=ESP_OK)return e;
 gdma_strategy_config_t strat={};strat.owner_check=false;
 if((e=gdma_apply_strategy(chan,&strat))!=ESP_OK)return e;
 for(unsigned j=0;j<NP;j++){
   desc[j]={};desc[j].dw0.size=BLOCK;desc[j].dw0.owner=1;
   desc[j].buffer=ring[j];desc[j].next=&desc[(j+1)%NP];
 }
 auto *d=&PARL_IO;
 parlio_ll_enable_bus_clock(0,true);
 parlio_ll_reset_register(0);
 parlio_ll_rx_set_clock_source(d,PARLIO_CLK_SRC_PLL_F240M);
 hal_utils_clk_div_t div={};div.integer=6;
 parlio_ll_rx_set_clock_div(d,&div);
 parlio_ll_rx_enable_clock(d,true);
 parlio_ll_rx_reset_clock(d);
 parlio_ll_rx_set_bus_width(d,8);
 parlio_ll_rx_set_sample_clock_edge(d,PARLIO_SAMPLE_EDGE_POS);
 parlio_ll_rx_set_bit_pack_order(d,PARLIO_BIT_PACK_ORDER_LSB);
 parlio_ll_rx_enable_clock_gating(d,false);
 parlio_ll_rx_enable_timeout(d,false);
 parlio_ll_rx_set_soft_recv_mode(d);
 parlio_ll_rx_set_recv_bit_len(d,NP*BLOCK*8);
 parlio_ll_rx_set_eof_condition(d,PARLIO_LL_RX_EOF_COND_RX_FULL);
 parlio_ll_rx_reset_fifo(d);
 oldMode=REG_READ(MODE);oldLane=REG_READ(LANE);mapped=true;
 // Diagnostic bus only. Do not transfer SRAM ownership to the dump engine.
 REG_WRITE(MODE,(oldMode&~(0x7fu<<17))|(15u<<17));
 REG_WRITE(LANE,(oldLane&0xfe000000u)|0x016da658u);
 fence();
 for(int j=0;j<8;j++){
   gpio_num_t pin=(gpio_num_t)pins[j];
   gpio_config_t cfg={};cfg.pin_bit_mask=1ULL<<pin;cfg.mode=GPIO_MODE_INPUT_OUTPUT;
   if((e=gpio_config(&cfg))!=ESP_OK)return e;
   gpio_set_drive_capability(pin,GPIO_DRIVE_CAP_0);
   esp_rom_gpio_connect_out_signal(pin,MODEM_DIAG0_IDX+lsb+(j&3)+(j>=4?10:0),false,false);
   esp_rom_gpio_connect_in_signal(pin,PARL_RX_DATA0_IDX+j,false);
 }
 d->reg_update.rx_reg_update=1;
 uint32_t at=tick();while(d->reg_update.rx_reg_update){if(tick()-at>240000)return ESP_ERR_TIMEOUT;}
 if((e=gdma_reset(chan))!=ESP_OK)return e;
 if((e=gdma_start(chan,(intptr_t)desc))!=ESP_OK)return e;
 running=true;
 return ESP_OK;
}
static inline __attribute__((always_inline)) int pair(uint32_t x){
 // Sum four signed nibbles in each branch. The shared bias cancels in the mixer.
 x^=0x88888888u;
 uint32_t lo=((x&0x0f0f0f0fu)*0x01010101u)>>24;
 uint32_t hi=(((x>>4)&0x0f0f0f0fu)*0x01010101u)>>24;
 return int(hi<<16)+int(lo);
}
static inline __attribute__((always_inline)) int quarter(const uint32_t *p){
 return pair(p[0])+pair(p[2])+pair(p[4]);
}
static inline __attribute__((always_inline)) void mix(const uint32_t* p,int &i,int &q){
 int ac=0,bd=0;
 for(int k=0;k<12;k++,p+=20){
   ac+=quarter(p)-quarter(p+10);
   bd+=quarter(p+5)-quarter(p+15);
 }
 int ai=(ac+32768)>>16,aq=int16_t(ac);
 int bi=(bd+32768)>>16,bq=int16_t(bd);
 // iqOrder chooses polarity only; the carrier loop recovers common phase.
 i=ai+side*iqOrder*bq;q=iqOrder*aq-side*bi;
}
static void IRAM_ATTR __attribute__((noinline,optimize("O3"))) run(bool (*callback)(int,int)){
 auto *d=&PARL_IO;
 uint32_t saved;asm volatile("csrrci %0, mstatus, 8":"=r"(saved)::"memory");
 parlio_ll_rx_start(d,true);
 parlio_ll_rx_start_soft_recv(d,true);
 unsigned begin=tick(),last=begin,idx=0;
 bool go=true;
 while(go){
   volatile uint32_t *ctrl=(volatile uint32_t*)&desc[idx];
   while(!(*ctrl&0x00fff000u)){
     if(tick()-last>480000){st.fault=1;go=false;break;}
   }
   if(!go)break;
   unsigned t=tick();fence();
   if(((*ctrl>>12)&4095)!=BLOCK){st.fault=2;break;}
   if(!st.blocks)st.first=t-begin;
   if(((volatile uint32_t*)&desc[(idx+NP-2)%NP])[0]&0x00fff000u){st.late++;st.fault=3;break;}
   last=t;
   for(int j=0;j<4;j++){
      const uint32_t *p=ring[idx]+250*j;
      int i,q;mix(p,i,q);
      if(j&1){i=-i;q=-q;}
      st.active+=(p[0]!=p[1]);
      if(!callback(i,q)){go=false;break;}
   }
   fence();*ctrl=0x80000000u|BLOCK;
   if(++idx==NP)idx=0;
   st.blocks++;
   unsigned cost=tick()-t;
   if(cost>st.peak)st.peak=cost;
 }
 st.elapsed=tick()-begin;
 parlio_ll_rx_start_soft_recv(d,false);
 parlio_ll_rx_start(d,false);
 asm volatile("csrw mstatus, %0"::"r"(saved):"memory");
}
}

