// SPDX-License-Identifier: GPL-3.0-or-later
// Included inside namespace isb after IQ and History. Use PIE for the mono
// interpolator on TX and both axes of the complex channel filter on RX.
#pragma once
#if !CONFIG_IDF_TARGET_ESP32S3
#error "S3 dual AM FIR requires the LX7 PIE instructions"
#endif
static_assert(sizeof(IQ)==4 && offsetof(IQ,q)==2);

// Each vector contains four adjacent interleaved I/Q pairs. Separate sets
// of zero-padded coefficients let the two signed 40-bit dot products select
// alternate lanes. The four possible start offsets are prepared once. This
// keeps every ee.vld aligned without shuffling samples in the hot loop.
template<unsigned Count> struct alignas(16) S3Fir {
  static constexpr unsigned vectors=(Count+6u)/4u;
  alignas(16) int16_t tap[4][2][vectors*8u];

  // Odd-length filters use centre-first taps. Even-length interpolation
  // filters store the first half in increasing sample order.
  static int16_t coeff(const int16_t *half,unsigned j){
    if constexpr(Count&1u)return half[j>Count/2 ? j-Count/2 : Count/2-j];
    return half[j<Count/2 ? j : Count-1-j];
  }
  void prepare(const int16_t *half){
    memset(tap,0,sizeof(tap));
    for(unsigned offset=0;offset<4;++offset){
      for(unsigned j=0;j<Count;++j){
        const int16_t k=coeff(half,j);
        tap[offset][0][2*(offset+j)]=k;
        tap[offset][1][2*(offset+j)+1]=k;
      }
    }
  }
  FAST int64_t dot(const IQ *p,const int16_t *t) const {
    uint32_t lo,hi;
    // Each asm block owns ACCX and q0/q1 until both result words are read.
    // The immediate repeat count is a compile-time constant.
    asm volatile(
      "wur.accx_0 %[zero]\n\t"
      "wur.accx_1 %[zero]\n\t"
      ".rept %[repeat]\n\t"
      "ee.vld.128.ip q0, %[src], 16\n\t"
      "ee.vld.128.ip q1, %[coeff], 16\n\t"
      "ee.vmulas.s16.accx q0, q1\n\t"
      ".endr\n\t"
      "rur.accx_0 %[lo]\n\t"
      "rur.accx_1 %[hi]"
      : [src] "+&a"(p), [coeff] "+&a"(t), [lo] "=&a"(lo), [hi] "=&a"(hi)
      : [zero] "a"(0), [repeat] "i"(vectors)
      : "memory");
    return int64_t(int8_t(hi))*4294967296LL+lo;
  }
  template<unsigned Size> FAST IQ eval(const History<Size>& h) const {
    static_assert(Size%4u==0 && Size-4+vectors*4<=2*Size);
    const IQ *p=h.ring+(h.pos&~3u);
    const auto row=tap[h.pos&3u];
    return {int16_t((dot(p,row[0])+8192)>>14),int16_t((dot(p,row[1])+8192)>>14)};
  }
  template<unsigned Size> __attribute__((noinline)) bool check(const int16_t *half){
    prepare(half);
    History<Size> h{};
    unsigned seed=0x52414449;
    for(unsigned n=0;n<512;n++){
      seed=1664525u*seed+1013904223u;
      int16_t i=n<64?(n==0?32767:0):n<128?-32768:int16_t(seed);
      int16_t q=n<64?(n==5?-32768:0):n<128?32767:int16_t(seed>>16);
      const IQ *v=h.push({i,q});
      int64_t a=8192,b=8192;
      if constexpr(Count&1u){
        a+=v[Count/2].i*half[0];b+=v[Count/2].q*half[0];
      }
      for(unsigned k=0;k<Count/2;k++){
        const auto scale=half[Count&1u?Count/2-k:k];
        a+=int64_t(v[k].i+v[Count-1-k].i)*scale;
        b+=int64_t(v[k].q+v[Count-1-k].q)*scale;
      }
      const IQ z=eval(h);
      if(z.i!=int16_t(a>>14) || z.q!=int16_t(b>>14))return false;
    }
    return true;
  }
};
static S3Fir<38> interp1;
static S3Fir<10> interp2;
static S3Fir<53> channelFilter;
static bool simdSelfTest(){
  return interp1.check<64>(hb1) && interp2.check<16>(hb2) &&
         channelFilter.check<64>(rxFir) && channelFilter.check<64>(robustFir);
}
