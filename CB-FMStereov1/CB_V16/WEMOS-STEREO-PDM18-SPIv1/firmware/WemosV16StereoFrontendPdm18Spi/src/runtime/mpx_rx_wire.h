#pragma once

constexpr uint8_t mpxInvalid = 0x80;

static inline __attribute__((always_inline)) uint8_t quantizeMpx(
    const int32_t* newest, const Profile& profile, int32_t scale) {
  int32_t filtered;
  if (!profile.taps) {
    filtered = filterHqMpx(newest);
  } else {
    const int32_t* oldest = newest - 2 * profile.halfTaps;
    filtered = 0;
    for (uint8_t tap = 0; tap < profile.halfTaps; ++tap) {
      filtered += profile.taps[tap] * (*oldest++ + *newest--);
    }
    filtered += profile.taps[profile.halfTaps] * *newest;
  }
  // Preserve signed V2 MPX quantization and leave 0x80 for unavailable samples.
  const int32_t value = ((filtered >> 14) * scale + 32768) >> 16;
  return uint8_t(value < -127 ? -127 : value > 127 ? 127 : value);
}

static inline __attribute__((always_inline)) void appendMpxFrame(
    uint32_t index, uint8_t sample, uint16_t signal, uint8_t readFrame, uint8_t& writeFrame,
    uint16_t& fill, Stats& stats) {
  if (sample == mpxInvalid) ++stats.invalid;
  const uint8_t next = (writeFrame + 1) & (frameCount - 1);
  // If the queue missed the start of a frame, resume at the next wire boundary.
  if (!fill && (index % wireSamples != 0 || next == readFrame)) {
    ++stats.queueDrops;
    return;
  }
  auto* frame = frames[writeFrame];
  if (!fill) {
    frame[0] = 'M';
    frame[1] = 'P';
    frame[2] = 'X';
    frame[3] = '3';
    for (unsigned byte = 0; byte < 4; ++byte) frame[4 + byte] = index >> (8 * byte);
    frame[8] = signal;
    frame[9] = signal >> 8;
  }
  frame[headerSize + fill] = sample;
  if (++fill == wireSamples) {
    fill = 0;
    writeFrame = next;
  }
}
