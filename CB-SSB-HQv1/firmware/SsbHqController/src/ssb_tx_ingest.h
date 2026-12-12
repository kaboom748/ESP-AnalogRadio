#pragma once

#include "ssb_tx_audio.h"

namespace SsbTxIngest {
namespace {
SsbTxAudio audio;
}

inline void reset(unsigned bandwidthHz, uint8_t pilotMask) {
  audio.reset(bandwidthHz, pilotMask);
}

inline __attribute__((always_inline)) void beginSample(int16_t pcm) { audio.beginSample(pcm); }
inline __attribute__((always_inline)) uint32_t endSample() { return audio.endSample(); }
}  // namespace SsbTxIngest
