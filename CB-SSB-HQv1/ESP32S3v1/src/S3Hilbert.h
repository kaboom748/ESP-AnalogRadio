// SPDX-License-Identifier: GPL-3.0-or-later
// Included inside namespace isb, after IQ and the original coefficient table.
#pragma once
#if !CONFIG_IDF_TARGET_ESP32S3
#error "The PIE Hilbert kernel requires ESP32-S3"
#endif

// The 511-tap odd Hilbert filter has 256 nonzero products, all on the
// current parity. Deinterleave the Q delay line once at insertion, then
// align the coefficients rather than copying samples on every dot product.
// Rows are zero-padded to 33 complete vectors, including the leading skew.
alignas(16) static int16_t s3HilbertTaps[8][264];
static_assert(sizeof hilb == 128 * sizeof(int16_t), "Hilbert design changed");
static void prepareHilbertTaps() {
  for (unsigned skew=0;skew<8;skew++) {
    auto row=s3HilbertTaps[skew];
    for (int k=0;k<128;k++) {
      row[skew+127-k]=-hilb[k];
      row[skew+128+k]= hilb[k];
    }
  }
}

struct alignas(16) S3Hilbert {
  alignas(16) int16_t q[2][512];
  int16_t i[256];
  unsigned pos;
  FAST void push(IQ u) {
    pos=(pos-1)&511;
    unsigned k=pos>>1;
    auto row=q[pos&1];
    row[k]=row[k+256]=u.q;
    i[pos&255]=u.i;
  }
  FAST int16_t delayed() const {return i[(pos+255)&255];}

  // 11 vectors per TX time slot. Each inline asm owns every vector and
  // both ACCX words for its entire duration, including the final read.
  // Use the full signed 40-bit result to avoid overflow on RX transients.
  template<unsigned PART> FAST int64_t dot() const {
    static_assert(PART<3);
    const unsigned k=pos>>1;
    const int16_t *t=s3HilbertTaps[k&7]+88*PART;
    const int16_t *p=q[pos&1]+(k&~7u)+88*PART;
    uint32_t lo,hi;
    asm volatile(
        "wur.accx_0 %[zero]\n\t"
        "wur.accx_1 %[zero]\n\t"
        "ee.vld.128.ip q0, %[t], 16\n\t"
        "ee.vld.128.ip q1, %[p], 16\n\t"
        ".rept 5\n\t"
        "ee.vld.128.ip q2, %[t], 16\n\t"
        "ee.vld.128.ip q3, %[p], 16\n\t"
        "ee.vmulas.s16.accx q0, q1\n\t"
        "ee.vld.128.ip q0, %[t], 16\n\t"
        "ee.vld.128.ip q1, %[p], 16\n\t"
        "ee.vmulas.s16.accx q2, q3\n\t"
        ".endr\n\t"
        "ee.vmulas.s16.accx q0, q1\n\t"
        "rur.accx_0 %[lo]\n\t"
        "rur.accx_1 %[hi]"
        : [p] "+&a"(p), [t] "+&a"(t), [lo] "=&a"(lo), [hi] "=&a"(hi)
        : [zero] "a"(0)
        : "memory");
    return int64_t(int8_t(hi))*4294967296LL+lo;
  }
  FAST int64_t sum() const {return dot<0>()+dot<1>()+dot<2>();}
};

// Check every skew, both parities and repeated ring wrap. The independent
// reference uses the original newest-first scalar formula before rounding.
static __attribute__((noinline)) bool checkHilbert(S3Hilbert& v) {
  prepareHilbertTaps();
  memset(&v,0,sizeof(v));
  int16_t history[512]={};
  uint32_t seed=0x48494c42u;
  for (unsigned n=0;n<1536;n++) {
    seed=1664525u*seed+1013904223u;
    int16_t sample=n<512 ? (n==0 ? 32767 : 0) :
        n<1024 ? (n<768 ? -32768 : 32767) : int16_t(seed>>16);
    history[n&511]=sample;
    v.push(IQ{int16_t(n+1),sample});
    if (v.delayed()!=(n<255 ? 0 : int(n-254))) return false;
    int64_t ref=0;
    for (int k=0;k<128;k++)
      ref+=int64_t(history[(n-256-2*k)&511]-history[(n-254+2*k)&511])*hilb[k];
    if (v.sum()!=ref) return false;
  }
  memset(&v,0,sizeof(v));
  return true;
}
