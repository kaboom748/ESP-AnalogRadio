#pragma once

// Channel FIR at 300 kS/s. Both axes see the same gain and delay.
struct ComplexChannel {
  int32_t historyI[32], historyQ[32];
  uint8_t index;

  static inline int32_t filter(const int32_t* x) {
    return (794 * (x[0] + x[-8]) - 855 * (x[-1] + x[-7]) -
        1593 * (x[-2] + x[-6]) + 4799 * (x[-3] + x[-5]) + 10094 * x[-4]) >> 14;
  }

  void push(int32_t& i, int32_t& q) {
    index = (index + 1u) & 15u;
    historyI[index] = historyI[index + 16] = i;
    historyQ[index] = historyQ[index + 16] = q;
    i = filter(historyI + index + 16);
    q = filter(historyQ + index + 16);
  }
};


// The two Q14 phases of the MPX resampler place one sample midway between
// adjacent IQ slots and the next on an IQ slot, for a uniform 120 kS/s output.
static inline int32_t channelMpx(const int32_t* x, bool fractional) {
  if (fractional) {
    return 76 * (x[0] + x[-21]) - 33 * (x[-1] + x[-20]) - 224 * (x[-2] + x[-19]) -
        101 * (x[-3] + x[-18]) + 387 * (x[-4] + x[-17]) + 491 * (x[-5] + x[-16]) -
        385 * (x[-6] + x[-15]) - 1267 * (x[-7] + x[-14]) - 203 * (x[-8] + x[-13]) +
        3152 * (x[-9] + x[-12]) + 6299 * (x[-10] + x[-11]);
  }
  return 47 * (x[0] + x[-20]) - 141 * (x[-1] + x[-19]) - 225 * (x[-2] + x[-18]) +
      129 * (x[-3] + x[-17]) + 551 * (x[-4] + x[-16]) + 160 * (x[-5] + x[-15]) -
      955 * (x[-6] + x[-14]) - 1074 * (x[-7] + x[-13]) + 1296 * (x[-8] + x[-12]) +
      4996 * (x[-9] + x[-11]) + 6816 * x[-10];
}
