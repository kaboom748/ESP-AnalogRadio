#pragma once

#include "pcm_rx_dsp.h"

#ifndef LIVE_RX_LOCK_FLOOR
#define LIVE_RX_LOCK_FLOOR 8
#endif

#if LIVE_RX_IRAM_HOT
#define LIVE_RX_WIRE_SECTION(name) LIVE_IRAM_SECTION("rx_wire_" name)
#define LIVE_RX_WIRE_INLINE __attribute__((always_inline))
#else
#define LIVE_RX_WIRE_SECTION(name)
#define LIVE_RX_WIRE_INLINE
#endif

struct PcmRxWire {
  pcm_rx_dsp::State decoder;
#if LIVE_RX_PREDEC_RDS
  pcm_rx_dsp::PredecimatedRds rawRds;
#endif
  uint32_t index;
  uint16_t pairs;
  uint16_t lockFloor;
  uint16_t preparedSignal;
  uint8_t blendSetting;
  uint8_t rdsBytes;
  bool reserved;
  bool pending;

  void reset(const Profile& profile, uint32_t clockHz, uint16_t differenceGainQ10 = 1024u) {
    pcm_rx_dsp::reset(decoder, profile.mode == RxMode::Mono, profile.mode == RxMode::Robust);
    decoder.difference_gain_q10 = differenceGainQ10;
#if LIVE_RX_PREDEC_RDS
    rawRds = {};
#endif
    pcm_rx_dsp::setBlend(decoder, int(blendSetting) - 1);
    // At RX320, a clear channel can generate a coherent pilot-like product.
    // These are native IQ magnitude units, before the PCMR header packing.
    lockFloor = clockHz >= 300000000u ? LIVE_RX_LOCK_FLOOR : 0;
    index = 0;
    pairs = 0;
    rdsBytes = 0;
    reserved = false;
    pending = false;
  }

  void setBlend(int percent) {
    blendSetting = uint8_t(percent + 1);
    pcm_rx_dsp::setBlend(decoder, percent);
  }

#if LIVE_RX_PREDEC_RDS
  void pushRds(int32_t sample) {
    rawRds.push(sample);
  }
#endif

  LIVE_RX_WIRE_SECTION("append") __attribute__((noinline)) void append(
      int32_t phase, bool valid, uint16_t signal, uint8_t readFrame, uint8_t& writeFrame, Stats& stats) {
    prepare(phase, valid, signal, stats);
    finish(readFrame, writeFrame, stats);
  }

  LIVE_RX_WIRE_SECTION("prepare") __attribute__((noinline)) void prepare(
      int32_t phase, bool valid, uint16_t signal, Stats& stats) {
    const uint32_t before = cycles();
    if (!valid) ++stats.invalid;
    pcm_rx_dsp::prepareSample<!LIVE_RX_PREDEC_RDS>(decoder, phase, valid, signal, lockFloor);
    preparedSignal = signal;
    pending = true;
    updatePeak(before, stats);
  }

  LIVE_RX_WIRE_SECTION("finish") __attribute__((noinline)) void finish(
      uint8_t readFrame, uint8_t& writeFrame, Stats& stats) {
    if (!pending) return;
    const uint32_t before = cycles();
    pending = false;
    pcm_rx_dsp::Output output;
    if (pcm_rx_dsp::finishSample<!LIVE_RX_PREDEC_RDS>(decoder, output)) {
#if LIVE_RX_PREDEC_RDS
      rawRds.take(output, decoder);
#endif
      writePair(output, preparedSignal, readFrame, writeFrame, stats);
    }
    updatePeak(before, stats);
  }

private:
  LIVE_RX_WIRE_INLINE void writePair(const pcm_rx_dsp::Output& output, uint16_t signal, uint8_t readFrame,
                                     uint8_t& writeFrame, Stats& stats) {
    const uint8_t next = (writeFrame + 1) & (frameCount - 1);
    auto* frame = frames[writeFrame];
    if (!pairs) {
      reserved = next != readFrame;
      rdsBytes = 0;
      if (reserved) {
        frame[0] = 'P';
        frame[1] = 'C';
        frame[2] = 'M';
        frame[3] = 'R';
        for (unsigned byte = 0; byte < 4; ++byte) frame[4 + byte] = index >> (8 * byte);
        frame[8] = signal;
        frame[9] = ((signal >> 8) & 0x7f) | (output.pilot_locked ? 0x80 : 0);
        if (output.pilot_locked) ++stats.pcmLockedFrames;
      }
    }
    if (reserved) {
      const uint16_t left = uint16_t(output.left) & 0xfff;
      const uint16_t right = uint16_t(output.right) & 0xfff;
      auto* audio = frame + headerSize + 3 * pairs;
      audio[0] = left;
      audio[1] = (left >> 8) | (right << 4);
      audio[2] = right >> 4;
      if (output.rds_ready && rdsBytes < pcmRxRdsBytes) {
        frame[pcmRxRdsOffset + rdsBytes++] = uint8_t(output.rds_i);
        frame[pcmRxRdsOffset + rdsBytes++] = uint8_t(output.rds_q);
      }
    }
    ++index;
    ++stats.pcmPairs;
    if (++pairs == pcmRxPairs) {
      pairs = 0;
      if (reserved) {
        while (rdsBytes < pcmRxRdsBytes) frame[pcmRxRdsOffset + rdsBytes++] = 0;
        writeFrame = next;
      } else {
        stats.queueDrops += pcmRxPairs;
      }
    }
  }

  static LIVE_RX_WIRE_INLINE void updatePeak(uint32_t before, Stats& stats) {
    const uint32_t cost = cycles() - before;
    if (cost > stats.pcmDspPeak) stats.pcmDspPeak = cost;
  }
};

static PcmRxWire pcmReceiver;

#undef LIVE_RX_WIRE_INLINE
#undef LIVE_RX_WIRE_SECTION
